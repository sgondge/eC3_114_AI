"""Static analysis engine: cppcheck, gcc warnings, clang-tidy and the eCook3 firmware rules, as one finding list."""
from __future__ import annotations

import hashlib
import re
import shutil
import subprocess
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path

from . import csrc

SEVERITIES = ["critical", "high", "medium", "low", "info"]


@dataclass
class Finding:
    rule: str
    tool: str
    severity: str
    file: str
    line: int
    message: str
    function: str = ""
    category: str = ""
    root_cause: str = ""
    risk: str = ""
    fix: str = ""
    snippet: str = ""
    fingerprint: str = ""
    state: str = ""          # new | existing (filled when recorded)

    def finish(self):
        if not self.fingerprint:
            norm = re.sub(r"\s+", " ", re.sub(r"\d+", "#", self.snippet or self.message))
            self.fingerprint = hashlib.sha1(f"{self.rule}|{self.file}|{self.function}|{norm}".encode()).hexdigest()[:16]
        return self


def _rel(cfg, path: str) -> str:
    p = Path(path)
    if not p.is_absolute():
        p = cfg.fw_root / p
    try:
        return str(p.resolve().relative_to(cfg.fw_root.resolve()))
    except ValueError:
        return str(path)


def _func_at(cfg, rel: str, line: int) -> str:
    p = cfg.fw_root / rel
    if not p.exists():
        return ""
    return csrc.load(p, cfg.fw_root).function_at(line)


def _flags(cfg):
    st = cfg.raw["static"]
    return ([f"-D{d}" for d in st["defines"]], [f"-I{cfg.fw_root / i}" for i in st["include_dirs"]])


def _c_files(cfg):
    return [sf for sf in csrc.firmware_sources(cfg) if sf.rel.endswith(".c")]


# ---------------------------------------------------------------- cppcheck
_CPPCHECK_SEV = {"error": "high", "warning": "medium", "style": "low", "performance": "low", "portability": "low"}
_CPPCHECK_INFO = {"preprocessorErrorDirective"}   # depends on vendor macros cppcheck is not given; gcc builds the file
_CPPCHECK_SKIP = {"missingInclude", "missingIncludeSystem", "unmatchedSuppression", "checkersReport", "toomanyconfigs",
                  "normalCheckLevelMaxBranches", "unusedFunction", "noValidConfiguration"}


def run_cppcheck(cfg) -> list:
    if not shutil.which("cppcheck"):
        return []
    defs, incs = _flags(cfg)
    files = [str(sf.path) for sf in _c_files(cfg)]
    cmd = ["cppcheck", "--xml", "--xml-version=2", "--enable=warning,style,performance,portability", "--inline-suppr", "-q",
           "--std=c99", "--platform=unix32", "--suppress=missingIncludeSystem"] + defs + [i for i in incs if "library" not in i] + files
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=1800)
    out = []
    try:
        root = ET.fromstring(p.stderr or "<results/>")
    except ET.ParseError:
        return out
    for e in root.iter("error"):
        eid, sev = e.get("id", ""), e.get("severity", "")
        if eid in _CPPCHECK_SKIP or sev not in _CPPCHECK_SEV:
            continue
        loc = e.find("location")
        if loc is None:
            continue
        rel = _rel(cfg, loc.get("file", ""))
        if not rel.startswith(("project/", "utilities/")):
            continue
        line = int(loc.get("line", "0") or 0)
        sev2 = "info" if eid in _CPPCHECK_INFO else "high" if eid in ("arrayIndexOutOfBounds", "bufferAccessOutOfBounds", "nullPointer", "uninitvar", "memleak",
                                 "negativeIndex", "outOfBounds", "doubleFree", "useAfterFree") else _CPPCHECK_SEV[sev]
        out.append(Finding(rule=f"cppcheck:{eid}", tool="cppcheck", severity=sev2, file=rel, line=line,
                           function=_func_at(cfg, rel, line), category="static", message=e.get("msg", ""),
                           root_cause=e.get("verbose", ""), snippet=eid + e.get("msg", "")).finish())
    return out


# ---------------------------------------------------------------- gcc warnings
_GCC_RE = re.compile(r"^(.*?):(\d+):\d+: warning: (.*?) \[(-W[^\]]+)\]$")
_GCC_SEV = {"-Warray-bounds": "high", "-Wstringop-overflow=": "high", "-Wstringop-overflow": "high", "-Wformat-overflow=": "high",
            "-Wformat-truncation=": "medium", "-Wmaybe-uninitialized": "medium", "-Wuninitialized": "high", "-Wformat=": "medium",
            "-Wreturn-type": "high", "-Wimplicit-fallthrough=": "low", "-Wswitch": "low", "-Wmisleading-indentation": "low",
            "-Wsequence-point": "high", "-Wshift-count-overflow": "high", "-Woverflow": "medium", "-Wint-conversion": "high",
            "-Wincompatible-pointer-types": "medium", "-Wparentheses": "low", "-Wtype-limits": "medium"}
_GCC_IGNORE = {"-Wunused-variable", "-Wunused-but-set-variable", "-Wunused-function", "-Wunused-parameter", "-Wsign-compare",
               "-Wmissing-field-initializers", "-Wunused-value", "-Wpointer-sign", "-Wunused-label", "-Wunused-const-variable="}


def run_gcc(cfg) -> list:
    defs, incs = _flags(cfg)
    flags = ["-m32", "-std=gnu99", "-O2", "-fsyntax-only", "-Wall", "-Wextra", "-Wformat=2", "-Wformat-overflow=2",
             "-Wformat-truncation=2", "-Warray-bounds=2", "-Wshift-overflow=2", "-Wtype-limits", "-Wimplicit-fallthrough"]

    def one(sf):
        p = subprocess.run(["gcc"] + flags + defs + incs + [str(sf.path)], capture_output=True, text=True, timeout=300)
        res = []
        for line in p.stderr.splitlines():
            m = _GCC_RE.match(line)
            if not m or m.group(4) in _GCC_IGNORE:
                continue
            rel = _rel(cfg, m.group(1))
            if not rel.startswith(("project/", "utilities/")):
                continue
            ln = int(m.group(2))
            res.append(Finding(rule=f"gcc:{m.group(4)}", tool="gcc", severity=_GCC_SEV.get(m.group(4), "low"), file=rel, line=ln,
                               function=_func_at(cfg, rel, ln), category="static", message=m.group(3),
                               snippet=m.group(4) + m.group(3)).finish())
        return res
    out = []
    with ThreadPoolExecutor(max_workers=4) as ex:
        for r in ex.map(one, _c_files(cfg)):
            out += r
    return out


# ---------------------------------------------------------------- clang-tidy
_TIDY_RE = re.compile(r"^(.*?):(\d+):\d+: (warning|error): (.*?) \[([^\]]+)\]$")


def run_clang_tidy(cfg) -> list:
    if not shutil.which("clang-tidy"):
        return []
    defs, incs = _flags(cfg)
    checks = cfg.raw["static"].get("clang_tidy_checks", "-*,clang-analyzer-core.*")

    def one(sf):
        try:
            p = subprocess.run(["clang-tidy", "--quiet", f"-checks={checks}", str(sf.path), "--", "-m32", "-std=gnu99"] + defs + incs,
                               capture_output=True, text=True, timeout=600)
        except subprocess.TimeoutExpired:
            return []
        res = []
        for line in p.stdout.splitlines():
            m = _TIDY_RE.match(line)
            if not m or m.group(3) == "error" and "clang-diagnostic" in m.group(5):
                continue
            rel = _rel(cfg, m.group(1))
            if not rel.startswith(("project/", "utilities/")):
                continue
            ln = int(m.group(2))
            chk = m.group(5)
            sev = "high" if chk in ("clang-analyzer-core.NullDereference", "clang-analyzer-core.CallAndMessage") or "Malloc" in chk else "medium"
            res.append(Finding(rule=f"clang-tidy:{m.group(5)}", tool="clang-tidy", severity=sev, file=rel, line=ln,
                               function=_func_at(cfg, rel, ln), category="static", message=m.group(4),
                               snippet=m.group(5) + m.group(4)).finish())
        return res
    out = []
    with ThreadPoolExecutor(max_workers=4) as ex:
        for r in ex.map(one, _c_files(cfg)):
            out += r
    return out


# ---------------------------------------------------------------- orchestration
def run_static(cfg, tools=("cppcheck", "gcc", "clang-tidy", "rules"), log=print) -> list:
    from . import rules
    st = cfg.raw["static"]
    findings = []
    if "rules" in tools:
        findings += rules.run_all(cfg)
        log(f"  firmware rules: {len(findings)} findings")
    if "gcc" in tools and st.get("gcc_warnings", True):
        f = run_gcc(cfg); findings += f; log(f"  gcc warnings: {len(f)}")
    if "cppcheck" in tools and st.get("cppcheck", True):
        f = run_cppcheck(cfg); findings += f; log(f"  cppcheck: {len(f)}")
    if "clang-tidy" in tools and st.get("clang_tidy", True):
        f = run_clang_tidy(cfg); findings += f; log(f"  clang-tidy: {len(f)}")
    # de-duplicate identical fingerprints (same rule hit on the same text twice)
    seen, out = set(), []
    for f in findings:
        if f.fingerprint in seen:
            continue
        seen.add(f.fingerprint)
        out.append(f)
    return sorted(out, key=lambda f: (SEVERITIES.index(f.severity), f.file, f.line))
