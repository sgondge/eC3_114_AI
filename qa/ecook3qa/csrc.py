"""Light-weight C source utilities shared by the static rules, the FSM validator and change impact.

Not a C parser: it removes comments and string literals (keeping line numbers), then finds top-level
function definitions by brace matching. That is enough for the firmware's plain C99 style and is far more
robust to vendor headers and Keil extensions than a full parse.
"""
from __future__ import annotations

import re
from dataclasses import dataclass, field
from functools import lru_cache
from pathlib import Path


def strip_comments_and_strings(text: str, keep_strings: bool = False) -> str:
    """Blank out comments (and string/char literals unless keep_strings), preserving newlines and offsets."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif c == "/" and nxt == "*":
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("".join(ch if ch == "\n" else " " for ch in text[i:j]))
            i = j
        elif c in "\"'":
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == "\\" else 1
            j = min(j + 1, n)
            lit = text[i:j]
            out.append(lit if keep_strings else c + "".join(ch if ch == "\n" else " " for ch in lit[1:-1]) + (c if len(lit) > 1 else ""))
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


@dataclass
class Function:
    name: str
    file: str
    start_line: int          # line of the name
    end_line: int            # line of the closing brace
    body_start: int          # offset of '{' in the cleaned text
    body_end: int            # offset of '}' in the cleaned text
    signature: str = ""

    def contains(self, line: int) -> bool:
        return self.start_line <= line <= self.end_line


@dataclass
class SourceFile:
    path: Path
    rel: str
    raw: str
    clean: str                       # comments and strings blanked
    clean_keep_str: str              # comments blanked, strings kept
    functions: list = field(default_factory=list)
    _line_starts: list = field(default_factory=list)

    def line_of(self, offset: int) -> int:
        lo, hi = 0, len(self._line_starts) - 1
        while lo < hi:
            mid = (lo + hi + 1) // 2
            if self._line_starts[mid] <= offset:
                lo = mid
            else:
                hi = mid - 1
        return lo + 1

    def function_at(self, line: int) -> str:
        for f in self.functions:
            if f.contains(line):
                return f.name
        return ""

    def body(self, fn: Function, keep_strings: bool = False) -> str:
        src = self.clean_keep_str if keep_strings else self.clean
        return src[fn.body_start:fn.body_end + 1]

    def line_text(self, line: int) -> str:
        lines = self.raw.splitlines()
        return lines[line - 1].strip() if 0 < line <= len(lines) else ""


_KEYWORDS = {"if", "for", "while", "switch", "return", "sizeof", "else", "do", "case", "defined"}
_FUNC_HEAD = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*\(([^;{}()]*(?:\([^()]*\)[^;{}()]*)*)\)\s*(?:__attribute__\s*\(\(.*?\)\)\s*)?$", re.S)


def _find_functions(sf: SourceFile) -> list:
    text = sf.clean
    funcs = []
    depth = 0
    i, n = 0, len(text)
    seg_start = 0                     # start of the current top-level declaration text
    while i < n:
        c = text[i]
        if c == "{":
            if depth == 0:
                head = text[seg_start:i].rstrip()
                m = _FUNC_HEAD.search(head)
                # skip struct/enum/union/initialiser bodies
                is_aggregate = re.search(r"\b(struct|enum|union)\b[^;()]*$", head) or head.endswith("=")
                if m and m.group(1) not in _KEYWORDS and not is_aggregate:
                    # find matching close brace
                    d, j = 0, i
                    while j < n:
                        if text[j] == "{":
                            d += 1
                        elif text[j] == "}":
                            d -= 1
                            if d == 0:
                                break
                        j += 1
                    name = m.group(1)
                    name_off = seg_start + m.start(1)
                    funcs.append(Function(name=name, file=sf.rel, start_line=sf.line_of(name_off), end_line=sf.line_of(j),
                                          body_start=i, body_end=j, signature=" ".join(head[max(0, m.start(1) - 60):].split())))
                    i = j + 1
                    seg_start = i
                    continue
            depth += 1
        elif c == "}":
            depth = max(0, depth - 1)
            if depth == 0:
                seg_start = i + 1
        elif c == ";" and depth == 0:
            seg_start = i + 1
        elif c == "#" and depth == 0 and (i == 0 or text[i - 1] == "\n"):
            j = text.find("\n", i)
            while j > 0 and text[j - 1] == "\\":
                j = text.find("\n", j + 1)
            i = n if j < 0 else j
            seg_start = i
            continue
        i += 1
    return funcs


@lru_cache(maxsize=512)
def _load(path_str: str, rel: str, mtime: float) -> SourceFile:
    raw = Path(path_str).read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")
    sf = SourceFile(path=Path(path_str), rel=rel, raw=raw,
                    clean=strip_comments_and_strings(raw), clean_keep_str=strip_comments_and_strings(raw, keep_strings=True))
    starts = [0]
    for k, ch in enumerate(raw):
        if ch == "\n":
            starts.append(k + 1)
    sf._line_starts = starts
    sf.functions = _find_functions(sf)
    return sf


def load(path: Path, root: Path) -> SourceFile:
    path = Path(path)
    try:
        rel = str(path.resolve().relative_to(root.resolve()))
    except ValueError:
        rel = str(path)
    return _load(str(path), rel, path.stat().st_mtime)


def firmware_sources(cfg) -> list:
    """All AP .c/.h files plus configured extras, as SourceFile objects."""
    root = cfg.fw_root
    ap = root / cfg.raw["sources"]["ap_dir"]
    excl = set(cfg.raw["sources"].get("exclude", []))
    files = sorted(p for p in ap.iterdir() if p.suffix in (".c", ".h") and p.name not in excl)
    files += [root / x for x in cfg.raw["sources"].get("extra_files", []) if (root / x).exists()]
    return [load(p, root) for p in files]


def enum_members(text: str, enum_name: str) -> list:
    """Members of `typedef enum { ... } enum_name;` in order, with explicit values honoured."""
    clean = strip_comments_and_strings(text)
    m = re.search(r"typedef\s+enum\s*(?:[A-Za-z_]\w*)?\s*\{([^{}]*)\}\s*" + re.escape(enum_name) + r"\s*;", clean, re.S)
    if not m:
        return []
    members, val = [], -1
    for part in m.group(1).split(","):
        part = part.strip()
        if not part:
            continue
        if "=" in part:
            name, v = [x.strip() for x in part.split("=", 1)]
            try:
                val = int(v, 0)
            except ValueError:
                val += 1
        else:
            name, val = part, val + 1
        members.append((name, val))
    return members
