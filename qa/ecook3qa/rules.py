"""eCook3 firmware rules: defect classes seen in this code base, encoded so they are caught again automatically.

Each rule is a function (cfg, sources, graph) -> [Finding]. Register new rules in RULES. Rules work on the
comment/string-stripped text from csrc, so commented-out code never triggers them.
"""
from __future__ import annotations

import re
from collections import defaultdict

from . import csrc
from .static_engine import Finding

_CALL = re.compile(r"\b([A-Za-z_]\w*)\s*\(")
_NOT_CALLS = {"if", "for", "while", "switch", "return", "sizeof", "defined", "else"}


class Graph:
    """Call graph over the firmware sources (by name; good enough for C without function pointers)."""

    def __init__(self, sources):
        self.sources = sources
        self.defs = {}                       # name -> (SourceFile, Function)
        self.calls = defaultdict(set)        # caller -> callees
        self.callers = defaultdict(set)
        for sf in sources:
            for fn in sf.functions:
                self.defs.setdefault(fn.name, (sf, fn))
        for sf in sources:
            for fn in sf.functions:
                for m in _CALL.finditer(sf.body(fn)):
                    c = m.group(1)
                    if c in _NOT_CALLS or c == fn.name:
                        continue
                    self.calls[fn.name].add(c)
                    self.callers[c].add(fn.name)

    def isr_functions(self, depth=3) -> dict:
        """IRQ handlers and the firmware functions they call (up to depth) -> the ISR they run under."""
        out = {}
        for name in self.defs:
            if name.endswith("IRQHandler"):
                frontier, seen = [name], {name}
                for _ in range(depth + 1):
                    nxt = []
                    for f in frontier:
                        out.setdefault(f, name)
                        for c in self.calls.get(f, ()):
                            if c in self.defs and c not in seen:
                                seen.add(c); nxt.append(c)
                    frontier = nxt
        return out


def _find(sf, fn, rule, sev, offset_in_body, msg, root, risk, fix, category="firmware"):
    line = sf.line_of(fn.body_start + offset_in_body) if fn else sf.line_of(offset_in_body)
    return Finding(rule=rule, tool="rules", severity=sev, file=sf.rel, line=line, function=fn.name if fn else sf.function_at(line),
                   category=category, message=msg, root_cause=root, risk=risk, fix=fix, snippet=sf.line_text(line)).finish()


# ---------------------------------------------------------------- rules
def r_wdt_in_isr(cfg, sources, g):
    """Watchdog fed from an interrupt: a hung main loop is never reset."""
    out, isr = [], g.isr_functions()
    for sf in sources:
        for fn in sf.functions:
            if fn.name not in isr:
                continue
            b = sf.body(fn)
            for m in re.finditer(r"\bWDT_Restart\s*\(", b):
                heartbeat = re.search(r"\b(alive|heartbeat|main_loop_ok|loop_cnt|wdt_ok)\w*", b, re.I)
                out.append(_find(sf, fn, "FW-WDT-ISR", "medium" if heartbeat else "critical", m.start(),
                                 f"WDT_Restart() is called from interrupt context ({isr[fn.name]})" + ("" if heartbeat else " without a main-loop liveness check"),
                                 "The timer ISR keeps running when the main loop is stuck, so feeding the watchdog there means it can never fire.",
                                 "A main-loop lock-up (blocking modem wait, flash loop, corrupted state) is never recovered. The 2 h shut-off "
                                 "and the UI run in the main loop, while the power board keeps applying the last level: unattended heating.",
                                 "Set a heartbeat flag once per main-loop pass (and in long, bounded waits); feed the watchdog in the ISR only "
                                 "if the flag was set since the last feed, then clear it. Add a sim scenario that hangs the main loop and expects a reset."))
    return out


_TIMEOUT_HINT = re.compile(r"\b\w*(time|timeout|tmo|cnt|count|retry|retries|tick|elapsed|deadline|bftm0_ct|ms|attempt|limit|guard)\w*\b", re.I)


def r_wait_without_timeout(cfg, sources, g):
    """Busy-wait loops on a flag/register with no timeout or exit."""
    out = []
    for sf in sources:
        for fn in sf.functions:
            b = sf.body(fn)
            for m in re.finditer(r"\bwhile\s*\(", b):
                # condition text up to the matching ')'
                d, j = 0, m.end() - 1
                while j < len(b):
                    if b[j] == "(":
                        d += 1
                    elif b[j] == ")":
                        d -= 1
                        if d == 0:
                            break
                    j += 1
                cond = b[m.end():j]
                rest = b[j + 1:j + 2 + 600].lstrip()
                if rest.startswith("{"):
                    d2, k = 0, 0
                    while k < len(rest):
                        if rest[k] == "{":
                            d2 += 1
                        elif rest[k] == "}":
                            d2 -= 1
                            if d2 == 0:
                                break
                        k += 1
                    body = rest[:k + 1]
                else:
                    body = rest.split(";", 1)[0]
                # do { } while (cond);  -> body precedes; skip (handled poorly by regex, rare here)
                if re.search(r"}\s*$", b[max(0, m.start() - 3):m.start()]) and body.startswith(";"):
                    continue
                infinite = cond.strip() in ("1", "true", "TRUE")
                if infinite and fn.name == "main":
                    continue                                    # the super-loop
                hw_wait = re.search(r"(USART|UART|I2C|SPI|FLASH|ADC|Status|_FLAG|->SR|->ISR|RDR|TXDE|ready|busy|done|flag)", cond, re.I)
                if not (infinite or hw_wait):
                    continue
                if re.search(r"(getchar|_read\w*|GetWriteBufferLength)\s*\(", cond) and re.search(r"(-1|EOF|!=\s*0|>=\s*0)", cond):
                    continue                                    # draining a software buffer ends when it is empty
                bounded = re.search(r"(\+\+|--)\s*\w+\s*[<>]=?|\w+\s*(\+\+|--)\s*[<>]=?|[<>]=?\s*(0x[0-9A-Fa-f]+|\d+)\b(?!\s*\))?", cond)
                if bounded and re.search(r"(\+\+|--|[<>]=?\s*\w)", cond) and re.search(r"\w+\s*(\+\+|--)|(\+\+|--)\s*\w+|[<>]", cond):
                    continue                                    # counter bound in the condition
                if _TIMEOUT_HINT.search(cond) or re.search(r"\b(break|return|goto)\b", body) or _TIMEOUT_HINT.search(body):
                    continue
                out.append(_find(sf, fn, "FW-WAIT-NO-TIMEOUT", "high", m.start(),
                                 f"Loop `while ({' '.join(cond.split())[:80]})` has no timeout or exit",
                                 "The loop waits on a hardware/flag condition and nothing bounds it.",
                                 "If the peripheral or the other side never answers, the main loop stalls; with the watchdog fed from an ISR "
                                 "it never recovers (stove UI frozen, shut-off timers stopped).",
                                 "Bound the wait with bftm0_ct (or a counter) and handle the timeout path; log it in debug mode."))
    return out


def r_negated_or_flags(cfg, sources, g):
    """`(!a_changed || !b_changed)` where the intent is 'neither changed' (bug 10 pattern)."""
    out = []
    pat = re.compile(r"!\s*(\w*(?:changed|updated|dirty|modified)\w*)\s*\|\|\s*!\s*(\w*(?:changed|updated|dirty|modified)\w*)")
    for sf in sources:
        for fn in sf.functions:
            for m in pat.finditer(sf.body(fn)):
                out.append(_find(sf, fn, "FW-NEGATED-OR", "medium", m.start(),
                                 f"`!{m.group(1)} || !{m.group(2)}` is true unless both changed",
                                 "De Morgan slip: 'stay as is unless something changed' needs `!a && !b`.",
                                 "A change of only one of the two settings is ignored (e.g. always_on keepAlive/persistentFlag not applied).",
                                 "Use `!a && !b`, or test `a || b` for the change case."))
    return out


def r_rx_buffer_write(cfg, sources, g):
    """Assignments into receive buffers outside receive code."""
    out = []
    pat = re.compile(r"\b(\w*Rx\w*Data\w*|\w*_Rx\w*)\s*\[[^\]]+\]\s*=(?!=)")
    for sf in sources:
        for fn in sf.functions:
            if re.search(r"(Receive|Rx|IRQ|ISR|err_detect|Init|Configuration)", fn.name, re.I):
                continue
            for m in pat.finditer(sf.body(fn)):
                out.append(_find(sf, fn, "FW-RX-WRITE", "medium", m.start(),
                                 f"Write into receive buffer {m.group(1)}[] outside the receive path",
                                 "A transmit or state byte is written into the buffer the I2C slave receive fills; most likely the Tx buffer was meant.",
                                 "The intended frame byte is never sent, and the next received frame silently overwrites the value.",
                                 "Write the transmit buffer (e.g. I2C1_Tx_Data[0]) or remove the line; add an I2C frame check in the sim."))
    return out


def _rhs(text: str, start: int) -> str:
    """Right-hand side of an assignment, up to ';', or a ',' / ')' at depth 0."""
    d, k = 0, start
    while k < len(text):
        c = text[k]
        if c in "([":
            d += 1
        elif c in ")]":
            if d == 0:
                break
            d -= 1
        elif c in ";," and d == 0:
            break
        k += 1
    return text[start:k]


def r_tx_id_inconsistent(cfg, sources, g):
    """The id byte of an I2C transmit frame gets a different constant on one path than on the others, per stove type."""
    sites = defaultdict(list)       # (buffer, context) -> [(value, sf, fn, off, rhs)]
    pat = re.compile(r"\b(I2C\d?_Tx_Data)\s*\[\s*0\s*\]\s*=(?!=)")
    tern = re.compile(r"\s*[\w.>\-]*numberOfPlates\s*==\s*(DOUBLE_STOVE|SINGLE_STOVE)\s*\?\s*(\d+)\s*:\s*(\d+)\s*$")
    for sf in sources:
        for fn in sf.functions:
            b = sf.body(fn)
            for m in pat.finditer(b):
                rhs = _rhs(b, m.end())
                lit = re.fullmatch(r"\s*(\d+)\s*", rhs)
                t = tern.match(rhs)
                if lit:
                    sites[(m.group(1), "any")].append((lit.group(1), sf, fn, m.start(), rhs.strip()))
                elif t:
                    dual, single = (t.group(2), t.group(3)) if t.group(1) == "DOUBLE_STOVE" else (t.group(3), t.group(2))
                    sites[(m.group(1), "dual")].append((dual, sf, fn, m.start(), rhs.strip()))
                    sites[(m.group(1), "single")].append((single, sf, fn, m.start(), rhs.strip()))
    out = []
    for buf in {k[0] for k in sites}:
        known = {ctx: [v for v, *_ in sites.get((buf, ctx), [])] for ctx in ("dual", "single")}
        for ctx in ("dual", "single", "any"):
            lst = sites.get((buf, ctx), [])
            vals = [v for v, *_ in lst]
            if ctx == "any":
                allowed = set(known["dual"]) | set(known["single"])
                if not allowed:                      # buffer used without stove-type context (bus 1): majority rule
                    counts = defaultdict(int)
                    for v in vals:
                        counts[v] += 1
                    if len(counts) < 2:
                        continue
                    allowed = {max(counts, key=counts.get)}
            else:
                counts = defaultdict(int)
                for v in vals:
                    counts[v] += 1
                if len(counts) < 2:
                    continue
                allowed = {max(counts, key=counts.get)}
            for v, sf, fn, off, rhs in lst:
                if v in allowed:
                    continue
                where = f" for a {ctx} stove" if ctx != "any" else ""
                out.append(_find(sf, fn, "FW-TX-ID-MISMATCH", "high", off,
                                 f"{buf}[0] = {v}{where} here (`{rhs}`); the other paths use {'/'.join(sorted(allowed))}",
                                 "The plate/stove-type id byte of the power-board frame differs between code paths.",
                                 "If the power board acts only on its expected id, this frame (often a stop command) is ignored: the plate may keep heating.",
                                 f"Use the same id as the level-command path ({'/'.join(sorted(allowed))}), or document why this path differs; confirm on the bench with a logic analyser."))
    return out


def r_tx_without_crc(cfg, sources, g):
    """Frame payload changed without recomputing the frame CRC."""
    out = []
    any_crc = any("CRC_16" in sf.clean for sf in sources)
    if not any_crc:
        return out
    for sf in sources:
        for fn in sf.functions:
            b = sf.body(fn)
            for buf in set(re.findall(r"\b(I2C\d?_Tx_Data)\s*\[\s*1\s*\]\s*=(?!=)", b)):
                if re.search(re.escape(buf) + r"\s*\[\s*[34]\s*\]\s*=", b) or "CRC_16" in b:
                    continue
                m = re.search(re.escape(buf) + r"\s*\[\s*1\s*\]\s*=", b)
                out.append(_find(sf, fn, "FW-TX-STALE-CRC", "low", m.start(),
                                 f"{buf}[1] (power) changed but the frame CRC bytes [3..4] are not recomputed",
                                 "Only the session-start path recomputes the CRC; other paths send the previous frame's CRC.",
                                 "Harmless only while the power board ignores the CRC; if a board revision checks it, these commands are dropped.",
                                 "Recompute the CRC wherever the frame changes (one helper that sets id, power and CRC together)."))
    return out


def r_hardcoded_serial(cfg, sources, g):
    out = []
    for sf in sources:
        if sf.rel.endswith("cli.c"):
            continue
        for fn in sf.functions:
            for m in re.finditer(r"\bEmulated_EEPROM_Write_Serial_ID\s*\(\s*(0x[0-9A-Fa-f]+|\d+)\s*\)", sf.body(fn)):
                out.append(_find(sf, fn, "FW-HARDCODED-SERIAL", "critical", m.start(),
                                 f"Serial ID {m.group(1)} written with a literal outside the factory CLI",
                                 "Bench shortcut: the serial is programmed on every call, onto flash that is not erased.",
                                 "Every unit's serial becomes the AND of its own and this value (wrong sn, client ID, topics and mid); "
                                 "repeated programming of non-erased flash.",
                                 "Remove before any non-bench build; keep serial programming in the factory CLI only."))
    return out


def r_ignored_flash_result(cfg, sources, g):
    out = []
    pat = re.compile(r"(^|[;{}]\s*)(FLASH_(?:ErasePage|ProgramWordData|MassErase|ProgramHalfWordData))\s*\(", re.M)
    for sf in sources:
        for fn in sf.functions:
            for m in pat.finditer(sf.body(fn)):
                out.append(_find(sf, fn, "FW-FLASH-UNCHECKED", "medium", m.start(2),
                                 f"Return value of {m.group(2)}() ignored",
                                 "The flash driver reports failures (FLASH_COMPLETE vs errors), but the result is dropped.",
                                 "A failed erase/program goes unnoticed: records can be lost or corrupted without the store knowing.",
                                 "Check the result; on failure retry once, then mark the record bad and log it."))
    return out


def r_isr_shared_nonvolatile(cfg, sources, g):
    """Globals written in ISR context but not declared volatile."""
    isr = g.isr_functions(depth=1)
    decls = {}
    decl_pat = re.compile(r"^[ \t]*((?:static\s+|extern\s+|const\s+|volatile\s+)*)(?:unsigned\s+|signed\s+)?(?:u8|u16|u32|vu8|vu16|vu32|uint8_t|uint16_t|uint32_t|int8_t|int16_t|int32_t|int|char|bool|float|long|short)\s+(\w+)\s*(?:\[[^\]]*\])?\s*(?:=[^;]*)?;", re.M)
    for sf in sources:
        for m in decl_pat.finditer(sf.clean):
            # only file-scope declarations
            line = sf.line_of(m.start())
            if sf.function_at(line):
                continue
            quals = m.group(1) or ""
            name = m.group(2)
            typ = m.group(0)
            vol = "volatile" in quals or re.search(r"\bv(u8|u16|u32)\b", typ) is not None
            prev = decls.get(name)
            decls[name] = (prev[0] or vol) if prev else vol, sf, line
    out, seen = [], set()
    for sf in sources:
        for fn in sf.functions:
            if fn.name not in isr:
                continue
            b = sf.body(fn)
            for m in re.finditer(r"(?<![\w.>])(\w+)\s*(?:\[[^\]]*\])?\s*(?:[+\-*/|&^]?=(?!=)|\+\+|--)", b):
                name = m.group(1)
                if name not in decls or name in seen:
                    continue
                if re.search(r"\b(?:u8|u16|u32|vu8|vu16|vu32|uint\w*|int\w*|char|bool|float|double|long|short|unsigned)\s*\*?\s*" + re.escape(name) + r"\b",
                             fn.signature + " " + b):
                    continue                                    # parameter or local of the same name
                vol, dsf, dline = decls[name]
                if vol:
                    continue
                used_elsewhere = any(re.search(r"\b" + re.escape(name) + r"\b", s.body(f)) for s in sources for f in s.functions
                                     if f.name not in isr)
                if not used_elsewhere:
                    continue
                seen.add(name)
                out.append(_find(sf, fn, "FW-ISR-NONVOLATILE", "medium", m.start(),
                                 f"`{name}` is written in interrupt context ({isr[fn.name]}) and used in the main loop, but is not volatile "
                                 f"(declared {dsf.rel}:{dline})",
                                 "Without volatile the compiler may keep the main-loop copy in a register (more so at -O2).",
                                 "Race: the main loop can miss or act on stale values (flags, counters, buffers); behaviour may change with optimisation level.",
                                 "Declare it volatile; for multi-byte values read with interrupts masked or use a snapshot."))
    return out


def r_state_write_outside_fsm(cfg, sources, g):
    out = []
    fsm = cfg.raw.get("fsm", {})
    var, tfn = fsm.get("state_var", "currentState"), fsm.get("transition_function", "enterState")
    for sf in sources:
        for fn in sf.functions:
            if fn.name == tfn:
                continue
            for m in re.finditer(r"(?<![\w.>])" + re.escape(var) + r"\s*=(?!=)", sf.body(fn)):
                out.append(_find(sf, fn, "FW-STATE-BYPASS", "medium", m.start(),
                                 f"`{var}` assigned directly in {fn.name}() instead of through {tfn}()",
                                 f"{tfn}() runs the entry actions (outputs, timers, upload rules); a direct write skips them.",
                                 "State machine corruption: the new state runs without its entry actions (e.g. plate outputs not reset).",
                                 f"Call {tfn}() or document why the entry actions must be skipped."))
    return out


def r_unsafe_string(cfg, sources, g):
    out = []
    for sf in sources:
        for fn in sf.functions:
            for m in re.finditer(r"\b(sprintf|vsprintf|strcpy|strcat|gets)\s*\(", sf.body(fn)):
                out.append(_find(sf, fn, "FW-UNSAFE-STRING", "medium", m.start(),
                                 f"{m.group(1)}() writes without a length limit",
                                 "Unbounded write into a fixed buffer; the length depends on runtime data (ICCID, payload, numbers).",
                                 "Buffer overflow corrupts adjacent RAM (16 KB total, no MPU): random faults or state corruption.",
                                 f"Use snprintf/strncat with sizeof(buf) and check truncation."))
            for m in re.finditer(r"\b(atoi|atol|atof)\s*\(", sf.body(fn)):
                out.append(_find(sf, fn, "FW-ATOI", "low", m.start(),
                                 f"{m.group(1)}() has no error reporting",
                                 "Non-numeric or out-of-range input converts silently (\"abc\" -> 0).",
                                 "Invalid remote/CLI input is accepted as 0 or a truncated value.",
                                 "Use strtol with end-pointer and range checks."))
    return out


def r_modulo_timing(cfg, sources, g):
    out = []
    for sf in sources:
        for fn in sf.functions:
            for m in re.finditer(r"\bbftm0_ct\s*%\s*(\d+)\s*==\s*0", sf.body(fn)):
                out.append(_find(sf, fn, "FW-TICK-MODULO", "low", m.start(),
                                 f"Periodic work keyed on `bftm0_ct % {m.group(1)} == 0`",
                                 "The action runs only if the main loop happens to execute during that exact millisecond.",
                                 "Timing violation: when a main-loop pass takes longer than 1 ms (modem waits, flash), the tick is skipped and the "
                                 "periodic task (mains detection, polling) is delayed by a whole period or more.",
                                 "Use `if ((uint32_t)(bftm0_ct - last) >= N) { last += N; ... }`."))
    return out


RULES = [r_wdt_in_isr, r_wait_without_timeout, r_negated_or_flags, r_rx_buffer_write, r_tx_id_inconsistent, r_tx_without_crc,
         r_hardcoded_serial, r_ignored_flash_result, r_isr_shared_nonvolatile, r_state_write_outside_fsm, r_unsafe_string,
         r_modulo_timing]


def run_all(cfg) -> list:
    sources = csrc.firmware_sources(cfg)
    g = Graph(sources)
    out = []
    for rule in RULES:
        try:
            out += rule(cfg, sources, g)
        except Exception as e:  # a broken rule must not stop the run
            out.append(Finding(rule=f"rule-error:{rule.__name__}", tool="rules", severity="info", file="qa/ecook3qa/rules.py", line=0,
                               message=f"rule {rule.__name__} failed: {e}").finish())
    return out
