"""Bug classification taxonomy. The class drives which regression tests are generated and which risks a bug feeds."""
from __future__ import annotations

import re

CATEGORIES = {
    "memory-safety": "Buffer/array bounds, null or dangling pointers, leaks, uninitialised data",
    "concurrency": "ISR / main-loop races, non-atomic shared data, priority and re-entrancy problems",
    "state-machine": "Unreachable, dead-end or soft-locked states, missing transitions or recovery, stuck guards",
    "error-handling": "Ignored return codes, missing timeout/retry/back-off, unhandled failure paths",
    "resource-exhaustion": "Stack/heap/flash/RAM budgets, runaway loops, starvation",
    "timing": "Tick/time wrap-around, clock units mix-up, drift, watchdog interaction",
    "arithmetic": "Integer overflow, truncation, sign, division, wrong scaling",
    "storage-integrity": "Flash wear, torn writes, corrupted or lost records, power-fail consistency",
    "protocol": "Cloud/modem protocol sequencing, duplicates, acknowledgements, payload format",
    "api-misuse": "Wrong library usage (sprintf bounds, format strings, unsafe functions)",
    "dead-code": "Unused functions/branches, dead configuration, circular dependencies",
    "logic": "Plain logic errors (inverted conditions, wrong operand, copy-paste)",
    "tooling": "Agent / environment problem, not a firmware defect",
}

RULE_CATEGORY = {
    "MEM001": "memory-safety", "MEM002": "memory-safety", "MEM003": "memory-safety", "MEM004": "memory-safety", "MEM005": "memory-safety",
    "MEM006": "memory-safety", "CONC001": "concurrency", "CONC002": "concurrency", "WDT001": "timing", "ISR001": "concurrency",
    "ISR002": "storage-integrity", "LOOP001": "resource-exhaustion", "TIME001": "timing", "ARITH001": "arithmetic", "ARITH002": "arithmetic",
    "ARITH003": "arithmetic", "API001": "api-misuse", "ERR001": "error-handling", "STACK001": "resource-exhaustion", "RECUR001": "resource-exhaustion",
    "DEAD001": "dead-code", "DEP001": "dead-code", "LOGIC001": "logic", "MON-BUDGET": "resource-exhaustion", "MON-LEAK": "memory-safety",
    "MON-FRAG": "memory-safety", "MON-STACK": "resource-exhaustion", "MON-TIMING": "timing", "MON-STARVE": "resource-exhaustion",
    "MON-WDT": "timing", "MON-RSTSTORM": "state-machine", "MON-COMM": "protocol", "FWQA-INTERNAL": "tooling",
}

_KEYWORDS = [
    (r"overflow|out of bounds|bounds|null|dangling|use.after|leak|uninit|memcpy|strcpy|sprintf", "memory-safety"),
    (r"race|isr|interrupt|volatile|atomic|re-?entran", "concurrency"),
    (r"state|transition|dead.?end|soft.?lock|unreachable state|stuck|guard", "state-machine"),
    (r"timeout|retry|return value|ignored|back-?off|fail(?:ed|ure) path", "error-handling"),
    (r"stack|heap|ram|flash budget|starv|infinite|unbounded", "resource-exhaustion"),
    (r"wrap|rtc|tick|clock|drift|watchdog|time", "timing"),
    (r"truncat|signed|division|scaling|arith", "arithmetic"),
    (r"erase|wear|journal|store|record|power.?cut|torn|crc|corrupt", "storage-integrity"),
    (r"puback|mqtt|payload|mid\b|modem|at\+|publish|json", "protocol"),
    (r"dead code|unused|circular", "dead-code"),
]


def classify(rule_id: str = "", title: str = "", text: str = "", fsm_code: str = "") -> str:
    if rule_id in RULE_CATEGORY:
        return RULE_CATEGORY[rule_id]
    if fsm_code:
        return "state-machine"
    blob = f"{title} {text}".lower()
    for rx, cat in _KEYWORDS:
        if re.search(rx, blob):
            return cat
    return "logic"
