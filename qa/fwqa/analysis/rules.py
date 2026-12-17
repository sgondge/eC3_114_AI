"""Built-in static-analysis rules.

Each rule is a generator registered with @rule(). Rules work on the masked source view (comments and string
contents blanked, offsets preserved) from clex.py. They are heuristics tuned for bare-metal C on a Cortex-M0+;
every finding carries a confidence so triage can focus on likely true positives, and every rule is covered by
fixture tests in qa/tests/test_rules.py so detection and (just as important) non-detection stay verified.
"""
from __future__ import annotations

import re
from collections import defaultdict
from typing import Iterator

from ..clex import (Function, SourceFile, calls_in, eval_const, match_brace, split_args, split_args_spans, KEYWORDS)
from ..models import Finding
from .engine import Ctx, rule

ELEM_BYTES = {
    "u8": 1, "s8": 1, "uint8_t": 1, "int8_t": 1, "char": 1, "bool": 1, "BOOL": 1, "vu8": 1,
    "u16": 2, "s16": 2, "uint16_t": 2, "int16_t": 2, "short": 2, "vu16": 2,
    "u32": 4, "s32": 4, "uint32_t": 4, "int32_t": 4, "int": 4, "long": 4, "float": 4, "vu32": 4, "size_t": 4,
    "u64": 8, "uint64_t": 8, "int64_t": 8, "double": 8,
}
QUAL_RE = re.compile(r"\b(static|const|volatile|register|extern|unsigned|signed|struct|enum)\b")
TYPE_HINT = re.compile(r"^(?:u|s|vu|vs)(?:8|16|32|64)$|^(?:u?int(?:8|16|32|64)_t|char|short|int|long|float|double|bool|BOOL|size_t)$|_t$|_TypeDef$|_Enum$")


def _elem_bytes(ctype: str) -> int | None:
    t = QUAL_RE.sub(" ", ctype).replace("*", " ").split()
    if not t:
        return None
    if len(t) > 1 and t[-1] in ("long", "int", "short", "char"):
        t = [t[-1]] if t[-1] != "long" else ["long"]
    return ELEM_BYTES.get(t[-1])


_LOCAL_DECL = re.compile(
    r"(?:(?<=[;{}(])|^)\s*((?:(?:static|const|volatile|register|unsigned|signed|struct|enum)\s+)*"
    r"[A-Za-z_]\w*(?:\s+[A-Za-z_]\w*)?)(\s+|\s*\*+\s*)([A-Za-z_]\w*)\s*((?:\[[^\]]*\]\s*)*)\s*(=(?!=)|;|,)", re.M)


def local_decls(body: str, ss) -> dict[str, tuple[str, list[str], bool]]:
    """name -> (type, dims, is_ptr) for plausible local declarations (type token heuristics)."""
    cache = getattr(ss, "_decl_cache", None)
    if cache is None:
        cache = ss._decl_cache = {}
    hit = cache.get(hash(body))
    if hit is not None:
        return hit
    out: dict[str, tuple[str, list[str], bool]] = {}
    cache[hash(body)] = out
    def accept(m: re.Match) -> bool:
        ctype = m.group(1).strip()
        toks = QUAL_RE.sub(" ", ctype).split()
        if not toks:
            return False
        first, head = toks[0], toks[-1]
        if first in ("return", "else", "goto", "case", "sizeof", "do"):
            return False
        if first in KEYWORDS and first not in ("unsigned", "signed", "char", "short", "int", "long", "float", "double"):
            return False
        return bool(TYPE_HINT.search(head) or head in ss.known_types or ctype.split()[0] in ("struct", "enum", "unsigned", "signed", "static", "const", "volatile"))

    for m in _LOCAL_DECL.finditer(body):
        if m.group(5) not in (",", "=") or not accept(m):
            continue
        # `type a, b, c;` / `type a = 1, b = 2;` / `for (type i = 0, j = 0; ...)`: the other declarators of the statement
        stmt_end = body.find(";", m.end())
        rest = body[m.end(): stmt_end if stmt_end >= 0 else len(body)]
        pieces = split_args(rest)
        for extra in (pieces if m.group(5) == "," else pieces[1:]):
            em = re.match(r"\s*(\*{0,3})\s*([A-Za-z_]\w*)\s*((?:\[[^\]]*\]\s*)*)\s*(?:=|$)", extra)
            if em:
                out.setdefault(em.group(2), (m.group(1).strip(), [d.strip()[1:-1].strip() for d in re.findall(r"\[[^\]]*\]", em.group(3))], bool(em.group(1))))
    for m in _LOCAL_DECL.finditer(body):
        ctype, ptr, name, dims = m.group(1).strip(), "*" if "*" in m.group(2) else "", m.group(3), m.group(4)
        toks = QUAL_RE.sub(" ", ctype).split()
        if not toks:
            continue
        head = toks[-1] if len(toks) == 1 else toks[-1]
        first = toks[0]
        if first in KEYWORDS and first not in ("unsigned", "signed", "char", "short", "int", "long", "float", "double"):
            continue
        if name in KEYWORDS or first in ("return", "else", "goto", "case", "sizeof"):
            continue
        if not (TYPE_HINT.search(head) or head in ss.known_types or ctype.split()[0] in ("struct", "enum", "unsigned", "signed", "static", "const", "volatile")):
            continue
        out[name] = (ctype, [d.strip()[1:-1].strip() for d in re.findall(r"\[[^\]]*\]", dims)], bool(ptr))
    return out


def array_info(ctx: Ctx, fn: Function | None, body: str, name: str) -> tuple[int, int] | None:
    """(element_bytes, count) for a named array visible in fn (local first, then global)."""
    ss = ctx.ss
    decl = local_decls(body, ss).get(name) if body else None
    cands = []
    if decl and decl[1]:
        cands.append((decl[0], decl[1]))
    elif not decl:
        for v in ss.global_defs(name):
            if v.dims and not v.is_ptr:
                cands.append((v.ctype, v.dims))
                if not v.is_extern:
                    break
    for ctype, dims in cands:
        eb = _elem_bytes(ctype)
        total = 1
        for d in dims:
            c = eval_const(d, ss.macros)
            if c is None or c <= 0:
                total = None
                break
            total *= c
        if eb and total:
            return eb, total
    return None


# ====================================================================================================
# Memory safety
# ====================================================================================================
@rule("MEM001", "Unbounded string/buffer function", "memory-safety", "HIGH",
      "strcpy/strcat/sprintf/gets copy until a terminator or format end with no destination limit.",
      "Buffer overflow corrupts neighbouring RAM (state flags, ring buffers, payload) or the stack; on a 16 KB MCU "
      "without an MPU this shows up as random behaviour, hard faults or corrupted cooking records.",
      "Use snprintf/strncpy with sizeof(dst), check the return value for truncation, and terminate explicitly.")
def mem001(ctx: Ctx) -> Iterator[Finding]:
    fmt_max = {"d": 11, "i": 11, "u": 10, "x": 8, "X": 8, "c": 1, "o": 11, "p": 8, "f": 40, "ld": 11, "lu": 10, "lx": 8}
    for sf, fn, body, off in ctx.functions():
        for m in re.finditer(r"\b(strcpy|strcat|sprintf|vsprintf|gets|stpcpy)\s*\(", body):
            name = m.group(1)
            o = off + m.start()
            close = match_brace(body, m.end() - 1, "(", ")")
            args = split_args(body[m.end(): close])
            sev, conf, why = "HIGH", "medium", ""
            dest_info = array_info(ctx, fn, body, args[0].strip()) if args else None
            if name == "gets":
                sev, why = "CRITICAL", "gets() cannot be used safely."
            elif name == "sprintf" and len(args) >= 2 and dest_info:
                raw_fmt = sf.raw[off + m.start(): off + close]
                fm = re.search(r'"((?:\\.|[^"\\])*)"', raw_fmt)
                if fm:
                    f = fm.group(1)
                    convs = re.findall(r"%[-+ #0]*\d*(?:\.\d+)?(l?[a-zA-Z%])", f)
                    if "s" not in [c[-1] for c in convs]:
                        worst = len(re.sub(r"%[^a-zA-Z%]*[a-zA-Z%]", "", f)) + sum(fmt_max.get(c, 11) for c in convs if c != "%") + 1
                        if worst <= dest_info[0] * dest_info[1]:
                            continue            # provably fits
                        why = f"worst case {worst} bytes into a {dest_info[0] * dest_info[1]} byte buffer."
                    else:
                        why = "contains %s with unbounded source."
            elif name in ("strcpy", "strcat") and len(args) >= 2 and dest_info:
                src_raw = sf.raw[off + m.start(): off + close]
                lit = re.search(r'\(\s*[^,]+,\s*"((?:\\.|[^"\\])*)"\s*\)', src_raw)
                if lit and len(lit.group(1)) + 1 <= dest_info[0] * dest_info[1] and name == "strcpy":
                    continue
                if lit:
                    sev, why = "MEDIUM", "literal source; check the destination keeps room for it and for prior contents."
            elif not dest_info:
                conf = "low"
            yield ctx.finding("MEM001", sf, o, fn, severity=sev, confidence=conf,
                              description=f"`{name}` into `{args[0].strip() if args else '?'}` in {fn.name}(). {why}".strip())


@rule("MEM002", "snprintf return value accumulated without clamping", "memory-safety", "MEDIUM",
      "snprintf returns the length it *would* have written; adding it to an offset after truncation moves the next write past the buffer.",
      "Payload/JSON builders can write beyond the buffer or pass a huge length to the modem when a field is longer than expected.",
      "After each snprintf: `if (n < 0 || (size_t)n >= remaining) { error/truncate }`, or use a bounded append helper.")
def mem002(ctx: Ctx) -> Iterator[Finding]:
    for sf, fn, body, off in ctx.functions():
        for m in re.finditer(r"\b(\w+)\s*\+=\s*(?:v?s?n?printf|snprintf)\s*\(", body):
            var = m.group(1)
            stmt_end = body.find(";", m.end())
            tail = body[stmt_end: stmt_end + 900] if stmt_end >= 0 else ""
            v = re.escape(var)
            clamp = re.search(rf"\b{v}\b[^;{{}}]*?(?:>=|>|<=|<)|(?:>=|>|<=|<)[^;{{}}]*?\b{v}\b|\bMIN\b|\bmin\s*\(", tail)
            if clamp:
                continue
            yield ctx.finding("MEM002", sf, off + m.start(), fn, confidence="medium",
                              description=f"`{var} += snprintf(...)` in {fn.name}() with no truncation check before the next use of `{var}`.")


@rule("MEM003", "strncpy without guaranteed NUL terminator", "memory-safety", "MEDIUM",
      "strncpy does not terminate the destination when the source is as long as the limit.",
      "A later strlen/printf/strcat over the buffer runs past its end, leaking RAM contents into payloads or crashing.",
      "Copy at most sizeof(dst)-1 bytes and set dst[sizeof(dst)-1] = '\\0', or use a bounded copy helper.")
def mem003(ctx: Ctx) -> Iterator[Finding]:
    for sf, fn, body, off in ctx.functions():
        for m in re.finditer(r"\bstrncpy\s*\(", body):
            close = match_brace(body, m.end() - 1, "(", ")")
            args = split_args(body[m.end(): close])
            if len(args) < 3:
                continue
            dst = re.sub(r"\[.*", "", args[0]).strip()
            base = re.split(r"->|\.", dst)[0].strip().lstrip("&*")
            tail = body[close: close + 400]
            size_minus_one = re.search(r"sizeof\s*\([^)]*\)\s*-\s*1\s*$", args[2])
            zeroed = re.search(rf"\b{re.escape(base)}\b[^;=]*=\s*\{{|memset\s*\(\s*&?\s*{re.escape(base)}\b|\b{re.escape(base)}\b\s*=\s*\{{", body[: m.start()])
            if re.search(rf"\b{re.escape(dst)}\b\s*\[[^\]]+\]\s*=\s*(?:0|'\\0'|'\s*')\s*;", tail) or \
               re.search(rf"memset\s*\(\s*{re.escape(dst)}\b", body[: m.start()]) or (size_minus_one and zeroed):
                continue
            yield ctx.finding("MEM003", sf, off + m.start(), fn, confidence="medium",
                              description=f"strncpy into `{args[0]}` in {fn.name}() is not followed by an explicit terminator.")


@rule("MEM004", "Constant or loop-bound array index out of range", "memory-safety", "HIGH",
      "An index expression is provably >= the declared array length.",
      "Out-of-bounds write/read corrupts adjacent variables; firmware keeps running with silently wrong state.",
      "Fix the bound (use ARRAY_SIZE(arr)) and add a regression test that exercises the last element.")
def mem004(ctx: Ctx) -> Iterator[Finding]:
    for sf, fn, body, off in ctx.functions():
        seen_arrays: dict[str, tuple[int, int] | None] = {}

        def info(name: str) -> tuple[int, int] | None:
            if name not in seen_arrays:
                seen_arrays[name] = array_info(ctx, fn, body, name)
            return seen_arrays[name]

        for m in re.finditer(r"(?<![\w.>])([A-Za-z_]\w*)\s*\[\s*([^\]\[]+?)\s*\]", body):
            name, idx = m.group(1), m.group(2)
            if name in KEYWORDS:
                continue
            prev = re.search(r"([A-Za-z_]\w*|\*|[^\s\w])\s*$", body[: m.start()])
            if prev and (re.fullmatch(r"[A-Za-z_]\w*", prev.group(1)) and prev.group(1) not in ("return", "case", "else", "sizeof", "do") or prev.group(1) == "*" and re.search(r"[A-Za-z_]\w*\s*\*+\s*$", body[: m.start()])):
                continue                                          # `type name[N]` is a declaration, not an access
            if prev and prev.group(1) == ",":
                stmt = body[max(body.rfind(";", 0, m.start()), body.rfind("{", 0, m.start()), body.rfind("}", 0, m.start())) + 1: m.start()]
                if stmt.count("(") <= stmt.count(")") and re.match(r"\s*(?:static\s+|const\s+|volatile\s+)*[A-Za-z_]\w*(?:\s+[A-Za-z_]\w*)?\s+\**\s*[A-Za-z_]\w*", stmt):
                    continue                                      # `type a[4], b[2];` declarator list
            c = eval_const(idx, ctx.ss.macros)
            if c is None:
                continue
            ai = info(name)
            if ai and (c >= ai[1] or c < 0):
                yield ctx.finding("MEM004", sf, off + m.start(), fn, severity="HIGH", confidence="high",
                                  description=f"`{name}[{idx}]` (= {c}) but `{name}` has {ai[1]} elements.")
        # for (i = a; i <= N; ...) arr[i]  /  i < N where N > size
        for m in re.finditer(r"\bfor\s*\(\s*(?:[A-Za-z_]\w*\s+)?(\w+)\s*=\s*([^;]+);\s*\1\s*(<=|<)\s*([^;]+);", body):
            iv, op, bound = m.group(1), m.group(3), m.group(4).strip()
            hi = eval_const(bound, ctx.ss.macros)
            if hi is None:
                continue
            upper = hi + 1 if op == "<=" else hi                      # exclusive upper bound of the index
            hdr_end = body.find(")", m.end())
            j = hdr_end + 1
            while j < len(body) and body[j].isspace():
                j += 1
            if j < len(body) and body[j] == "{":
                loop_body = body[j: match_brace(body, j) + 1]
            else:
                loop_body = body[j: body.find(";", j) + 1]
            for am in re.finditer(rf"(?<![\w.>])([A-Za-z_]\w*)\s*\[\s*{re.escape(iv)}\s*\]", loop_body):
                ai = info(am.group(1))
                if ai and upper > ai[1]:
                    yield ctx.finding("MEM004", sf, off + m.start(), fn, severity="HIGH", confidence="high",
                                      description=f"loop index `{iv}` reaches {upper - 1} but `{am.group(1)}` has {ai[1]} elements.")


@rule("MEM005", "memcpy/memset length exceeds destination", "memory-safety", "HIGH",
      "A constant length is larger than the destination array it is applied to.",
      "Deterministic overflow of the destination into adjacent RAM.",
      "Use sizeof(destination) for the length and assert source <= destination at compile time.")
def mem005(ctx: Ctx) -> Iterator[Finding]:
    for sf, fn, body, off in ctx.functions():
        for m in re.finditer(r"\b(memcpy|memmove|memset|strncpy|strncat|memcmp)\s*\(", body):
            close = match_brace(body, m.end() - 1, "(", ")")
            args = split_args(body[m.end(): close])
            if len(args) < 3:
                continue
            dst = args[0].strip().lstrip("&")
            dst = re.sub(r"\[\s*0\s*\]$", "", dst)
            if not re.fullmatch(r"[A-Za-z_]\w*", dst):
                continue
            ai = array_info(ctx, fn, body, dst)
            if not ai:
                continue
            cap = ai[0] * ai[1]
            ln = args[2].strip()
            sm = re.fullmatch(r"sizeof\s*\(\s*([A-Za-z_]\w*)\s*\)", ln)
            if sm:
                other = array_info(ctx, fn, body, sm.group(1))
                n = other[0] * other[1] if other else None
            else:
                n = eval_const(ln, ctx.ss.macros)
            if n is not None and n > cap:
                yield ctx.finding("MEM005", sf, off + m.start(), fn, confidence="high",
                                  description=f"{m.group(1)}({dst}, ..., {n}) writes {n} bytes into a {cap} byte array.")


@rule("MEM006", "Dynamic allocation hazard", "memory-safety", "MEDIUM",
      "malloc/realloc result used without a NULL check, realloc assigned back to its own pointer, or an early return skipping free().",
      "NULL dereference (hard fault) when the 6 KB heap is exhausted or fragmented; leaks shrink the heap until uploads stop working.",
      "Check every allocation, realloc into a temporary, free on every exit path (single-exit cleanup), prefer static pools.")
def mem006(ctx: Ctx) -> Iterator[Finding]:
    for sf, fn, body, off in ctx.functions():
        for m in re.finditer(r"([A-Za-z_][\w\.\->]*)\s*=\s*(?:\([^)]*\)\s*)?(malloc|calloc|realloc)\s*\(([^;]*)\)\s*;", body):
            var, kind, args = m.group(1), m.group(2), m.group(3)
            if kind == "realloc":
                first = split_args(args)[0].strip() if args else ""
                if first == var:
                    yield ctx.finding("MEM006", sf, off + m.start(), fn, severity="MEDIUM", confidence="high",
                                      title="realloc result assigned to the original pointer",
                                      description=f"`{var} = realloc({var}, ...)` in {fn.name}(): on failure the old block is leaked and {var} becomes NULL.")
            tail = body[m.end(): m.end() + 800]
            v = re.escape(var)
            chk = re.search(rf"(?:if\s*\(\s*!?\s*{v}\s*(?:[=!]=\s*(?:NULL|0))?\s*\)|{v}\s*[=!]=\s*(?:NULL|0)|\(\s*{v}\s*\)\s*[?&])", tail)
            use = re.search(rf"(?:{v}\s*(?:->|\[)|\*\s*{v}\b|memcpy\s*\(\s*{v}\b|memset\s*\(\s*{v}\b|snprintf\s*\(\s*{v}\b|strcpy\s*\(\s*{v}\b)", tail)
            if (not chk and use) or (chk and use and use.start() < chk.start()):
                yield ctx.finding("MEM006", sf, off + m.start(), fn, severity="HIGH", confidence="medium",
                                  title="Allocation used without NULL check",
                                  description=f"`{var} = {kind}(...)` in {fn.name}() is dereferenced before it is checked for NULL.")
            # leak on early return (local pointer only)
            if re.fullmatch(r"[A-Za-z_]\w*", var) and kind != "realloc":
                for rm in re.finditer(r"\breturn\b([^;]*);", body[m.end():]):
                    seg = body[m.end(): m.end() + rm.start()]
                    if re.search(rf"\bfree\s*\(\s*{v}\s*\)", seg):
                        break
                    if re.search(rf"\b{v}\b", rm.group(1)):
                        continue
                    if re.search(rf"if\s*\([^)]*(?:!\s*{v}\b|\b{v}\s*==\s*(?:NULL|0))[^)]*\)\s*\{{?\s*$", seg[-120:]):
                        continue                                     # return on the allocation-failed path
                    if re.search(rf"(?:=|\(|,)\s*{v}\s*(?:;|,|\))", seg):          # pointer handed elsewhere
                        break
                    yield ctx.finding("MEM006", sf, off + m.end() + rm.start(), fn, severity="MEDIUM", confidence="low",
                                      title="Possible leak on early return",
                                      description=f"`{var}` allocated in {fn.name}() is not freed before this return.")
                    break


# ====================================================================================================
# Concurrency / interrupts
# ====================================================================================================
_WRITE_OPS = r"(?:=(?!=)|\+\+|--|[-+*/|&^%]=|<<=|>>=)"


def _writes(body: str, name: str) -> list[re.Match]:
    n = re.escape(name)
    pats = [rf"(?<![\w.>])\b{n}\b\s*(?:\[[^\]]*\]\s*)*(?:\.\w+\s*)?{_WRITE_OPS}", rf"(?:\+\+|--)\s*\b{n}\b(?!\s*\()"]
    out = []
    for p in pats:
        out.extend(re.finditer(p, body))
    return out


def _rmw(body: str, name: str) -> list[re.Match]:
    n = re.escape(name)
    pats = [rf"(?<![\w.>])\b{n}\b\s*(?:\[[^\]]*\]\s*)*(?:\+\+|--|[-+*/|&^%]=|<<=|>>=)", rf"(?:\+\+|--)\s*\b{n}\b(?!\s*\()"]
    out = []
    for p in pats:
        out.extend(re.finditer(p, body))
    return out


def _is_local(ctx: Ctx, fn: Function, body: str, name: str) -> bool:
    if any(p.name == name for p in fn.params):
        return True
    return name in local_decls(body, ctx.ss)


def _visible_global(ss, fn_file: str, name: str):
    """Definitions of `name` that code in `fn_file` can actually refer to (statics are file-local)."""
    defs = ss.variables.get(name, [])
    vis = [v for v in defs if not v.is_static or v.file == fn_file or v.file.endswith(".h")]
    # a static in file A is invisible in file B unless B also declares an extern/global of the same name
    if not any(not v.is_static for v in defs):
        vis = [v for v in defs if v.file == fn_file]
    return [v for v in vis if not v.is_const]


def _isr_shared(ctx: Ctx):
    """Globals written from ISR context: name -> list[(function, SourceFile, offset)]."""
    ss = ctx.ss
    globs = {n for n, vs in ss.variables.items() if any(not v.is_const for v in vs)}
    writes: dict[str, list] = defaultdict(list)
    for fnname in ss.isr_reach:
        for fn in ss.functions.get(fnname, []):
            sf = ss.files[fn.file]
            body = sf.body(fn)
            off = sf.body_offset(fn)
            ldecl = local_decls(body, ss)
            for g in globs:
                if g in ldecl or any(p.name == g for p in fn.params) or not re.search(rf"\b{re.escape(g)}\b", body):
                    continue
                if not _visible_global(ss, fn.file, g):
                    continue
                for m in _writes(body, g):
                    writes[g].append((fn, sf, off + m.start()))
                    break
    return writes


def _is_aggregate(ss, name: str) -> bool:
    """struct/union typed global (volatility is per member, so a name-level `volatile` test is unreliable)."""
    for v in ss.variables.get(name, []):
        toks = QUAL_RE.sub(" ", v.ctype).replace("*", " ").split()
        if toks and not (toks[-1] in ELEM_BYTES or toks[-1] in ss.enums or TYPE_HINT.search(toks[-1]) and not toks[-1].endswith("_TypeDef")):
            return True
    return False


@rule("CONC001", "ISR-shared variable is not volatile", "concurrency", "MEDIUM",
      "The variable is written from interrupt context and read elsewhere but lacks `volatile`, so the compiler may keep it in a register.",
      "A flag polled in the main loop can be hoisted out of the loop (-O2): the stove ignores a key press, a timeout, or an I2C completion forever.",
      "Declare the variable `volatile` (and, for multi-word data, protect with a critical section or double-buffer).")
def conc001(ctx: Ctx) -> Iterator[Finding]:
    ss = ctx.ss
    writes = _isr_shared(ctx)
    for name, sites in sorted(writes.items()):
        if ss.is_volatile_global(name):
            continue
        defs = ss.global_defs(name)
        if not defs:
            continue
        readers = []
        for sf, fn, body, off in ctx.functions():
            if fn.name in ss.isr_reach or not re.search(rf"\b{re.escape(name)}\b", body):
                continue
            if _is_local(ctx, fn, body, name) or not _visible_global(ss, fn.file, name):
                continue
            readers.append((sf, fn, body))
        if not readers:
            continue
        polled = any(re.search(rf"while\s*\(\s*!?\s*{re.escape(name)}\b[^;{{]*\)", b) for _, _, b in readers)
        is_arr = any(d.is_array for d in defs)
        agg = _is_aggregate(ss, name)
        sev = "LOW" if (is_arr or agg) else ("HIGH" if polled else "MEDIUM")
        fn, sf, o = sites[0]
        yield ctx.finding("CONC001", sf, o, fn, severity=sev, confidence="low" if agg else ("high" if polled else "medium"),
                          key=name, description=(
                              f"`{name}` is written in {', '.join(sorted({s[0].name for s in sites})[:3])} (interrupt context) and used in "
                              f"{', '.join(sorted({r[1].name for r in readers})[:4])} but is not volatile."
                              + (" It is polled in a `while` condition, which the compiler may hoist." if polled else "")))


@rule("CONC002", "Non-atomic read-modify-write on ISR-shared data", "concurrency", "MEDIUM",
      "Main-context code increments/ORs a variable that an interrupt also writes, outside a critical section (LDR/ADD/STR is interruptible on Cortex-M0+).",
      "Lost updates: counters drift, flags set by the ISR are cleared by the main loop, events are dropped or processed twice.",
      "Wrap the RMW in `__disable_irq()/__set_PRIMASK` (restore the saved mask), or let only one context write the variable.")
def conc002(ctx: Ctx) -> Iterator[Finding]:
    ss = ctx.ss
    writes = _isr_shared(ctx)
    for name in sorted(writes):
        isr_fn = writes[name][0][0]
        for sf, fn, body, off in ctx.functions():
            if fn.name in ss.isr_reach or _is_local(ctx, fn, body, name) or not _visible_global(ss, fn.file, name):
                continue
            for m in _rmw(body, name):
                before = body[: m.start()]
                protected = re.search(r"__disable_irq|__set_PRIMASK\s*\(\s*1|NVIC_DisableIRQ|__get_PRIMASK|CRITICAL|taskENTER", before) \
                    and not re.search(r"__enable_irq\s*\(\s*\)\s*;[^;]*$|__set_PRIMASK\s*\(\s*\w*\s*\)\s*;[^;]*$", before)
                if protected:
                    continue
                yield ctx.finding("CONC002", sf, off + m.start(), fn, key=f"{name}@{fn.name}", confidence="medium",
                                  description=f"`{name}` is modified with a read-modify-write in {fn.name}() while {isr_fn.name}() (interrupt) also writes it.")
                break


@rule("WDT001", "Watchdog is fed from interrupt context", "watchdog", "HIGH",
      "WDT_Restart() is reachable from an ISR. Timer interrupts keep firing while the main loop is stuck, so the watchdog never expires.",
      "The watchdog no longer supervises the main loop: a lockup in the state machine, GSM/AT handling, flash or I2C code freezes the stove permanently instead of triggering a reset.",
      "Feed the watchdog only from the main loop after all supervised tasks have made progress (e.g. each task sets a bit; the feeder requires all bits), or use a window watchdog.")
def wdt001(ctx: Ctx) -> Iterator[Finding]:
    ss = ctx.ss
    for fnname, path in sorted(ss.isr_reach.items()):
        for fn in ss.functions.get(fnname, []):
            sf = ss.files[fn.file]
            body = sf.body(fn)
            for m in re.finditer(r"\bWDT_Restart\s*\(", body):
                yield ctx.finding("WDT001", sf, sf.body_offset(fn) + m.start(), fn, confidence="high",
                                  description=f"WDT_Restart() in {fn.name}(), reachable from interrupt via {' -> '.join(path)}. "
                                              f"A hung main loop will not cause a watchdog reset.")


@rule("ISR001", "Blocking or slow call reachable from an ISR", "concurrency", "HIGH",
      "An interrupt handler (directly or through callees) reaches a blocking API such as delay(), AT-command exchange or printf().",
      "Long ISRs starve other interrupts (I2C slave timing, touch scan, RTC tick), miss deadlines and can deadlock against main-context code.",
      "Set a flag/queue an event in the ISR and do the work in the main loop.")
def isr001(ctx: Ctx) -> Iterator[Finding]:
    ss = ctx.ss
    blocking = set(ctx.cfg.get("analysis.blocking_apis", []))
    best: dict[str, tuple[str, list[str]]] = {}                    # blocking api -> (caller, shortest path)
    for fnname, path in sorted(ss.isr_reach.items(), key=lambda kv: len(kv[1])):
        # the call graph only holds functions defined in the build; library/ROM blocking APIs (printf, vendor delay) must be matched by name
        fn0 = ss.functions[fnname][0]
        raw_calls = {c for c, _ in calls_in(ss.files[fn0.file].body(fn0))}
        for callee in sorted((set(ss.callgraph.get(fnname, ())) | raw_calls) & blocking):
            if callee not in best:
                best[callee] = (fnname, path + [callee])
    for callee, (fnname, path) in sorted(best.items()):
        fn = ss.functions[fnname][0]
        sf = ss.files[fn.file]
        m = re.search(rf"\b{re.escape(callee)}\b", sf.body(fn))
        direct = len(path) <= 3
        yield ctx.finding("ISR001", sf, sf.body_offset(fn) + (m.start() if m else 0), fn, key=f"->{callee}",
                          severity="HIGH" if direct else "MEDIUM", confidence="high" if direct else "low",
                          title=f"{callee}() reachable from interrupt context",
                          description=f"Shortest static path: {' -> '.join(path)}. "
                                      + ("" if direct else "Long call chain: verify the path is feasible (argument/state dependent)."))


@rule("ISR002", "Flash erase/program reachable from interrupt context", "concurrency", "HIGH",
      "An interrupt handler can reach code that erases or programs internal flash (e.g. closing a cooking session and appending it to the store).",
      "A page erase stalls the CPU for tens of milliseconds inside the ISR: I2C slave timing to the power boards and the touch scan are missed. The session store is also not re-entrant, "
      "so an interrupt that appends while main-context code is mid-write can corrupt the ring store or the aggregate journal (lost or garbled cooking records).",
      "Do not touch flash from an ISR: set a `session_close_pending` flag in the ISR and perform closeSession()/store writes from the main loop (or guard the store with a lock and defer from ISR).")
def isr002(ctx: Ctx) -> Iterator[Finding]:
    ss = ctx.ss
    pats = ctx.cfg.get("analysis.flash_api_regex", r"\bFLASH_(?:ErasePage|ProgramWordData|MassErase|ProgramWord)\w*\s*\(|\bFLASH_\w*(?:Erase|Program)\w*\s*\(")
    sinks: dict[str, tuple[SourceFile, Function, int]] = {}
    for sf, fn, body, off in ctx.functions():
        m = re.search(pats, body)
        if m:
            sinks[fn.name] = (sf, fn, off + m.start())
    if not sinks:
        return
    for root in ss.isr_roots:
        reach = ss.reachable([root])
        hits = sorted((len(p), n) for n, p in reach.items() if n in sinks)
        if not hits:
            continue
        _, nearest = hits[0]
        path = reach[nearest]
        sf, fn, o = sinks[nearest]
        isr_fn = ss.functions[root][0]
        yield ctx.finding("ISR002", ss.files[isr_fn.file], isr_fn.body_start, isr_fn, line=isr_fn.line, key=f"{root}->flash",
                          confidence="high" if len(path) <= 5 else "medium",
                          description=f"{root}() reaches a flash erase/program in {nearest}() ({sf.rel}:{sf.line_of(o)}) via "
                                      f"{' -> '.join(path)}. {len(hits)} flash routine(s) reachable.")


# ====================================================================================================
# Loops, retries, time
# ====================================================================================================
_HW_POLL = re.compile(r"(?:GetFlagStatus|GetStatus|GetITStatus|_IsBusy|IsBusy|IsReady|_Busy|Busy\b|->SR\b|->SRR\b|->SR\s*&|FLAG|_GetFlag)", re.I)
_BOUNDING = re.compile(r"(?i)timeout|tmo|retry|retries|attempt|tries|\bcnt\b|count|elapsed|deadline|remaining|left\b|bftm0_ct|device_time|epoch|mono|tick|\bi\b|\bj\b|\bn\b")
_COMM = re.compile(r"(?i)GSM|sendTo|send_at|mqtt|connect|AT\+|network|netopen|modem|uart")


def _loop_body(body: str, hdr_end: int) -> tuple[str, int]:
    j = hdr_end
    while j < len(body) and body[j].isspace():
        j += 1
    if j < len(body) and body[j] == "{":
        e = match_brace(body, j)
        return body[j + 1: e], e + 1
    e = body.find(";", j)
    return body[j: e + 1 if e >= 0 else len(body)], (e + 1 if e >= 0 else len(body))


def _conjunct_counter_updated(cond: str, loop_body: str) -> bool:
    """`while (flag && budget)` is bounded when `budget` is a bare variable the loop body modifies."""
    for part in re.split(r"&&", re.sub(r"[()]", " ", cond)):
        m = re.fullmatch(r"\s*!?\s*([A-Za-z_]\w*)\s*(?:[<>]=?.*)?", part)
        if not m:
            continue
        v = re.escape(m.group(1))
        if re.search(rf"\b{v}\b\s*(?:--|\+\+|[-+*/|&]?=(?!=))|(?:--|\+\+)\s*{v}\b", loop_body):
            return True
    return False


@rule("LOOP001", "Loop without an exit or timeout", "timing", "HIGH",
      "A while/for loop waits on a hardware flag, a condition set elsewhere, or retries a communication step with no timeout, counter or exit.",
      "If the awaited event never happens (modem silent, I2C slave gone, flash busy) the firmware spins forever. Because the watchdog is fed from a timer ISR, nothing resets the stove.",
      "Bound every wait: `uint32_t t0 = now(); while (cond && (now() - t0) < TIMEOUT) {...}` and handle the timeout path explicitly (retry cap, error state, modem power-cycle).")
def loop001(ctx: Ctx) -> Iterator[Finding]:
    ss = ctx.ss
    for sf, fn, body, off in ctx.functions():
        in_isr = fn.name in ss.isr_reach
        for m in re.finditer(r"\b(while|for)\s*\(", body):
            if m.start() > 0 and re.search(r"\}\s*$", body[max(0, m.start() - 4): m.start()]) and False:
                continue
            cond_end = match_brace(body, m.end() - 1, "(", ")")
            cond = body[m.end(): cond_end]
            # `do { } while (cond);` tail: the closing while has no body
            if re.match(r"\s*;", body[cond_end + 1:]) and re.search(r"\}\s*$", body[max(0, m.start() - 40): m.start()]):
                lb, cond_is_do = "", True
            else:
                lb, _ = _loop_body(body, cond_end + 1)
                cond_is_do = False
            ctext = cond.strip()
            forever = (m.group(1) == "while" and re.fullmatch(r"(?:1|true|TRUE|!0)", ctext)) or \
                      (m.group(1) == "for" and re.fullmatch(r"\s*;\s*;\s*", cond))
            has_exit = re.search(r"\b(break|return|goto)\b", lb)
            if forever:
                if has_exit or fn.name == "main":
                    continue
                # HardFault/NMI "park" loops are deliberate; the reset comes from the watchdog starving
                if fn.name in ("HardFault_Handler", "NMI_Handler", "Default_Handler", "SVC_Handler", "PendSV_Handler"):
                    continue
                yield ctx.finding("LOOP001", sf, off + m.start(), fn, severity="HIGH", confidence="high", key=f"forever@{fn.name}",
                                  title="Infinite loop with no exit",
                                  description=f"{fn.name}() contains an endless loop with no break/return. Reaching it halts the stove.")
                continue
            if m.group(1) == "for":
                continue
            if cond_is_do or has_exit:
                continue
            bound_text = ctext + " " + lb
            if re.search(r"\+\+|--", ctext):
                continue                                              # countdown in the condition: `while (n--)`
            if re.search(r"(?i)getchar\s*\(|_pop\s*\(|dequeue|readbyte|_read\w*\s*\(", ctext):
                continue                                              # drain loop: ends when the source runs dry
            if _conjunct_counter_updated(ctext, lb):
                continue
            polling_hw = bool(_HW_POLL.search(ctext))
            trivial_body = len(re.sub(r"[\s;{}]", "", lb)) < 3 or not re.search(r"[A-Za-z_]", re.sub(r"\b(delay|__NOP|__nop|WFI|__WFI)\b\s*\([^)]*\)", "", lb))
            if _BOUNDING.search(bound_text) and not polling_hw:
                continue
            if polling_hw and re.search(r"(?i)timeout|tmo|retry|\b\w*ct\b|\bcnt\b|\bcount|\btries\b", bound_text):
                continue
            retry = bool(_COMM.search(lb)) and re.match(r"\s*!", ctext) is not None
            if not (polling_hw or trivial_body or retry):
                continue
            sev = "HIGH" if (polling_hw or retry or in_isr) else "MEDIUM"
            kind = "retry loop" if retry else ("hardware flag poll" if polling_hw else "busy wait")
            yield ctx.finding("LOOP001", sf, off + m.start(), fn, severity=sev, confidence="medium" if kind != "busy wait" else "low",
                              key=f"{kind}:{fn.name}:{re.sub(chr(32), '', ctext)[:60]}", title=f"Unbounded {kind}",
                              description=f"`while ({ctext[:80]})` in {fn.name}() has no timeout, retry cap or exit ({kind})"
                                          + (" and runs in interrupt context." if in_isr else "."))


@rule("TIME001", "Wrap-around-unsafe time comparison", "timing", "MEDIUM",
      "A timestamp is compared with `<`/`>` against `now + delta` (or another timestamp) instead of using unsigned subtraction.",
      "At 32-bit wrap (49.7 days of continuous uptime for a 1 ms tick) the comparison inverts once: a timeout fires immediately (retry storm, early upload) or is skipped for a full counter period.",
      "Compare elapsed time: `(uint32_t)(now - start) >= timeout`, or `(int32_t)(now - deadline) >= 0`.")
def time001(ctx: Ctx) -> Iterator[Finding]:
    tb = ctx.cfg.get("analysis.timebase", {})
    ms = set(tb.get("ms", []))
    sec = set(tb.get("sec", []))
    ticks = ms | sec
    if not ticks:
        return
    tick_re = "|".join(re.escape(t) for t in sorted(ticks, key=len, reverse=True))
    deadline_re = r"(?:next|deadline|until|expire|due|end)\w*"
    cmp_pat = re.compile(rf"([^;(){{}}&|?:]*\b(?:{tick_re})\b[^;(){{}}&|?:<>=!]*?)(<=|>=|<|>)(?!<|>)([^;(){{}}&|?:]*)")
    for sf, fn, body, off in ctx.functions():
        for m in cmp_pat.finditer(body):
            lhs, op, rhs = m.group(1), m.group(2), m.group(3)
            ls, rs = lhs.strip(), rhs.strip()
            if "-" in ls.replace("->", "") or "-" in rs.replace("->", ""):
                continue                                                 # already a difference
            tick_l = re.search(rf"\b(?:{tick_re})\b", ls)
            tick_r = re.search(rf"\b(?:{tick_re})\b", rs)
            other = rs if tick_l else ls
            if not ((("+" in other) or re.search(deadline_re, other, re.I)) and (tick_l or tick_r)):
                continue
            if re.fullmatch(r"\s*(?:0|\d+)\s*", other):
                continue
            tv = (tick_l or tick_r).group(0)
            base = re.search(r"[A-Za-z_]\w*", other)
            if base and re.search(rf"\|\|\s*\(?\s*\b{re.escape(tv)}\b\s*<\s*{re.escape(base.group(0))}\b", body[m.start(): m.end() + 160]):
                continue                                                 # explicit wrap guard: `|| now < base`
            unit_ms = tv in ms
            yield ctx.finding("TIME001", sf, off + m.start(), fn, severity="LOW",
                              confidence="medium" if unit_ms else "low", key=f"{tv}:{re.sub(chr(32), '', ls + op + rs)[:70]}",
                              description=f"`{(ls + ' ' + op + ' ' + rs).strip()[:90]}` in {fn.name}(): tick `{tv}` is "
                                          f"{'a 1 ms 32-bit counter (wraps in 49.7 days)' if unit_ms else 'a seconds counter'}.")


@rule("ARITH001", "Integer constant expression overflows", "arithmetic", "HIGH",
      "A product of integer constants exceeds the range of `int` (32-bit on this MCU) without an unsigned/long suffix, so evaluation overflows before conversion.",
      "Undefined behaviour / silently wrong timeout or size (e.g. 24*60*60*1000 = 86 400 000 fits, 49*24*3600*1000 does not).",
      "Add `UL` to one operand (e.g. 24UL*60*60*1000) and check the result fits the destination type.")
def arith001(ctx: Ctx) -> Iterator[Finding]:
    chain = re.compile(r"(?<![\w.])((?:0[xX][0-9a-fA-F]+|\d+|[A-Z_][A-Z0-9_]{2,})[uUlL]*(?:\s*\*\s*(?:0[xX][0-9a-fA-F]+|\d+|[A-Z_][A-Z0-9_]{2,})[uUlL]*)+)(?![\w.(\[])")
    seen: set[tuple[str, str]] = set()
    for sf in ctx.ss.c_files + ctx.ss.h_files:
        texts = [(sf.code, 0)]
        for name, val in sf.defines.items():
            texts.append((val, -1))
        for text, base in texts:
            for m in chain.finditer(text):
                expr = m.group(1)
                if re.search(r"\.\d|\d\.", expr):
                    continue
                v = eval_const(expr, ctx.ss.macros)
                if v is None:
                    continue
                unsigned = bool(re.search(r"\d[uU]|\d[lL]|U\b", expr)) or any(
                    re.search(r"\d[uUlL]", ctx.ss.macros.get(t, "")) for t in re.findall(r"[A-Z_][A-Z0-9_]{2,}", expr))
                limit = 0xFFFFFFFF if unsigned else 0x7FFFFFFF
                if v <= limit:
                    continue
                key = (sf.rel, re.sub(r"\s+", "", expr))
                if key in seen:
                    continue
                seen.add(key)
                off = m.start() if base == 0 else sf.raw.find(expr)
                yield ctx.finding("ARITH001", sf, max(off, 0), None, key=key[1], confidence="medium",
                                  description=f"`{expr.strip()}` evaluates to {v} which exceeds {'unsigned' if unsigned else 'signed'} 32-bit range.")


@rule("ARITH002", "Division or modulo by an unchecked variable", "arithmetic", "LOW",
      "The divisor is a variable with no preceding zero check in the function.",
      "Division by zero on Cortex-M0+ (software divide) returns 0 or traps depending on the runtime, giving a wrong power/energy/time value instead of an error.",
      "Validate divisors from configuration, sensors or the network before use.")
def arith002(ctx: Ctx) -> Iterator[Finding]:
    for sf, fn, body, off in ctx.functions():
        reported: set[str] = set()
        for m in re.finditer(r"(?<![/*\w])[\w\)\]]\s*([/%])\s*(?![/*=])\(?\s*([A-Za-z_]\w*)\b(?!\s*\()", body):
            d = m.group(2)
            if d in reported or d in KEYWORDS or d.isupper() or d in ctx.ss.macros or re.fullmatch(r"[A-Z_0-9]+", d):
                continue
            pre = body[: m.start()]
            if re.search(rf"\b{re.escape(d)}\b\s*(?:!=|==|>|<|>=|<=)\s*0|\b(?:if|while)\s*\(\s*!?\s*{re.escape(d)}\s*\)|{re.escape(d)}\s*(?:&&|\?)|&&\s*{re.escape(d)}\b|\b{re.escape(d)}\s*=\s*[1-9]|0\s*(?:<|!=)\s*{re.escape(d)}\b", pre):
                continue
            if re.search(r"\bfloat\b|\bdouble\b|\d\.\d", body[max(0, m.start() - 120): m.end() + 40]):
                continue
            reported.add(d)
            yield ctx.finding("ARITH002", sf, off + m.start(), fn, key=f"{fn.name}:{d}", confidence="low",
                              description=f"`{m.group(1)} {d}` in {fn.name}() with no zero check on `{d}`.")


@rule("ARITH003", "Assignment used as condition", "logic", "MEDIUM",
      "`if (a = b)` assigns instead of comparing.",
      "Branch always (or never) taken; typical cause of state machine paths that cannot be reached.",
      "Use `==`; if the assignment is intended, add an explicit comparison and a comment.")
def arith003(ctx: Ctx) -> Iterator[Finding]:
    for sf, fn, body, off in ctx.functions():
        for m in re.finditer(r"\b(?:if|while)\s*\(", body):
            e = match_brace(body, m.end() - 1, "(", ")")
            cond = body[m.end(): e]
            top, depth = [], 0                                       # keep only paren-depth-0 text: `(x = f()) < 0` is an idiom
            for ch in cond:
                if ch == "(":
                    depth += 1
                elif ch == ")":
                    depth -= 1
                elif depth == 0:
                    top.append(ch)
            c2 = re.sub(r"==|!=|<=|>=|\+=|-=|\*=|/=|\|=|&=|\^=|<<=|>>=", "  ", "".join(top))
            if re.search(r"(?<![=!<>])=(?!=)", c2):
                yield ctx.finding("ARITH003", sf, off + m.start(), fn, confidence="medium",
                                  description=f"assignment inside condition `{cond.strip()[:70]}` in {fn.name}().")


# ====================================================================================================
# API / return values / printf
# ====================================================================================================
_PRINTF_FAMILY = {"printf": 0, "sprintf": 1, "snprintf": 2, "DLOG": 1, "DLOGW": 1, "DLOGE": 1, "DLOGD": 1, "dlog_line": 2,
                  "sim_printf": 0, "fprintf": 1, "vsnprintf": 2}


@rule("API001", "printf-style format/argument mismatch", "api-misuse", "HIGH",
      "The number of conversions in the format string differs from the number of arguments.",
      "Reads garbage from the stack (or leaks it into logs/payloads) and can fault on a bad `%s`.",
      "Fix the argument list; compile with -Wformat and annotate wrappers with __attribute__((format(printf,...))).")
def api001(ctx: Ctx) -> Iterator[Finding]:
    names = "|".join(sorted(_PRINTF_FAMILY, key=len, reverse=True))
    for sf, fn, body, off in ctx.functions():
        for m in re.finditer(rf"\b({names})\s*\(", body):
            close = match_brace(body, m.end() - 1, "(", ")")
            spans = split_args_spans(body[m.end(): close])
            args = [body[m.end() + a: m.end() + b].strip() for a, b in spans]
            fi = _PRINTF_FAMILY[m.group(1)]
            if len(args) <= fi:
                continue
            a0 = off + m.end() + spans[fi][0]
            raw_arg = sf.raw[a0: off + m.end() + spans[fi][1]]
            lits = re.fullmatch(r'\s*(?:"(?:\\.|[^"\\])*"\s*)+', raw_arg)
            if not lits:
                continue                                              # format built from macros: cannot count
            fmt = "".join(re.findall(r'"((?:\\.|[^"\\])*)"', raw_arg))        # adjacent literals concatenate
            convs = re.findall(r"%(?:[-+ #0]*)(\*|\d+)?(?:\.(\*|\d+))?(?:hh|h|ll|l|z|t|j|L)?([a-zA-Z%])", fmt)
            need = 0
            for w, p, c in convs:
                if c == "%":
                    continue
                need += 1 + (w == "*") + (p == "*")
            given = len(args) - fi - 1
            if "%" in fmt and need != given:
                yield ctx.finding("API001", sf, off + m.start(), fn, confidence="high",
                                  description=f"{m.group(1)}() in {fn.name}(): format expects {need} argument(s), {given} given.")


@rule("ERR001", "Return value of a fallible call is ignored", "error-handling", "LOW",
      "A function that reports success/failure (flash, store, send, connect, ...) is called as a bare statement.",
      "Failures (flash erase/program, write verify, modem command) pass silently; the firmware continues as if the operation succeeded, losing sessions or leaving the modem in a wrong state.",
      "Check the result and take the defined recovery path (retry with bound, mark block bad, log + escalate), or cast to (void) with a comment where ignoring is intended.")
def err001(ctx: Ctx) -> Iterator[Finding]:
    ss = ctx.ss
    rx = re.compile(ctx.cfg.get("analysis.fallible_name_regex", "(?i)(erase|program|flash|write|read|save|store|send|connect|init)"))
    critical = re.compile(r"(?i)(erase|program|flash|write|verify|backup|restore|save|store|publish|download)")
    ret_fns = {n for n, fl in ss.functions.items() if fl[0].returns_value and rx.search(n)}
    sites: dict[str, list] = defaultdict(list)
    for sf, fn, body, off in ctx.functions():
        for m in re.finditer(r"(?:(?<=[;{}])|(?<=\)\s)|^)\s*([A-Za-z_]\w*)\s*\(", body):
            n = m.group(1)
            if n in ret_fns and n != fn.name:
                sites[n].append((sf, fn, off + m.start(1)))
    for callee, lst in sorted(sites.items()):
        sf, fn, o = lst[0]
        extra = ", ".join(f"{s[1].name}():{s[0].line_of(s[2])}" for s in lst[1:6])
        yield ctx.finding("ERR001", sf, o, fn, key=callee,
                          severity="MEDIUM" if critical.search(callee) else "LOW", confidence="medium",
                          title=f"Return value of {callee}() ignored ({len(lst)} call site{'s' if len(lst) != 1 else ''})",
                          description=f"{callee}() returns a status but {len(lst)} call(s) discard it: {fn.name}():{sf.line_of(o)}"
                                      + (f", {extra}" if extra else "") + ("..." if len(lst) > 6 else ""))


# ====================================================================================================
# Structure
# ====================================================================================================
@rule("STACK001", "Large local buffer on a tiny stack", "resource", "MEDIUM",
      "A function allocates a large automatic array; the application stack is only a few hundred words.",
      "Stack overflow silently overwrites the heap/BSS (the stack grows toward the .bss/heap on this MCU): random corruption that only appears with deep call chains (GSM + payload + log).",
      "Make the buffer static (single-use) or shared, shrink it, or measure peak stack with a canary and pin the budget in a test.")
def stack001(ctx: Ctx) -> Iterator[Finding]:
    stack = int(ctx.cfg.get("analysis.stack_bytes", 2560))
    for sf, fn, body, off in ctx.functions():
        total, parts = 0, []
        for name, (ctype, dims, ptr) in local_decls(body, ctx.ss).items():
            if not dims or ptr or "static" in ctype:
                continue
            eb = _elem_bytes(ctype)
            n = 1
            for d in dims:
                c = eval_const(d, ctx.ss.macros)
                n = None if (c is None or n is None) else n * c
            if eb and n:
                total += eb * n
                parts.append(f"{name}[{n * eb} B]")
        if total >= 256:
            pct = 100 * total // stack
            sev = "HIGH" if total >= 1024 else "MEDIUM"
            yield ctx.finding("STACK001", sf, fn.body_start, fn, severity=sev,
                              key=fn.name, confidence="high", line=fn.line,
                              description=f"{fn.name}() has {total} bytes of local arrays ({', '.join(parts[:4])}) = {pct}% of the {stack} byte stack.")


@rule("RECUR001", "Recursion (direct or mutual)", "resource", "MEDIUM",
      "The call graph contains a cycle.",
      "Unbounded recursion overflows the (very small) stack. Re-entrancy through blocking helpers (delay -> event loop -> handler -> delay) can also corrupt state.",
      "Break the cycle or prove a depth bound; where a re-entrancy guard exists, keep it and add a test that nests the maximum depth.")
def recur001(ctx: Ctx) -> Iterator[Finding]:
    ss = ctx.ss
    for comp in ss.sccs():
        guards = []
        for n in comp:
            for fn in ss.functions.get(n, []):
                if re.search(r"if\s*\(\s*\w*(?:busy|reent|in_progress|running)\w*\s*\)\s*return|if\s*\(\s*\w*(?:busy|reent|in_progress|running)\w*\s*\)", ss.function_body(fn), re.I):
                    guards.append(n)
        fn0 = ss.functions[comp[0]][0]
        sf = ss.files[fn0.file]
        if len(comp) == 1:
            sev, d = ("HIGH" if comp[0] in ss.isr_reach else "MEDIUM"), f"{comp[0]}() calls itself."
        elif guards:
            sev, d = "INFO", (f"{len(comp)} functions form a call cycle ({', '.join(comp[:6])}{'...' if len(comp) > 6 else ''}); "
                              f"re-entrancy is guarded in {', '.join(sorted(set(guards)))}(), which bounds the depth to one nested pass.")
        else:
            sev, d = "MEDIUM", f"{len(comp)} functions form a call cycle: {', '.join(comp[:8])}."
        yield ctx.finding("RECUR001", sf, fn0.body_start, fn0, severity=sev, key="|".join(comp), line=fn0.line, confidence="medium", description=d)


@rule("DEAD001", "Unreferenced function or variable", "dead-code", "INFO",
      "The symbol is defined but never referenced in the build (and not in an assembly/vector table).",
      "Dead code costs flash on a 128 KB part, hides intent, and tends to hold stale assumptions that get called by accident later.",
      "Remove it, or guard it with a build option and document why it is kept.")
def dead001(ctx: Ctx) -> Iterator[Finding]:
    ss = ctx.ss
    entry = set(ctx.cfg.get("analysis.entry_points", []))
    asm_refs: set[str] = set()
    for p in list(ctx.cfg.root.glob("MDK_ARMv5*/*.s")) + list(ctx.cfg.root.glob("project/**/*.s")):
        asm_refs.update(re.findall(r"[A-Za-z_]\w*", p.read_text(errors="replace")))
    decl_refs: dict[str, int] = defaultdict(int)
    for sf in ss.files.values():
        for seg, _ in sf.declarations:
            for n in set(re.findall(r"\b([A-Za-z_]\w*)\s*\(", seg)):
                decl_refs[n] += 1
    for sf in ss.c_files:
        for fn in sf.functions:
            if fn.name in entry or fn.is_isr or fn.name in asm_refs or fn.name.endswith("_IRQHandler"):
                continue
            uses = ss.references(fn.name) - 1 - decl_refs.get(fn.name, 0)
            if uses <= 0:
                yield ctx.finding("DEAD001", sf, fn.body_start, fn, line=fn.line, key=fn.name, confidence="medium",
                                  title=f"Function {fn.name}() is never called",
                                  description=f"{fn.name}() ({fn.end_line - fn.line + 1} lines) has no caller or address-of in the {ss.name} build.")
    for name, defs in sorted(ss.variables.items()):
        d = next((v for v in defs if not v.is_extern), None)
        if not d or d.is_const and d.dims:
            continue
        if name in asm_refs or name in entry:
            continue
        if ss.references(name) <= len([1 for v in defs]):
            sf = ss.files[d.file]
            yield ctx.finding("DEAD001", sf, 0, None, line=d.line, key=f"var:{name}", confidence="low",
                              title=f"Variable {name} is never used", description=f"`{name}` is defined in {d.file}:{d.line} and never referenced.")
    for sf in ss.c_files + ss.h_files:
        for a, b in sf.dead_ranges:
            if b - a >= 3:
                yield ctx.finding("DEAD001", sf, 0, None, line=a, key=f"if0:{a}", confidence="high",
                                  title=f"`#if 0` block of {b - a} lines", description=f"Disabled code at {sf.rel}:{a}-{b}.")


@rule("DEP001", "Circular include dependency", "architecture", "LOW",
      "Headers include each other (directly or through a chain).",
      "Fragile include order, hidden build breaks when one header is edited, and tangled module boundaries that make unit testing harder.",
      "Forward-declare types, move shared types to a leaf header, and keep includes acyclic.")
def dep001(ctx: Ctx) -> Iterator[Finding]:
    g = ctx.ss.include_graph
    seen: set[frozenset[str]] = set()
    state: dict[str, int] = {}
    stack: list[str] = []

    def dfs(n: str) -> Iterator[list[str]]:
        state[n] = 1
        stack.append(n)
        for w in sorted(g.get(n, ())):
            if state.get(w, 0) == 0:
                yield from dfs(w)
            elif state[w] == 1:
                yield stack[stack.index(w):] + [w]
        stack.pop()
        state[n] = 2

    for n in sorted(g):
        if state.get(n, 0) == 0:
            for cyc in dfs(n):
                key = frozenset(cyc)
                if key in seen:
                    continue
                seen.add(key)
                sf = ctx.ss.files[cyc[0]]
                yield ctx.finding("DEP001", sf, 0, None, line=1, key="|".join(sorted(key)), confidence="high",
                                  description="include cycle: " + " -> ".join(cyc))


@rule("LOGIC001", "Inconsistent null handling of a pointer parameter", "logic", "MEDIUM",
      "A pointer parameter is dereferenced before the function checks it for NULL (so the check is either dead or too late).",
      "Hard fault on a NULL argument from a rarely used path (error handling, CLI, OTA).",
      "Check pointer parameters at function entry and return an error code.")
def logic001(ctx: Ctx) -> Iterator[Finding]:
    for sf, fn, body, off in ctx.functions():
        for p in fn.params:
            if not p.is_ptr or not p.name or "const char" in p.ctype and False:
                continue
            n = re.escape(p.name)
            chk = re.search(rf"(?:if\s*\(\s*!?\s*{n}\s*(?:[=!]=\s*(?:NULL|0))?\s*[\)&|]|{n}\s*[=!]=\s*(?:NULL|0)\b|\(\s*{n}\s*\)\s*\?|{n}\s*&&)", body)
            if not chk:
                continue
            deref = re.search(rf"(?:\b{n}\s*->|\*\s*{n}\b(?!\s*[,)]\s*=)|\b{n}\s*\[)", body[: chk.start()])
            if deref:
                yield ctx.finding("LOGIC001", sf, off + deref.start(), fn, key=f"{fn.name}:{p.name}", confidence="medium",
                                  description=f"`{p.name}` is dereferenced in {fn.name}() before its NULL check at line {sf.line_of(off + chk.start())}.")
