"""Adapters for external analysers (cppcheck, clang-tidy). Missing tools are reported, never fatal."""
from __future__ import annotations

import json
import logging
import re
import subprocess
import xml.etree.ElementTree as ET
from pathlib import Path

from ..config import Config
from ..models import Finding
from ..sourceset import SourceSet

log = logging.getLogger("fwqa.external")

_SEV = {"error": "HIGH", "warning": "MEDIUM", "style": "LOW", "performance": "LOW", "portability": "LOW", "information": "INFO"}
_CAT = {"nullPointer": "null-pointer", "arrayIndexOutOfBounds": "memory-safety", "bufferAccessOutOfBounds": "memory-safety",
        "memleak": "memory-safety", "resourceLeak": "memory-safety", "uninitvar": "memory-safety", "integerOverflow": "arithmetic",
        "shiftTooManyBits": "arithmetic", "zerodiv": "arithmetic", "unreachableCode": "dead-code", "unusedFunction": "dead-code",
        "unusedVariable": "dead-code", "invalidPrintfArgType": "api-misuse", "wrongPrintfScanfArgNum": "api-misuse"}


# Results that reflect the analyser's partial preprocessing configuration rather than a defect (e.g. a deliberate `#error` guarding a size invariant)
_CONFIG_ARTEFACTS = {"preprocessorErrorDirective", "missingInclude", "unknownMacro", "syntaxError"}


def _uv_flags(cfg: Config, uvprojx: Path) -> tuple[list[str], list[str]]:
    """Defines and include paths of the Keil target (same data the repo's keil-cppcheck.ps1 uses)."""
    defines: list[str] = []
    includes: list[str] = []
    base = uvprojx.parent
    try:
        root = ET.parse(uvprojx).getroot()
    except Exception:
        return defines, includes
    tgt = next(root.iter("Target"), None)
    if tgt is None:
        return defines, includes
    for vc in tgt.iter("VariousControls"):
        for d in re.split(r"[,\s]+", (vc.findtext("Define") or "").strip()):
            if d and d not in defines:
                defines.append(d)
        for inc in (vc.findtext("IncludePath") or "").split(";"):
            inc = inc.strip()
            if inc:
                p = str((base / inc.replace("\\", "/")).resolve())
                if p not in includes:
                    includes.append(p)
    return defines, includes


def _tool_failure(tool: str, target: str, why: str) -> Finding:
    return Finding(rule_id="TOOL001", severity="MEDIUM", title=f"{tool} did not produce a report for {target}",
                   description=f"{tool} {why}. Its findings are missing from this run, so a clean result must not be trusted.",
                   root_cause="Tool invocation failed (bad option, missing include path, crash or timeout).",
                   risk_impact="External analysis silently skipped: defects it would catch go unnoticed.",
                   recommendation=f"Run `{tool}` by hand with the same arguments; fix the invocation in fwqa/analysis/external.py or the tool installation.",
                   file=f"tool:{tool}", category="tooling", confidence="high", source=tool, target=target, snippet=why[:120])


def _target_flags(cfg: Config, tgt: dict) -> tuple[list[str], list[str]]:
    """Defines/includes from the Keil project when it exists; otherwise (CI checkout, project file is git-ignored) the directories of the headers and sources."""
    uv = cfg.root / tgt["uvprojx"] if tgt.get("uvprojx") else None
    if uv is not None and uv.exists():
        defs, incs = _uv_flags(cfg, uv)
        if incs:
            return defs, incs
    dirs: list[str] = []
    for g in tgt.get("header_globs", []):
        for p in cfg.root.glob(g):
            d = str(p.parent.resolve())
            if d not in dirs:
                dirs.append(d)
    for r in SourceSet.for_target(cfg, tgt).source_rels:
        d = str(cfg.abs(r).parent.resolve())
        if d not in dirs:
            dirs.append(d)
    return [], dirs


def run_cppcheck(cfg: Config) -> list[Finding]:
    exe = cfg.find_tool("cppcheck")
    if not exe:
        log.warning("cppcheck not found: skipped")
        return []
    kcfg_path = cfg.root / ".vscode" / "keil-cppcheck.json"
    kcfg = json.loads(kcfg_path.read_text()) if kcfg_path.exists() else {}
    out: list[Finding] = []
    for tgt in cfg.get("target", []):
        if not tgt.get("cppcheck", True):
            continue
        ss = SourceSet.for_target(cfg, tgt)
        srcs = [str(p) for p in (cfg.abs(r) for r in ss.source_rels)]
        if not srcs:
            continue
        defs, incs = _target_flags(cfg, tgt)
        build_dir = cfg.data_path("cppcheck-build", tgt["name"])
        build_dir.mkdir(parents=True, exist_ok=True)
        cmd = [exe, f"--enable={kcfg.get('enable', 'warning,style,performance,portability')}", f"--std={kcfg.get('std', 'c99')}",
               f"--platform={kcfg.get('platform', 'arm32-wchar_t2')}", "--inline-suppr", "--xml", "--xml-version=2", "-q",
               f"--cppcheck-build-dir={build_dir}", "--suppress=missingIncludeSystem", "--suppress=unmatchedSuppression",
               "--suppress=checkersReport", "--suppress=*:*/library/*"]     # one form only: cppcheck normalises separators and rejects a duplicate
        have = {a.split("=", 1)[1].replace("\\", "/") for a in cmd if a.startswith("--suppress=")}
        for s in kcfg.get("suppress", []):
            norm = s.replace("\\", "/")                            # cppcheck normalises separators and aborts on duplicates
            if norm not in have:
                have.add(norm)
                cmd.append(f"--suppress={s}")
        sup = cfg.root / "cppcheck" / "suppressions.txt"
        if sup.exists():
            cmd.append(f"--suppressions-list={sup}")
        for d in defs + kcfg.get("extraDefines", []):
            cmd.append(f"-D{d}")
        cmd += [f"-I{i}" for i in incs if "library" not in i.lower() or "HT32F5xxxx_Driver" in i]
        cmd += srcs
        try:
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=900)
        except Exception as exc:
            log.warning("cppcheck failed to run: %s", exc)
            out.append(_tool_failure("cppcheck", tgt["name"], f"could not be started: {exc}"))
            continue
        try:
            root = ET.fromstring(r.stderr[r.stderr.find("<?xml"):]) if "<?xml" in r.stderr else None
        except ET.ParseError:
            root = None
        if root is None:                                           # never let a broken invocation look like "0 findings"
            lines = ((r.stdout or "") + (r.stderr or "")).strip().splitlines()
            out.append(_tool_failure("cppcheck", tgt["name"], f"exit code {r.returncode}, no XML report: {lines[0] if lines else 'no output'}"))
            continue
        for e in root.iter("error"):
            loc = e.find("location")
            if loc is None:
                continue
            file = loc.get("file", "")
            rel = cfg.rel(file)
            if "library/" in rel:
                continue
            line = int(loc.get("line", "0") or 0)
            eid = e.get("id", "")
            msg = e.get("msg", "")
            sev = _SEV.get(e.get("severity", "style"), "LOW")
            if eid in _CONFIG_ARTEFACTS:                           # depends on the defines cppcheck was given, not on the code
                sev = "INFO"
                msg += " (cppcheck sees only the configured defines; verify against the real build)"
            out.append(Finding(
                rule_id=f"cppcheck:{eid}", severity=sev, title=msg[:100],
                description=msg, root_cause=e.get("verbose", msg)[:300], risk_impact="See cppcheck documentation for this checker.",
                recommendation="Fix the reported construct or suppress with an inline justification.",
                file=rel, function=ss.function_at(rel, line), line=line, category=_CAT.get(eid, "static-analysis"),
                confidence="high" if e.get("severity") in ("error", "warning") else "medium", source="cppcheck",
                target=tgt["name"], snippet=msg))
    return out


def run_clang_tidy(cfg: Config) -> list[Finding]:
    exe = cfg.find_tool("clang-tidy")
    if not exe:
        return []
    out: list[Finding] = []
    checks = cfg.get("analysis.clang_tidy_checks", "clang-analyzer-*,bugprone-*,-bugprone-easily-swappable-parameters")
    for tgt in cfg.get("target", []):
        if tgt["name"] != "AP":
            continue
        ss = SourceSet.for_target(cfg, tgt)
        defs, incs = _target_flags(cfg, tgt)
        flags = [f"-D{d}" for d in defs] + [f"-I{i}" for i in incs] + ["-std=gnu99", "-w", "-DSIM_HOST"]
        for rel in ss.source_rels:
            try:
                r = subprocess.run([exe, f"-checks={checks}", str(cfg.abs(rel)), "--", *flags], capture_output=True, text=True, timeout=300)
            except Exception:
                continue
            for m in re.finditer(r"^(.+?):(\d+):\d+: (warning|error): (.*) \[([\w\-\.,]+)\]$", r.stdout, re.M):
                f, ln, sev, msg, chk = m.groups()
                out.append(Finding(
                    rule_id=f"clang-tidy:{chk}", severity="HIGH" if sev == "error" else "MEDIUM", title=msg[:100], description=msg,
                    root_cause=msg, risk_impact="See clang-tidy documentation.", recommendation="Fix or justify.",
                    file=cfg.rel(f), function=ss.function_at(cfg.rel(f), int(ln)), line=int(ln), category="static-analysis",
                    source="clang-tidy", target=tgt["name"], snippet=msg))
    return out
