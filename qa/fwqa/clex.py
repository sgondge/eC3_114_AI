"""Light-weight C front end.

This is intentionally not a full C parser. Firmware built with Keil ARMCC uses vendor extensions that make
libclang/pycparser brittle without the complete toolchain include tree. Instead we work on a *masked* view of
the source in which comments, string contents and preprocessor lines are blanked while every offset and line
number is preserved. That gives robust function, global, call and enum extraction with exact line numbers.
Where precision matters rules report a confidence level and cppcheck/clang-tidy are run alongside.
"""
from __future__ import annotations

import ast
import bisect
import re
from dataclasses import dataclass, field
from functools import cached_property
from pathlib import Path

KEYWORDS = {
    "if", "else", "while", "for", "do", "switch", "case", "default", "return", "break", "continue", "goto",
    "sizeof", "typedef", "struct", "union", "enum", "static", "extern", "const", "volatile", "register",
    "inline", "__inline", "__INLINE", "void", "char", "short", "int", "long", "float", "double", "signed",
    "unsigned", "defined", "__attribute__", "__asm", "asm", "__irq", "__weak", "__packed",
}

_TOKEN_RE = re.compile(
    r"//[^\n]*|/\*.*?\*/|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'", re.S)


def _blank(m: re.Match[str]) -> str:
    s = m.group(0)
    if s[0] == "/":
        return re.sub(r"[^\n]", " ", s)
    q = s[0]
    return q + re.sub(r"[^\n]", " ", s[1:-1]) + q if len(s) >= 2 else s


def mask_comments_and_strings(text: str) -> str:
    return _TOKEN_RE.sub(_blank, text)


def blank_preprocessor(masked: str) -> tuple[str, list[tuple[int, int]]]:
    """Blank preprocessor directives (with continuations) and inactive `#if 0` regions.

    Returns the code view and the list of (start_line, end_line) 1-based ranges that were `#if 0` (dead code).
    """
    lines = masked.split("\n")
    out: list[str] = []
    dead: list[tuple[int, int]] = []
    stack: list[dict] = []          # each: {'zero': bool, 'in_else': bool, 'start': int}
    cont = False
    active_zero = 0                 # >0 when inside an #if 0 body

    def cur_dead() -> bool:
        return any(s["zero"] and not s["in_else"] for s in stack)

    for ln, line in enumerate(lines, 1):
        stripped = line.strip()
        if cont or stripped.startswith("#"):
            directive = stripped[1:].strip() if stripped.startswith("#") else ""
            if not cont:
                m = re.match(r"(\w+)\s*(.*)", directive)
                kw, rest = (m.group(1), m.group(2)) if m else ("", "")
                if kw in ("if", "ifdef", "ifndef"):
                    zero = kw == "if" and rest.strip() in ("0", "(0)")
                    stack.append({"zero": zero, "in_else": False, "start": ln})
                elif kw in ("else", "elif") and stack:
                    top = stack[-1]
                    if top["zero"] and not top["in_else"]:
                        dead.append((top["start"], ln))
                    top["in_else"] = True
                elif kw == "endif" and stack:
                    top = stack.pop()
                    if top["zero"] and not top["in_else"]:
                        dead.append((top["start"], ln))
            cont = line.rstrip().endswith("\\")
            out.append(" " * len(line))
            continue
        out.append(" " * len(line) if cur_dead() else line)
    return "\n".join(out), dead


class LineMap:
    def __init__(self, text: str) -> None:
        self.starts = [0]
        for m in re.finditer("\n", text):
            self.starts.append(m.end())

    def line(self, offset: int) -> int:
        return bisect.bisect_right(self.starts, offset)

    def line_text(self, text: str, line: int) -> str:
        s = self.starts[line - 1]
        e = self.starts[line] - 1 if line < len(self.starts) else len(text)
        return text[s:e]


def match_brace(code: str, open_idx: int, open_ch: str = "{", close_ch: str = "}") -> int:
    depth = 0
    for i in range(open_idx, len(code)):
        c = code[i]
        if c == open_ch:
            depth += 1
        elif c == close_ch:
            depth -= 1
            if depth == 0:
                return i
    return len(code) - 1


def split_args_spans(s: str) -> list[tuple[int, int]]:
    """(start, end) offsets of each top-level comma separated argument inside s."""
    spans, depth, start = [], 0, 0
    for i, ch in enumerate(s):
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 0:
            spans.append((start, i))
            start = i + 1
    if s[start:].strip() or spans:
        spans.append((start, len(s)))
    return spans


def split_args(s: str) -> list[str]:
    """Split a call argument string at top-level commas."""
    return [s[a:b].strip() for a, b in split_args_spans(s)]


# --------------------------------------------------------------------------------------------------------
@dataclass
class Param:
    ctype: str
    name: str
    is_ptr: bool


@dataclass
class Function:
    name: str
    ret: str
    params: list[Param]
    file: str                      # repo-relative
    line: int
    end_line: int
    body_start: int                # offsets into the owning SourceFile.code
    body_end: int
    is_static: bool = False

    @property
    def is_isr(self) -> bool:
        return bool(re.search(r"(_IRQHandler|_Handler)$", self.name)) and self.name != "main"

    @property
    def returns_value(self) -> bool:
        r = re.sub(r"\b(static|inline|extern|__inline|__INLINE|const|__weak)\b", "", self.ret).strip()
        return r not in ("void", "")


@dataclass
class Variable:
    name: str
    ctype: str
    file: str
    line: int
    is_volatile: bool = False
    is_static: bool = False
    is_extern: bool = False
    is_const: bool = False
    is_ptr: bool = False
    dims: list[str] = field(default_factory=list)
    has_init: bool = False

    @property
    def is_array(self) -> bool:
        return bool(self.dims)


_VOLATILE_TYPEDEF = re.compile(r"^v[us](8|16|32|64)$")
_FUNC_HDR_BAD_START = re.compile(r"^\s*(typedef|struct|union|enum)\b")


def _parse_params(s: str) -> list[Param]:
    s = s.strip()
    if not s or s == "void":
        return []
    out = []
    for a in split_args(s):
        a = a.strip()
        if a == "...":
            continue
        m = re.match(r"(.*?)(\w+)\s*(\[[^\]]*\])?\s*$", a, re.S)
        if not m or not m.group(1).strip():
            out.append(Param(a, "", "*" in a))
            continue
        out.append(Param(m.group(1).strip(), m.group(2), "*" in m.group(1) or bool(m.group(3))))
    return out


class SourceFile:
    """One parsed .c/.h file."""

    def __init__(self, path: Path, rel: str) -> None:
        self.path = path
        self.rel = rel
        self.raw = path.read_text(encoding="utf-8", errors="replace")
        self.masked = mask_comments_and_strings(self.raw)
        self.code, self.dead_ranges = blank_preprocessor(self.masked)
        self.lines = LineMap(self.raw)

    def line_of(self, off: int) -> int:
        return self.lines.line(off)

    def raw_line(self, line: int) -> str:
        return self.lines.line_text(self.raw, line)

    # -- includes / macros -----------------------------------------------------------------------
    @cached_property
    def includes(self) -> list[str]:
        return re.findall(r'^\s*#\s*include\s+"([^"]+)"', self.masked_with_strings, re.M)

    @cached_property
    def masked_with_strings(self) -> str:
        # comments removed but string contents kept: needed for #include "x.h"
        return re.sub(r"//[^\n]*|/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), self.raw, flags=re.S)

    @cached_property
    def defines(self) -> dict[str, str]:
        d: dict[str, str] = {}
        src = self.masked_with_strings
        for m in re.finditer(r"^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)(?!\()[ \t]*((?:[^\n\\]|\\\n)*)", src, re.M):
            d[m.group(1)] = re.sub(r"\\\n", " ", m.group(2)).strip()
        return d

    # -- structure -----------------------------------------------------------------------------------
    @cached_property
    def _toplevel(self) -> tuple[list[Function], list[Variable], list[tuple[str, int]]]:
        code = self.code
        funcs: list[Function] = []
        vars_: list[Variable] = []
        decls: list[tuple[str, int]] = []
        depth = 0
        seg_start = 0
        i, n = 0, len(code)
        pat = re.compile(r"[{};]")
        while i < n:
            m = pat.search(code, i)
            if not m:
                break
            i = m.start()
            c = code[i]
            if c == ";":
                seg = code[seg_start:i]
                decls.append((seg, seg_start))
                v = self._parse_var(seg, seg_start)
                if v:
                    vars_.extend(v)
                seg_start = i + 1
                i += 1
            elif c == "{":
                header = code[seg_start:i]
                close = match_brace(code, i)
                f = self._parse_function_header(header, seg_start, i, close)
                if f:
                    funcs.append(f)
                    seg_start = close + 1
                # else: struct/enum/initialiser body: keep the segment open until the next ';'
                i = close + 1
            else:                                    # stray '}'
                seg_start = i + 1
                i += 1
        return funcs, vars_, decls

    @property
    def functions(self) -> list[Function]:
        return self._toplevel[0]

    @property
    def variables(self) -> list[Variable]:
        return self._toplevel[1]

    @property
    def declarations(self) -> list[tuple[str, int]]:
        return self._toplevel[2]

    def _parse_function_header(self, header: str, seg_off: int, brace: int, close: int) -> Function | None:
        h = header.rstrip()
        if not h.endswith(")") and not re.search(r"\)\s*(\w+\s*)*$", h):
            return None
        if _FUNC_HDR_BAD_START.match(h) or "=" in h.split("(")[0]:
            return None
        h2 = re.sub(r"(\)\s*)(?:__attribute__\s*\(\(.*?\)\)|\w+)\s*$", r"\1", h) if not h.endswith(")") else h
        if not h2.endswith(")"):
            return None
        # find the matching '(' of the final ')'
        depth, k = 0, len(h2) - 1
        while k >= 0:
            if h2[k] == ")":
                depth += 1
            elif h2[k] == "(":
                depth -= 1
                if depth == 0:
                    break
            k -= 1
        if k <= 0:
            return None
        m = re.search(r"([A-Za-z_]\w*)\s*$", h2[:k])
        if not m or m.group(1) in KEYWORDS:
            return None
        name = m.group(1)
        ret = h2[: m.start()].strip()
        ret = re.sub(r"\s+", " ", ret)
        # the segment may contain earlier junk (e.g. a stray macro line); keep only the last statement
        ret = ret.split("}")[-1].split(";")[-1].strip()
        name_off = seg_off + len(header) - len(h) + m.start(1)
        start_line = self.line_of(seg_off + (len(header) - len(header.lstrip())))
        start_line = self.line_of(name_off)
        return Function(
            name=name, ret=ret, params=_parse_params(h2[k + 1:-1]), file=self.rel,
            line=start_line, end_line=self.line_of(close), body_start=brace, body_end=close,
            is_static=bool(re.search(r"\bstatic\b", ret)))

    def _parse_var(self, seg: str, seg_off: int) -> list[Variable] | None:
        s = seg.strip()
        if not s or s.startswith("typedef") or s.startswith("#"):
            return None
        head = s.split("=")[0]
        if "(" in head:                                 # prototype / function pointer / macro use
            return None
        if re.match(r"^(struct|union|enum)\b[^{}]*$", s) and "=" not in s:   # forward declaration
            return None
        # drop initialiser
        has_init = "=" in s
        decl = s.split("=", 1)[0].strip()
        decl = re.sub(r"\{.*\}", "", decl, flags=re.S).strip()
        out: list[Variable] = []
        pieces = split_args(decl)                       # handles "u8 a, b, c"
        base_type = None
        for idx, piece in enumerate(pieces):
            m = re.match(
                r"^(?P<type>(?:[A-Za-z_][\w]*\s+|\*\s*)*?[A-Za-z_]\w*[\s\*]*?)\s*(?P<ptr>\*{0,3})\s*"
                r"(?P<name>[A-Za-z_]\w*)\s*(?P<dims>(?:\[[^\]]*\]\s*)*)$", piece.strip(), re.S) if idx == 0 else None
            if idx == 0:
                if not m:
                    return None
                ctype = (m.group("type") or "").strip()
                if not ctype:
                    return None
                base_type = ctype
                name, ptr, dims = m.group("name"), bool(m.group("ptr")) or ctype.endswith("*"), m.group("dims")
            else:
                m2 = re.match(r"^(\*{0,3})\s*([A-Za-z_]\w*)\s*((?:\[[^\]]*\]\s*)*)$", piece.strip())
                if not m2 or base_type is None:
                    continue
                name, ptr, dims, ctype = m2.group(2), bool(m2.group(1)), m2.group(3), base_type
            words = set(re.findall(r"\w+", ctype))
            if words & {"return", "goto", "break", "continue"}:
                return None
            toks = re.findall(r"\w+", ctype)
            vol = "volatile" in words or any(_VOLATILE_TYPEDEF.match(t) for t in toks)
            out.append(Variable(
                name=name, ctype=re.sub(r"\s+", " ", ctype), file=self.rel, line=self.line_of(seg_off + (len(seg) - len(seg.lstrip()))),
                is_volatile=vol, is_static="static" in words, is_extern="extern" in words, is_const="const" in words,
                is_ptr=ptr, dims=[d.strip()[1:-1].strip() for d in re.findall(r"\[[^\]]*\]", dims)], has_init=has_init))
        return out

    # -- per function helpers -------------------------------------------------------------------------
    def body(self, fn: Function) -> str:
        return self.code[fn.body_start + 1: fn.body_end]

    def body_offset(self, fn: Function) -> int:
        return fn.body_start + 1


CALL_RE = re.compile(r"(?<![\w.>])([A-Za-z_]\w*)\s*\(")
CALL_RE_ANY = re.compile(r"\b([A-Za-z_]\w*)\s*\(")


def calls_in(text: str) -> list[tuple[str, int]]:
    out = []
    for m in CALL_RE_ANY.finditer(text):
        n = m.group(1)
        if n in KEYWORDS:
            continue
        out.append((n, m.start(1)))
    return out


# --------------------------------------------------------------------------------------------------------
_ALLOWED = (ast.Expression, ast.BinOp, ast.UnaryOp, ast.Constant, ast.Add, ast.Sub, ast.Mult, ast.FloorDiv,
            ast.Mod, ast.LShift, ast.RShift, ast.BitAnd, ast.BitOr, ast.BitXor, ast.Invert, ast.USub, ast.UAdd)


def eval_const(expr: str, macros: dict[str, str], depth: int = 0) -> int | None:
    """Evaluate a C integer constant expression made of literals and #defines. None if not constant."""
    if depth > 8 or expr is None:
        return None
    e = expr.strip()
    if not e:
        return None
    e = re.sub(r"\b(0[xX][0-9a-fA-F]+|\d+)[uUlL]+\b", r"\1", e)
    e = re.sub(r"\((?:u8|u16|u32|uint8_t|uint16_t|uint32_t|int|unsigned|long|int32_t|int16_t|int8_t|s32|s16|s8)\)", "", e)
    e = e.replace("/", "//")

    def sub(m: re.Match[str]) -> str:
        n = m.group(0)
        if n in macros:
            v = eval_const(macros[n], macros, depth + 1)
            return f"({v})" if v is not None else "__UNKNOWN__"
        return "__UNKNOWN__"

    e = re.sub(r"\b[A-Za-z_]\w*\b", lambda m: m.group(0) if re.fullmatch(r"0[xX][0-9a-fA-F]+", m.group(0)) else sub(m), e)
    if "__UNKNOWN__" in e:
        return None
    try:
        tree = ast.parse(e, mode="eval")
        if not all(isinstance(n, _ALLOWED) for n in ast.walk(tree)):
            return None
        v = eval(compile(tree, "<c>", "eval"), {"__builtins__": {}}, {})
        return int(v) if isinstance(v, (int, bool)) else None
    except Exception:
        return None


def parse_enums(code: str) -> dict[str, dict[str, int]]:
    """Return {enum_name: {member: value}} (typedef'd and tagged enums) from masked code."""
    result: dict[str, dict[str, int]] = {}
    for m in re.finditer(r"\benum\b\s*([A-Za-z_]\w*)?\s*\{", code):
        open_idx = m.end() - 1
        close = match_brace(code, open_idx)
        body = code[open_idx + 1: close]
        tail = re.match(r"\s*([A-Za-z_]\w*)?\s*[;,]", code[close + 1: close + 80])
        name = (m.group(1) or (tail.group(1) if tail else None))
        if not name:
            name = f"<anon@{open_idx}>"
        members: dict[str, int] = {}
        nxt = 0
        for item in split_args(body):
            if not item:
                continue
            mm = re.match(r"([A-Za-z_]\w*)\s*(?:=\s*(.+))?$", item.strip(), re.S)
            if not mm:
                continue
            if mm.group(2):
                v = eval_const(mm.group(2), {**{k: str(x) for k, x in members.items()}})
                nxt = v if v is not None else nxt
            members[mm.group(1)] = nxt
            nxt += 1
        result[name] = members
    return result
