"""Project-wide source index for one build target (AP application or IAP bootloader)."""
from __future__ import annotations

import fnmatch
import re
import xml.etree.ElementTree as ET
from collections import Counter, defaultdict
from functools import cached_property
from pathlib import Path

from .clex import SourceFile, Function, Variable, calls_in, parse_enums, KEYWORDS
from .config import Config


def uvprojx_sources(cfg: Config, uvprojx: Path) -> list[Path]:
    """C sources the Keil project really builds (excluding groups/files marked 'not in build')."""
    out: list[Path] = []
    try:
        tree = ET.parse(uvprojx)
    except Exception:
        return out
    base = uvprojx.parent
    for tgt in tree.getroot().iter("Target"):
        for grp in tgt.iter("Group"):
            gcp = grp.find("GroupOption/CommonProperty/IncludeInBuild")
            if gcp is not None and gcp.text == "0":
                continue
            for f in grp.iter("File"):
                ft = f.findtext("FileType")
                fp = f.findtext("FilePath")
                inc = f.find("FileOption/CommonProperty/IncludeInBuild")
                if ft != "1" or not fp or (inc is not None and inc.text == "0"):
                    continue
                p = (base / fp.replace("\\", "/")).resolve()
                if p.exists():
                    out.append(p)
        break                                           # first target only
    return out


class SourceSet:
    def __init__(self, cfg: Config, name: str, sources: list[Path], headers: list[Path]) -> None:
        self.cfg = cfg
        self.name = name
        self.files: dict[str, SourceFile] = {}
        for p in sources + headers:
            rel = cfg.rel(p)
            if rel not in self.files:
                self.files[rel] = SourceFile(p, rel)
        self.source_rels = [cfg.rel(p) for p in sources]

    # -- construction -----------------------------------------------------------------------------
    @classmethod
    def for_target(cls, cfg: Config, target: dict) -> "SourceSet":
        root = cfg.root
        sources: list[Path] = []
        # The Keil project file is git-ignored in this repository, so a clean CI checkout has none. Whenever it is present the exact
        # build list is recorded in qa/sources.<target>.lock (commit that file); without the project the lock file is used instead.
        lock = cfg.qa_dir / f"sources.{target['name']}.lock"
        from_uv: list[Path] = []
        if target.get("uvprojx"):
            from_uv = uvprojx_sources(cfg, root / target["uvprojx"])
        if from_uv:
            sources += from_uv
            text = "".join(sorted(cfg.rel(p) + "\n" for p in from_uv))
            if not lock.exists() or lock.read_text(encoding="utf-8") != text:
                lock.write_text(text, encoding="utf-8", newline="\n")
        elif lock.exists():
            sources += [root / ln.strip() for ln in lock.read_text(encoding="utf-8").splitlines() if ln.strip() and (root / ln.strip()).exists()]
        for g in target.get("extra_sources", []):
            sources += [p for p in root.glob(g) if p.is_file()]
        if not from_uv and not (lock.exists() and sources):
            for g in target.get("source_globs", []):
                sources += [p for p in root.glob(g) if p.is_file()]
        excl = target.get("exclude", []) + cfg.get("analysis.exclude", [])
        keep: list[Path] = []
        seen = set()
        for p in sources:
            rel = cfg.rel(p)
            if p.suffix.lower() != ".c" or rel in seen:
                continue
            if any(fnmatch.fnmatch(rel, e) for e in excl):
                continue
            seen.add(rel)
            keep.append(p)
        headers: list[Path] = []
        for g in target.get("header_globs", []):
            headers += [p for p in root.glob(g) if p.is_file() and p.suffix.lower() == ".h"]
        return cls(cfg, target["name"], keep, headers)

    # -- views --------------------------------------------------------------------------------------
    @property
    def c_files(self) -> list[SourceFile]:
        return [self.files[r] for r in self.source_rels if r in self.files]

    @property
    def h_files(self) -> list[SourceFile]:
        return [f for r, f in self.files.items() if r.lower().endswith(".h")]

    @cached_property
    def functions(self) -> dict[str, list[Function]]:
        d: dict[str, list[Function]] = defaultdict(list)
        for f in self.c_files:
            for fn in f.functions:
                d[fn.name].append(fn)
        return d

    def fn_file(self, fn: Function) -> SourceFile:
        return self.files[fn.file]

    def all_functions(self) -> list[Function]:
        return [fn for f in self.c_files for fn in f.functions]

    @cached_property
    def variables(self) -> dict[str, list[Variable]]:
        d: dict[str, list[Variable]] = defaultdict(list)
        for f in self.files.values():
            for v in f.variables:
                d[v.name].append(v)
        return d

    def global_defs(self, name: str) -> list[Variable]:
        return self.variables.get(name, [])

    def is_volatile_global(self, name: str) -> bool:
        return any(v.is_volatile for v in self.variables.get(name, []))

    @cached_property
    def macros(self) -> dict[str, str]:
        d: dict[str, str] = {}
        for f in self.files.values():
            d.update(f.defines)
        for k, v in self.cfg.get("analysis.extra_defines", {}).items():
            d[k] = str(v)
        return d

    @cached_property
    def enums(self) -> dict[str, dict[str, int]]:
        d: dict[str, dict[str, int]] = {}
        for f in self.files.values():
            d.update(parse_enums(f.code))
        return d

    @cached_property
    def known_types(self) -> set[str]:
        """Project typedef names (used to recognise local declarations)."""
        t: set[str] = set(self.enums)
        for f in self.files.values():
            for seg, _ in f.declarations:
                s = seg.strip()
                if s.startswith("typedef"):
                    m = re.search(r"([A-Za-z_]\w*)\s*(?:\[[^\]]*\])?\s*$", s)
                    if m:
                        t.add(m.group(1))
        return t

    # -- call graph -----------------------------------------------------------------------------------
    @cached_property
    def callgraph(self) -> dict[str, set[str]]:
        known = set(self.functions)
        g: dict[str, set[str]] = defaultdict(set)
        for f in self.c_files:
            for fn in f.functions:
                body = f.body(fn)
                for callee, _ in calls_in(body):
                    if callee in known:
                        g[fn.name].add(callee)
                # function used as a value (callback registration) is an edge too
                for m in re.finditer(r"[=,(]\s*&?\s*([A-Za-z_]\w*)\s*[,);]", body):
                    if m.group(1) in known and m.group(1) != fn.name:
                        g[fn.name].add(m.group(1))
        return g

    @cached_property
    def isr_prune(self) -> set[tuple[str, str]]:
        """Call edges that are infeasible from interrupt context (argument/state dependent), from fwqa.toml."""
        out = set()
        for e in self.cfg.get("analysis.isr_prune_edges", []):
            a, _, b = e.partition("->")
            out.add((a.strip(), b.strip()))
        return out

    def reachable(self, roots: list[str], prune: set[tuple[str, str]] | None = None) -> dict[str, list[str]]:
        """Functions reachable from roots, each with one example path (root -> ... -> fn)."""
        prune = prune or set()
        paths: dict[str, list[str]] = {r: [r] for r in roots if r in self.functions}
        queue = list(paths)
        while queue:
            cur = queue.pop(0)
            for nxt in sorted(self.callgraph.get(cur, ())):
                if (cur, nxt) in prune:
                    continue
                if nxt not in paths:
                    paths[nxt] = paths[cur] + [nxt]
                    queue.append(nxt)
        return paths

    @cached_property
    def isr_roots(self) -> list[str]:
        roots = [fn.name for fn in self.all_functions() if fn.is_isr]
        return sorted(set(roots))

    @cached_property
    def isr_reach(self) -> dict[str, list[str]]:
        return self.reachable(self.isr_roots, self.isr_prune)

    @cached_property
    def live_functions(self) -> set[str]:
        """Functions reachable from main, interrupts, startup assembly or configured entry points."""
        roots = ["main", "fw_main"] + list(self.isr_roots) + list(self.cfg.get("analysis.entry_points", []))
        for p in list(self.cfg.root.glob("MDK_ARMv5*/*.s")) + list(self.cfg.root.glob("project/**/*.s")):
            roots += [w for w in set(re.findall(r"[A-Za-z_]\w*", p.read_text(errors="replace"))) if w in self.functions]
        return set(self.reachable(roots))

    def sccs(self) -> list[list[str]]:
        """Tarjan strongly connected components of size>1 (or self-loops): recursion."""
        g = self.callgraph
        index, low, on, stack, out = {}, {}, set(), [], []
        counter = [0]

        def strong(v: str) -> None:
            index[v] = low[v] = counter[0]
            counter[0] += 1
            stack.append(v)
            on.add(v)
            for w in g.get(v, ()):
                if w not in index:
                    strong(w)
                    low[v] = min(low[v], low[w])
                elif w in on:
                    low[v] = min(low[v], index[w])
            if low[v] == index[v]:
                comp = []
                while True:
                    w = stack.pop()
                    on.discard(w)
                    comp.append(w)
                    if w == v:
                        break
                if len(comp) > 1 or v in g.get(v, ()):
                    out.append(sorted(comp))

        import sys
        old = sys.getrecursionlimit()
        sys.setrecursionlimit(10000)
        try:
            for v in list(g):
                if v not in index:
                    strong(v)
        finally:
            sys.setrecursionlimit(old)
        return out

    # -- identifier usage -----------------------------------------------------------------------------
    @cached_property
    def ident_counts(self) -> Counter:
        c: Counter = Counter()
        for f in self.files.values():
            c.update(re.findall(r"[A-Za-z_]\w*", f.code))
        return c

    def references(self, name: str) -> int:
        return self.ident_counts.get(name, 0)

    # -- includes -------------------------------------------------------------------------------------
    @cached_property
    def include_graph(self) -> dict[str, set[str]]:
        by_base = {Path(r).name.lower(): r for r in self.files}
        g: dict[str, set[str]] = defaultdict(set)
        for rel, f in self.files.items():
            for inc in f.includes:
                tgt = by_base.get(Path(inc).name.lower())
                if tgt and tgt != rel:
                    g[rel].add(tgt)
        return g

    # -- lookup ---------------------------------------------------------------------------------------
    def find_function(self, name: str) -> Function | None:
        fl = self.functions.get(name)
        return fl[0] if fl else None

    def function_body(self, fn: Function) -> str:
        return self.files[fn.file].body(fn)

    def function_at(self, rel: str, line: int) -> str:
        f = self.files.get(rel)
        if not f:
            return ""
        for fn in f.functions:
            if fn.line <= line <= fn.end_line:
                return fn.name
        return ""
