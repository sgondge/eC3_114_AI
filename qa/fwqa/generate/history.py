"""Git-history regression tripwires.

Every commit whose message looks like a bug fix (fix/bug/regress/overflow/...) and that touches firmware C code becomes a test: the
significant lines that commit *added* must still be present in the current file. If a later change silently removes the fix (bad
merge, revert, refactor), the tripwire fails and a human decides: restore the fix, or accept the refactor
(`python -m fwqa triage --accept-tripwire <sha>`).
"""
from __future__ import annotations

import json
import re
import subprocess
import shutil
from pathlib import Path

from ..config import Config
from ..vcs import FixCommit, _git, fix_commits, is_repo
from .common import HEADER, pyrepr, write_if_changed

_SIGNIF = re.compile(r"[A-Za-z_]\w*.*[;{}()]|^#\s*define\s+\w+\s+\S+")


def _added_lines(root: Path, sha: str, files: list[str]) -> dict[str, list[str]]:
    rc, out = _git(root, "show", "--unified=0", "--no-color", "--pretty=format:", sha, "--", *files, timeout=60)
    if rc != 0:
        return {}
    res: dict[str, list[str]] = {}
    cur = None
    for ln in out.splitlines():
        if ln.startswith("+++ b/"):
            cur = ln[6:]
            res.setdefault(cur, [])
        elif ln.startswith("+") and not ln.startswith("+++") and cur:
            s = ln[1:].strip()
            if len(s) >= 14 and not s.startswith(("//", "/*", "*")) and _SIGNIF.search(s):
                res[cur].append(re.sub(r"\s+", " ", s))
    return {k: v for k, v in res.items() if v}


def present_ratio(root: Path, files: dict[str, list[str]]) -> float:
    have = tot = 0
    for rel, lines in files.items():
        p = root / rel
        text = re.sub(r"\s+", " ", p.read_text(encoding="utf-8", errors="replace")) if p.exists() else ""
        for ln in lines:
            tot += 1
            have += ln in text
    return have / tot if tot else 1.0


def collect(cfg: Config, limit: int = 40, *, stats: dict | None = None) -> list[dict]:
    """Fix commits whose added lines are still (>=60%) in the tree. Commits already superseded by a later refactor are not tripwires:
    they would fail on day one and teach people to ignore the suite."""
    root = cfg.root
    if not is_repo(root):
        return []
    out = []
    for fc in fix_commits(root, limit=400, paths=["project/AP", "utilities", "project/IAP"]):
        cfiles = [f for f in fc.files if f.endswith((".c", ".h")) and not f.startswith("library/")]
        if not cfiles:
            continue
        added = _added_lines(root, fc.sha, cfiles)
        total = sum(len(v) for v in added.values())
        if total < 3 or total > 60:
            continue
        files = {k: v[:25] for k, v in added.items()}
        if present_ratio(root, files) < 0.6:
            if stats is not None:
                stats["superseded"] = stats.get("superseded", 0) + 1
            continue
        out.append({"sha": fc.sha, "subject": fc.subject, "date": fc.date, "files": files})
        if len(out) >= limit:
            break
    return out


def generate_tripwires(cfg: Config, *, limit: int = 40) -> dict[str, int]:
    stats: dict = {}
    data = collect(cfg, limit, stats=stats)
    jp = cfg.generated_dir / "history_tripwires.json"
    if data:
        jp.parent.mkdir(parents=True, exist_ok=True)
        jp.write_text(json.dumps(data, indent=1), encoding="utf-8", newline="\n")
    out = [HEADER.format(what="Fix-commit tripwires mined from git history", gen="generate.history"),
           "import json\nimport re\nfrom pathlib import Path\n\nimport pytest\n\nfrom fwqa import testkit\n\n"
           "DATA = {c['sha']: c for c in json.loads((Path(__file__).parent / 'history_tripwires.json').read_text(encoding='utf-8'))}\n\n\n"
           "def _present_ratio(cfg, c):\n    have = tot = 0\n    for rel, lines in c['files'].items():\n        p = cfg.root / rel\n"
           "        text = re.sub(r'\\s+', ' ', p.read_text(encoding='utf-8', errors='replace')) if p.exists() else ''\n"
           "        for ln in lines:\n            tot += 1\n            have += ln in text\n    return have / tot if tot else 1.0\n\n\n"
           "def _accepted(cfg):\n    p = cfg.data_path('triage.json')\n    if not p.exists():\n        return set()\n"
           "    return set(json.loads(p.read_text(encoding='utf-8')).get('_tripwires_accepted', {}).get('shas', []))\n\n\n"] if data else \
          [HEADER.format(what="Fix-commit tripwires", gen="generate.history"), "# no git history available: no tripwires generated\n"]
    for c in data:
        subj = re.sub(r'["\\]', "'", c["subject"])[:110]
        out.append(f'@pytest.mark.kind("regression")\n@pytest.mark.covers("commit:{c["sha"][:10]}", ' +
                   ", ".join(pyrepr("src:" + f) for f in c["files"]) + ')\n'
                   f'def test_fix_{c["sha"][:10]}_not_reverted():\n    """{c["date"]} {subj}"""\n'
                   f'    cfg = testkit.config()\n    if {c["sha"]!r} in _accepted(cfg):\n        pytest.skip("accepted as refactored")\n'
                   f'    r = _present_ratio(cfg, DATA[{c["sha"]!r}])\n'
                   f'    assert r >= 0.6, f"only {{r:.0%}} of the lines added by this fix commit remain: fix reverted or refactored? Review commit {c["sha"][:10]}"\n\n\n')
    changed = write_if_changed(cfg.generated_dir / "test_history_tripwires.py", "".join(out))
    return {"tripwires": len(data), "superseded": stats.get("superseded", 0), "written": int(changed)}
