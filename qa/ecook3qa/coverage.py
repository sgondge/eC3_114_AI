"""Per-scenario coverage from gcov JSON: function -> tests map, and per-file line/function coverage."""
from __future__ import annotations

import json
import shutil
import subprocess
from collections import defaultdict
from pathlib import Path


def _rel(path: str, tree: Path, root: Path) -> str:
    p = Path(path)
    for base in (tree, root):
        try:
            return str(p.resolve().relative_to(base.resolve()))
        except ValueError:
            continue
    return str(p)


def gcov_json(dirpath: Path, objdir: Path) -> list:
    """Run gcov on every .gcda in dirpath (after copying the matching .gcno files in) and return the JSON docs."""
    gcdas = sorted(dirpath.glob("*.gcda"))
    if not gcdas:
        return []
    for g in gcdas:
        gcno = objdir / (g.stem + ".gcno")
        if gcno.exists() and not (dirpath / gcno.name).exists():
            shutil.copy2(gcno, dirpath / gcno.name)
    p = subprocess.run(["gcov", "--json-format", "--stdout", "-o", str(dirpath)] + [str(g) for g in gcdas],
                       capture_output=True, text=True, cwd=str(dirpath))
    docs = []
    for line in p.stdout.splitlines():
        line = line.strip()
        if line.startswith("{"):
            try:
                docs.append(json.loads(line))
            except json.JSONDecodeError:
                pass
    return docs


FIRMWARE_PREFIXES = ("project/AP/", "utilities/")


def collect(cfg, sim, run_dir: Path, run_id: int, db, ran=(), full=True) -> dict:
    """Refresh function_coverage for the tests that ran (merge), and on full runs record coverage_history."""
    tree = getattr(sim, "source_tree", cfg.fw_root)
    func_tests = defaultdict(set)                     # (file, function) -> tests
    lines_hit = defaultdict(set)                      # file -> hit lines (union)
    lines_all = defaultdict(set)
    funcs_all = defaultdict(set)
    gdir = run_dir / "gcov"
    if not gdir.exists():
        return {}
    for tdir in sorted(p for p in gdir.iterdir() if p.is_dir()):
        test_id = _test_id_from_dir(run_dir, tdir.name)
        for doc in gcov_json(tdir, sim.objdir):
            for f in doc.get("files", []):
                rel = _rel(f["file"], tree, cfg.fw_root)
                if not rel.startswith(FIRMWARE_PREFIXES):
                    continue
                for fn in f.get("functions", []):
                    funcs_all[rel].add(fn["name"])
                    if fn.get("execution_count", 0) > 0:
                        func_tests[(rel, fn["name"])].add(test_id)
                for ln in f.get("lines", []):
                    lines_all[rel].add(ln["line_number"])
                    if ln.get("count", 0) > 0:
                        lines_hit[rel].add(ln["line_number"])
    if not funcs_all:
        return {}
    db.con.executemany("DELETE FROM function_coverage WHERE test_id=?", [(t,) for t in ran])
    db.con.executemany("INSERT OR IGNORE INTO function_coverage VALUES (?,?,?,?)",
                       [(f, fn, t, run_id) for (f, fn), ts in func_tests.items() for t in ts])
    db.con.commit()
    rows = []
    for f in sorted(funcs_all):
        fh = sum(1 for fn in funcs_all[f] if (f, fn) in func_tests)
        rows.append((run_id, f, len(lines_all[f]), len(lines_hit[f]), len(funcs_all[f]), fh))
    if full:
        db.con.executemany("INSERT OR REPLACE INTO coverage_history VALUES (?,?,?,?,?,?)", rows)
        db.con.commit()
    lt, lh = sum(r[2] for r in rows), sum(r[3] for r in rows)
    ft, fh = sum(r[4] for r in rows), sum(r[5] for r in rows)
    if not full:
        return {"partial": True, "files": len(rows), "uncovered_functions": []}
    return {"line_cov": round(100.0 * lh / lt, 1) if lt else 0.0, "func_cov": round(100.0 * fh / ft, 1) if ft else 0.0,
            "files": len(rows), "lines": lt, "functions": ft,
            "uncovered_functions": sorted(f"{f}:{fn}" for f in funcs_all for fn in funcs_all[f] if (f, fn) not in func_tests)}


def _test_id_from_dir(run_dir: Path, dirname: str) -> str:
    """The runner names gcov dirs after the sanitised test id; the output file keeps the same name."""
    idx = run_dir / "test_ids.json"
    if idx.exists():
        m = json.loads(idx.read_text())
        return m.get(dirname, dirname)
    return dirname
