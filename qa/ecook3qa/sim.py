"""Driver for the host simulation in qa/sim/: builds (cached, instrumented), scenario discovery, execution, parsing.

Build variants: "as-is" compiles the working tree unchanged. Other variants (config "variants") copy the tree
and apply literal find/replace patches first, e.g. to disable a bench-only line so it does not mask the rest.
"""
from __future__ import annotations

import hashlib
import os
import re
import shutil
import subprocess
import time
from dataclasses import dataclass, field
from pathlib import Path

PASS_KINDS = {"ok", "fixed", "not-reprod."}
FAIL_KINDS = {"FAIL", "CHANGED"}
NEUTRAL_KINDS = {"KNOWN", "info", "REPRODUCED"}

_HDR = re.compile(r"^\[([^\]]+)\]\s*(.*)$")
_RES = re.compile(r"^  (\S+)\s+(.*?)(?:  -> (.*))?$")
_MON = re.compile(r"(\w+)=(-?\d+)")


@dataclass
class Check:
    kind: str
    what: str
    detail: str = ""


@dataclass
class Block:
    id: str
    title: str
    checks: list = field(default_factory=list)
    info: list = field(default_factory=list)
    monitor: dict = field(default_factory=dict)


def parse_output(text: str) -> list:
    """Split simulation output into scenario blocks with their checks."""
    blocks, cur = [], None
    for line in text.splitlines():
        m = _HDR.match(line)
        if m and not line.startswith(" "):
            cur = Block(id=m.group(1), title=m.group(2).strip())
            blocks.append(cur)
            continue
        if cur is None or not line.startswith("  "):
            continue
        if line.startswith("  monitor "):
            cur.monitor = {k: int(v) for k, v in _MON.findall(line)}
            continue
        r = _RES.match(line)
        if not r:
            continue
        kind, what, detail = r.group(1), r.group(2).strip(), (r.group(3) or "").strip()
        if kind in PASS_KINDS or kind in FAIL_KINDS or kind in ("KNOWN", "REPRODUCED"):
            cur.checks.append(Check(kind, what, detail))
        else:
            cur.info.append(line.strip())
    return blocks


def _tree_hash(paths, extra="") -> str:
    h = hashlib.sha256(extra.encode())
    for base in paths:
        base = Path(base)
        if not base.exists():
            continue
        for p in sorted(base.rglob("*")) if base.is_dir() else [base]:
            if p.is_file() and p.suffix in (".c", ".h", ".inc", ".sh", ".s"):
                h.update(str(p.relative_to(base.parent)).encode())
                h.update(p.read_bytes())
    return h.hexdigest()[:16]


class Sim:
    def __init__(self, cfg, variant: str = "as-is"):
        self.cfg = cfg
        self.variant = variant
        self.vdir = cfg.build_dir / variant
        self.vdir.mkdir(parents=True, exist_ok=True)
        self.binary = self.vdir / "ecook3_sim"
        self.objdir = self.vdir / "obj"
        self._executor = None

    # ------------------------------------------------------------ tree for this variant
    def tree(self) -> Path:
        root = self.cfg.fw_root
        vcfg = self.cfg.raw.get("variants", {}).get(self.variant)
        if self.variant == "as-is" or not vcfg:
            return root
        t = self.vdir / "tree"
        for sub in ("project", self.cfg.sim("dir", "qa/sim"), "utilities"):
            if (t / sub).exists():
                shutil.rmtree(t / sub)
            shutil.copytree(root / sub, t / sub)
        if not (t / "library").exists():
            (t / "library").symlink_to(root / "library")
        for p in vcfg.get("patches", []):
            f = t / p["file"]
            s = f.read_text(encoding="utf-8", errors="replace")
            if p["find"] not in s:
                print(f"[variant {self.variant}] patch text no longer in {p['file']} (already removed?): {p['find'][:60]!r}")
                continue
            f.write_text(s.replace(p["find"], p["replace"]), encoding="utf-8")
        return t

    # ------------------------------------------------------------ build
    def build(self, force=False) -> Path:
        tree = self.tree()
        flags = "--coverage -fstack-usage"
        stamp = self.vdir / "build.stamp"
        h = _tree_hash([tree / "project" / "AP", tree / "utilities", tree / self.cfg.sim("dir", "qa/sim")], extra=flags + self.variant)
        self.source_tree = tree
        if not force and self.binary.exists() and stamp.exists() and stamp.read_text() == h:
            return self.binary
        if self.objdir.exists():
            shutil.rmtree(self.objdir)
        env = dict(os.environ, SIM_OBJDIR=str(self.objdir), SIM_FW_CFLAGS=flags, SIM_LDFLAGS="--coverage", SIM_MONITOR="1")
        cmd = ["bash", str(tree / self.cfg.sim("build_script", "qa/sim/build.sh")), str(tree), str(self.binary)]
        p = subprocess.run(cmd, env=env, capture_output=True, text=True)
        (self.vdir / "build.log").write_text(p.stdout + p.stderr)
        if p.returncode != 0:
            raise RuntimeError(f"simulation build failed (see {self.vdir / 'build.log'}):\n{(p.stdout + p.stderr)[-3000:]}")
        stamp.write_text(h)
        return self.binary

    # ------------------------------------------------------------ execution
    def executor(self) -> list:
        """[] when the binary can map page 0 natively, otherwise the qemu-i386 prefix."""
        if self._executor is not None:
            return self._executor
        try:
            ok = subprocess.run([str(self.binary), "__none__"], capture_output=True, timeout=30).returncode == 0
        except (OSError, subprocess.TimeoutExpired):
            ok = False
        if ok:
            self._executor = []
        elif shutil.which("qemu-i386"):
            self._executor = ["qemu-i386", "-B", "0x100000000", "-L", "/"]
        else:
            raise RuntimeError("page 0 cannot be mapped (try: sudo sysctl vm.mmap_min_addr=0) and qemu-i386 is not installed")
        return self._executor

    def executor_name(self) -> str:
        return "qemu" if self.executor() else "native"

    def list(self) -> list:
        p = subprocess.run([str(self.binary), "--list"], capture_output=True, text=True, timeout=30)
        return [x.strip() for x in p.stdout.splitlines() if x.strip()]

    def run(self, test_id: str, timeout: float, gcov_dir: Path | None = None):
        env = dict(os.environ)
        if gcov_dir:
            gcov_dir.mkdir(parents=True, exist_ok=True)
            env["GCOV_PREFIX"] = str(gcov_dir)
            env["GCOV_PREFIX_STRIP"] = str(len(self.objdir.resolve().parts) - 1)
        t0 = time.time()
        try:
            p = subprocess.run(self.executor() + [str(self.binary), "=" + test_id], capture_output=True, text=True,
                               timeout=timeout, env=env, errors="replace")
            return p.returncode, p.stdout + p.stderr, time.time() - t0, False
        except subprocess.TimeoutExpired as e:
            out = (e.stdout or b"").decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
            return -9, out, time.time() - t0, True
