"""Change impact: git changes -> changed functions -> impacted tests; untested changes; fix commits without tests."""
from __future__ import annotations

import hashlib
import re
import subprocess
from collections import defaultdict
from pathlib import Path

from . import csrc

FW_PATHS = ("project/AP/", "utilities/")


def git(cfg, *args, check=False) -> str:
    p = subprocess.run(["git", "-C", str(cfg.fw_root)] + list(args), capture_output=True, text=True, errors="replace")
    if check and p.returncode != 0:
        raise RuntimeError(p.stderr)
    return p.stdout if p.returncode == 0 else ""


def git_info(cfg) -> dict:
    commit = git(cfg, "rev-parse", "HEAD").strip()
    branch = git(cfg, "rev-parse", "--abbrev-ref", "HEAD").strip()
    sim_dir = cfg.sim("dir", "qa/sim")
    status = git(cfg, "status", "--porcelain", "--", *FW_PATHS, sim_dir)
    diff = git(cfg, "diff", "HEAD", "--", *FW_PATHS, sim_dir)
    untracked = [l[3:] for l in status.splitlines() if l.startswith("??")]
    h = hashlib.sha1((commit + diff).encode())
    for u in untracked:
        p = cfg.fw_root / u
        if p.is_file():
            h.update(p.read_bytes())
    return {"commit": commit or None, "branch": branch or None, "dirty": bool(status.strip()), "tree_hash": h.hexdigest()[:16]}


def _hunks(cfg, base: str, path: str) -> list:
    """New-side line ranges changed in path between base and the working tree."""
    out = git(cfg, "diff", "-U0", base, "--", path) if base else ""
    ranges = []
    for m in re.finditer(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@", out, re.M):
        start, n = int(m.group(1)), int(m.group(2) or "1")
        ranges.append((start, start + max(n, 1) - 1))
    return ranges


def changed_files(cfg, base: str | None) -> list:
    files = set()
    if base:
        files |= set(git(cfg, "diff", "--name-only", base, "--", *FW_PATHS).split())
    else:
        files |= set(git(cfg, "diff", "--name-only", "HEAD", "--", *FW_PATHS).split())
    for l in git(cfg, "status", "--porcelain", "--", *FW_PATHS).splitlines():
        if l.startswith("??"):
            files.add(l[3:].strip())
    return sorted(f for f in files if f.endswith((".c", ".h")))


def _fw_files(root: Path) -> set:
    out = set()
    for d in FW_PATHS:
        base = root / d
        if base.is_dir():
            out |= {str(p.relative_to(root)).replace("\\", "/") for p in base.rglob("*") if p.suffix in (".c", ".h")}
    return out


def snapshot(cfg, dest: Path) -> None:
    """Copy the firmware sources as they were tested; the next run diffs against this, not against a commit,
    so uncommitted work that was already tested does not count as changed again."""
    import shutil
    tmp = dest.with_name(dest.name + ".tmp")
    shutil.rmtree(tmp, ignore_errors=True)
    for rel in _fw_files(cfg.fw_root):
        t = tmp / rel
        t.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(cfg.fw_root / rel, t)
    shutil.rmtree(dest, ignore_errors=True)
    tmp.rename(dest)


def _hunks_files(a: Path, b: Path) -> list:
    p = subprocess.run(["git", "diff", "--no-index", "-U0", "--", str(a), str(b)], capture_output=True, text=True, errors="replace")
    ranges = []
    for m in re.finditer(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@", p.stdout, re.M):
        start, n = int(m.group(1)), int(m.group(2) or "1")
        ranges.append((start, start + max(n, 1) - 1))
    return ranges


def changed_vs_snapshot(cfg, snap: Path) -> dict:
    res = {}
    old, new = _fw_files(snap), _fw_files(cfg.fw_root)
    for rel in sorted(old - new):
        res[rel] = {"functions": [], "status": "deleted", "whole_file": True}
    for rel in sorted(new - old):
        sf = csrc.load(cfg.fw_root / rel, cfg.fw_root)
        res[rel] = {"functions": [f.name for f in sf.functions], "status": "added", "whole_file": True}
    for rel in sorted(old & new):
        a, b = snap / rel, cfg.fw_root / rel
        if a.read_bytes() == b.read_bytes():
            continue
        sf = csrc.load(b, cfg.fw_root)
        fns, header_change = set(), False
        for lo, hi in _hunks_files(a, b):
            hit = [f.name for f in sf.functions if not (f.end_line < lo or f.start_line > hi)]
            fns.update(hit)
            header_change |= not hit
        res[rel] = {"functions": sorted(fns), "status": "modified", "whole_file": header_change or rel.endswith(".h")}
    return res


def changed_functions(cfg, base: str | None, snap: Path | None = None) -> dict:
    """{file: {"functions": [...], "status": modified|added|deleted, "whole_file": bool}}
    Against the snapshot of the last tested tree when there is one, else against the git commit."""
    if snap is not None and snap.is_dir():
        return changed_vs_snapshot(cfg, snap)
    res = {}
    ref = base or "HEAD"
    for rel in changed_files(cfg, base):
        p = cfg.fw_root / rel
        if not p.exists():
            res[rel] = {"functions": [], "status": "deleted", "whole_file": True}
            continue
        sf = csrc.load(p, cfg.fw_root)
        tracked = subprocess.run(["git", "-C", str(cfg.fw_root), "cat-file", "-e", f"{ref}:{rel}"],
                                 capture_output=True).returncode == 0
        if not tracked:
            res[rel] = {"functions": [f.name for f in sf.functions], "status": "added", "whole_file": True}
            continue
        fns, header_change = set(), False
        for a, b in _hunks(cfg, ref, rel):
            hit = [f.name for f in sf.functions if not (f.end_line < a or f.start_line > b)]
            fns.update(hit)
            if not hit:
                header_change = True        # declarations, macros, globals: may affect any user of the file
        res[rel] = {"functions": sorted(fns), "status": "modified", "whole_file": header_change or rel.endswith(".h")}
    return res


def impacted_tests(db, changes: dict):
    """Tests that execute a changed function. None = cannot tell (no coverage map or a header/global changed)."""
    if not db.one("SELECT 1 FROM function_coverage LIMIT 1"):
        return None, []
    tests, untested = set(), []
    for rel, info in changes.items():
        if info["whole_file"] and rel.endswith(".h"):
            return None, untested           # header change: run everything
        if info["status"] == "deleted":
            continue
        if info["whole_file"] and not info["functions"]:
            rows = db.q("SELECT DISTINCT test_id FROM function_coverage WHERE file=?", (rel,))
            tests |= {r["test_id"] for r in rows}
            continue
        for fn in info["functions"]:
            rows = db.q("SELECT test_id FROM function_coverage WHERE file=? AND function=?", (rel, fn))
            if rows:
                tests |= {r["test_id"] for r in rows}
            else:
                untested.append(f"{rel}:{fn}")
        if info["whole_file"]:
            tests |= {r["test_id"] for r in db.q("SELECT DISTINCT test_id FROM function_coverage WHERE file=?", (rel,))}
    return sorted(tests), sorted(set(untested))


def fix_commits_without_tests(cfg, db, limit=200) -> list:
    """Commits whose subject says fix(...)/fix: whose changed functions no test executes."""
    if not db.one("SELECT 1 FROM function_coverage LIMIT 1"):
        return []
    out = []
    log = git(cfg, "log", f"-{limit}", "--format=%H%x09%s")
    for line in log.splitlines():
        sha, _, subj = line.partition("\t")
        if not re.match(r"^(fix|bugfix|hotfix)(\(|:|!)", subj, re.I):
            continue
        show = git(cfg, "show", "-U0", "--format=", sha, "--", *FW_PATHS)
        missing, cur = [], None
        for l in show.splitlines():
            if l.startswith("+++ b/"):
                cur = l[6:]
            m = re.match(r"^@@ .*? \+(\d+)(?:,(\d+))? @@\s*(?:.*?\b([A-Za-z_]\w*)\s*\()?", l)
            if m and cur and cur.endswith(".c") and (cfg.fw_root / cur).exists():
                start, n = int(m.group(1)), int(m.group(2) or "1")
                sf = csrc.load(cfg.fw_root / cur, cfg.fw_root)
                names = {f.name for f in sf.functions if not (f.end_line < start or f.start_line > start + max(n, 1) - 1)}
                if m.group(3) and any(f.name == m.group(3) for f in sf.functions):
                    names.add(m.group(3))         # git's hunk context names the enclosing function at commit time
                for name in names:
                    if not db.one("SELECT 1 FROM function_coverage WHERE file=? AND function=?", (cur, name)):
                        missing.append(f"{cur}:{name}")
        if missing:
            out.append({"commit": sha[:8], "subject": subj, "untested": sorted(set(missing))})
    return out
