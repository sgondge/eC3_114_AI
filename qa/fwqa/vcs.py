"""Thin git helpers. Everything degrades gracefully when the tree is not a git repository."""
from __future__ import annotations

import re
import shutil
import subprocess
from dataclasses import dataclass
from pathlib import Path

_FIX_RE = re.compile(r"\b(fix(?:e[sd])?|bug|issue|regress\w*|crash\w*|hang|overflow|leak|race|deadlock|corrupt\w*|wrong|incorrect|"
                     r"stuck|lock-?up|storm|ISS-\d+|KI-\d+)\b", re.I)


def _git(root: Path, *args: str, timeout: int = 30) -> tuple[int, str]:
    g = shutil.which("git")
    if not g:
        return 127, ""
    try:
        p = subprocess.run([g, "-C", str(root), *args], capture_output=True, text=True, errors="replace", timeout=timeout)
        return p.returncode, p.stdout
    except (subprocess.TimeoutExpired, OSError):
        return 1, ""


def is_repo(root: Path) -> bool:
    rc, out = _git(root, "rev-parse", "--is-inside-work-tree")
    return rc == 0 and out.strip() == "true"


def info(root: Path) -> dict:
    if not is_repo(root):
        return {"available": False, "commit": None, "branch": None, "dirty": False}
    _, commit = _git(root, "rev-parse", "HEAD")
    _, branch = _git(root, "rev-parse", "--abbrev-ref", "HEAD")
    _, st = _git(root, "status", "--porcelain")
    return {"available": True, "commit": commit.strip() or None, "branch": branch.strip() or None, "dirty": bool(st.strip())}


def changed_files(root: Path, since: str | None) -> list[str]:
    """Repo-relative paths changed in the working tree and (when `since` is given) committed after `since`."""
    if not is_repo(root):
        return []
    files: set[str] = set()
    _, st = _git(root, "status", "--porcelain")
    for ln in st.splitlines():
        if len(ln) > 3:
            path = ln[3:].split(" -> ")[-1].strip().strip('"')
            files.add(path)
    if since:
        rc, out = _git(root, "diff", "--name-only", f"{since}..HEAD")
        if rc == 0:
            files.update(x.strip() for x in out.splitlines() if x.strip())
    return sorted(files)


@dataclass
class FixCommit:
    sha: str
    subject: str
    date: str
    files: list[str]


def fix_commits(root: Path, limit: int = 200, paths: list[str] | None = None) -> list[FixCommit]:
    """Commits whose message looks like a bug fix: the raw material for tripwire regression tests."""
    if not is_repo(root):
        return []
    args = ["log", f"-n{limit}", "--name-only", "--pretty=format:@@%H|%ad|%s", "--date=short"]
    if paths:
        args += ["--", *paths]
    rc, out = _git(root, *args, timeout=60)
    if rc != 0:
        return []
    res: list[FixCommit] = []
    cur: FixCommit | None = None
    for ln in out.splitlines():
        if ln.startswith("@@"):
            sha, date, subj = (ln[2:].split("|", 2) + ["", ""])[:3]
            cur = FixCommit(sha, subj, date, [])
            if _FIX_RE.search(subj):
                res.append(cur)
            else:
                cur = None
        elif ln.strip() and cur is not None:
            cur.files.append(ln.strip())
    return res
