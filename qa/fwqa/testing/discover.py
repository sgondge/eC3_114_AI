"""Test discovery across every backend. Discovery is static (AST / regex) so it is fast and works without running anything."""
from __future__ import annotations

import ast
import re
from pathlib import Path

from ..config import Config
from ..models import TestSpec

_KINDS = {"functional", "negative", "stress", "regression", "fault", "model", "static", "unit"}


def _const_args(call: ast.Call) -> list[str]:
    return [a.value for a in call.args if isinstance(a, ast.Constant) and isinstance(a.value, str)]


def _marks(decorators: list[ast.expr]) -> dict[str, list[str]]:
    out: dict[str, list[str]] = {}
    for d in decorators:
        call = d if isinstance(d, ast.Call) else None
        node = call.func if call else d
        if isinstance(node, ast.Attribute):
            name = node.attr
            base = node.value
            is_mark = (isinstance(base, ast.Attribute) and base.attr == "mark") or (isinstance(base, ast.Name) and base.id in ("mark", "pytest"))
            if is_mark or name in ("covers", "kind"):
                out.setdefault(name, []).extend(_const_args(call) if call else [])
    return out


def _module_marks(tree: ast.Module) -> dict[str, list[str]]:
    for n in tree.body:
        if isinstance(n, ast.Assign) and any(isinstance(t, ast.Name) and t.id == "pytestmark" for t in n.targets):
            v = n.value
            items = v.elts if isinstance(v, (ast.List, ast.Tuple)) else [v]
            return _marks(list(items))
    return {}


def discover_pytest(cfg: Config) -> list[TestSpec]:
    specs: list[TestSpec] = []
    root = cfg.qa_root
    for suite in cfg.get("testing.suites", ["testsuites", "generated", "tests"]):
        d = root / suite
        if not d.is_dir():
            continue
        for path in sorted(d.rglob("test_*.py")):
            rel = path.relative_to(root).as_posix()
            try:
                tree = ast.parse(path.read_text(encoding="utf-8"))
            except SyntaxError as e:
                specs.append(TestSpec(f"pytest::{rel}::<syntax-error>", suite, "<syntax-error>", "functional", "pytest", rel, [], False, str(e)))
                continue
            mmarks = _module_marks(tree)
            generated = suite == "generated"

            def add(fn: ast.FunctionDef | ast.AsyncFunctionDef, cls: str | None, cmarks: dict[str, list[str]]) -> None:
                marks = _marks(fn.decorator_list)
                covers = mmarks.get("covers", []) + cmarks.get("covers", []) + marks.get("covers", [])
                kinds = [k for k in (marks.get("kind", []) + cmarks.get("kind", []) + mmarks.get("kind", [])) if k in _KINDS]
                kind = kinds[0] if kinds else next((k for k in _KINDS if k in marks or k in cmarks or k in mmarks), "functional")
                name = f"{cls}::{fn.name}" if cls else fn.name
                doc = (ast.get_docstring(fn) or "").strip().splitlines()
                specs.append(TestSpec(f"pytest::{rel}::{name}", suite, fn.name, kind, "pytest", rel, sorted(set(covers)), generated,
                                      doc[0] if doc else fn.name.replace("_", " ")))

            for n in tree.body:
                if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef)) and n.name.startswith("test"):
                    add(n, None, {})
                elif isinstance(n, ast.ClassDef) and n.name.startswith("Test"):
                    cm = _marks(n.decorator_list)
                    for m in n.body:
                        if isinstance(m, (ast.FunctionDef, ast.AsyncFunctionDef)) and m.name.startswith("test"):
                            add(m, n.name, cm)
    return specs


# ---- sim ------------------------------------------------------------------------------------------------------------------
_BEGIN = re.compile(r'\bbegin\(\s*"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"')


def classify_sim(tid: str, title: str) -> str:
    t = f"{tid} {title}".lower()
    if re.search(r"soak|\b\d[\d,]{3,}\b|100 reboots|reboots|storm|bench records|20,000|5,000|times in a row|five updates", t):
        return "stress"
    if re.search(r"power cut|brownout|mains (?:removed|lost|off|cut)|never|lost|refus|stall|fail|corrupt|cannot|stops answering|drop|invalid|rejected|ignored|dead", t):
        return "fault" if re.search(r"modem|network|broker|puback|flash|power|mains|drops?|stall|link", t) else "negative"
    if tid.startswith(("R-", "KI-", "ISS")):
        return "regression"
    return "functional"


def discover_sim(cfg: Config) -> list[TestSpec]:
    sim_dir = cfg.root / cfg.get("testing.sim.dir", "sim")
    specs: dict[str, TestSpec] = {}
    if not sim_dir.is_dir():
        return []
    for p in sorted(list(sim_dir.glob("*.c")) + list(sim_dir.glob("*.inc"))):
        if p.name.startswith(("sim_",)):
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        for m in _BEGIN.finditer(text):
            tid, title = m.group(1), m.group(2).replace('\\"', '"')
            key = f"sim::{tid}"
            if key not in specs:
                specs[key] = TestSpec(key, "sim", tid, classify_sim(tid, title), "sim", p.relative_to(cfg.root).as_posix(), [], False, title)
    return list(specs.values())


# ---- host C unit tests ---------------------------------------------------------------------------------------------------
_RUN_TEST = re.compile(r"\bRUN_TEST\(\s*(\w+)\s*\)")


def discover_hostc(cfg: Config) -> list[TestSpec]:
    d = cfg.qa_root / cfg.get("testing.hostc.dir", "c_unit")
    out: list[TestSpec] = []
    if not d.is_dir():
        return out
    for p in sorted(d.glob("test_*.c")):
        text = p.read_text(encoding="utf-8", errors="replace")
        cov = re.search(r"//\s*covers:\s*(.+)", text)
        kind = re.search(r"//\s*kind:\s*(\w+)", text)
        covers = [c.strip() for c in cov.group(1).split(",")] if cov else []
        for m in _RUN_TEST.finditer(text):
            name = m.group(1)
            out.append(TestSpec(f"hostc::{p.stem}::{name}", "c_unit", name, (kind.group(1) if kind else "unit"), "hostc",
                                p.relative_to(cfg.qa_root).as_posix(), covers, False, name.replace("test_", "").replace("_", " ")))
    return out


def discover_ctest(cfg: Config) -> list[TestSpec]:
    return []   # filled by the ctest backend when a configured build directory exists (needs the `ctest` tool)


def discover_all(cfg: Config) -> list[TestSpec]:
    specs = discover_pytest(cfg) + discover_hostc(cfg) + discover_sim(cfg)
    seen: set[str] = set()
    out = []
    for s in specs:
        if s.test_id not in seen:
            seen.add(s.test_id)
            out.append(s)
    return out
