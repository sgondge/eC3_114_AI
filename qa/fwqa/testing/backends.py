"""Execution backends. Every backend: availability check, run(specs) -> outcomes. A crash or hang in one job never affects the others."""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable

from ..config import Config
from ..models import TestOutcome, TestSpec, STATUS_BAD
from .simparse import parse_sim_output

Log = Callable[[str], None]


@dataclass
class RunCtx:
    cfg: Config
    workers: int = 4
    timeout_s: int = 600
    retries: int = 1
    log: Log = lambda m: None
    coverage: bool = False
    extra_env: dict[str, str] = field(default_factory=dict)


def _kill_tree(p: subprocess.Popen) -> None:
    try:
        if sys.platform == "win32":
            subprocess.run(["taskkill", "/F", "/T", "/PID", str(p.pid)], capture_output=True)
        else:
            p.kill()
    except Exception:
        pass


def run_proc(cmd: list[str], *, cwd: Path, timeout: int, env: dict[str, str] | None = None) -> tuple[int, str, bool]:
    """Run a process with a hard timeout (kills the whole tree). Returns (rc, output, timed_out)."""
    e = os.environ.copy()
    e.update(env or {})
    p = subprocess.Popen(cmd, cwd=str(cwd), env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    try:
        out, _ = p.communicate(timeout=timeout)
        return p.returncode, out or "", False
    except subprocess.TimeoutExpired:
        _kill_tree(p)
        try:
            out, _ = p.communicate(timeout=10)
        except Exception:
            out = ""
        return -9, (out or "") + f"\n[fwqa] killed after {timeout}s timeout", True


class Backend:
    name = "base"

    def available(self, ctx: RunCtx) -> tuple[bool, str]:
        return True, ""

    def run(self, specs: list[TestSpec], ctx: RunCtx) -> list[TestOutcome]:
        raise NotImplementedError


# ---------------------------------------------------------------------------------------------------------------------------
class PytestBackend(Backend):
    name = "pytest"

    def available(self, ctx: RunCtx) -> tuple[bool, str]:
        try:
            import pytest  # noqa: F401
            return True, ""
        except ImportError:
            return False, "pytest is not installed (pip install pytest)"

    @staticmethod
    def _id_from_junit(cfg: Config, classname: str, name: str) -> str:
        base = name.split("[")[0]
        parts = classname.split(".") if classname else []
        for i in range(len(parts), 0, -1):
            rel = "/".join(parts[:i]) + ".py"
            if (cfg.qa_dir / rel).exists():
                cls = parts[i:]
                return f"pytest::{rel}::" + "::".join(cls + [base])
        return f"pytest::{classname}::{base}"

    def _run_target(self, ctx: RunCtx, target: str, label: str) -> tuple[list[TestOutcome], bool]:
        with tempfile.TemporaryDirectory(prefix="fwqa_") as td:
            xml = Path(td) / "junit.xml"
            cmd = [sys.executable, "-m", "pytest", target, "-q", "-p", "no:cacheprovider", "--rootdir", str(ctx.cfg.qa_dir),
                   f"--junitxml={xml}", "-o", "junit_family=xunit2", "--tb=short", "--disable-warnings"]
            env = {"PYTHONPATH": os.pathsep.join([str(ctx.cfg.qa_dir), str(Path(__file__).resolve().parents[2]), os.environ.get("PYTHONPATH", "")]), "FWQA_CONFIG": str(ctx.cfg.path or ""),
                   "PYTHONDONTWRITEBYTECODE": "1", **ctx.extra_env}
            t0 = time.time()
            rc, out, timed_out = run_proc(cmd, cwd=ctx.cfg.qa_dir, timeout=ctx.timeout_s, env=env)
            wall = int((time.time() - t0) * 1000)
            outs: dict[str, TestOutcome] = {}
            if xml.exists():
                try:
                    root = ET.parse(xml).getroot()
                except ET.ParseError:
                    root = None
                if root is not None:
                    for tc in root.iter("testcase"):
                        tid = self._id_from_junit(ctx.cfg, tc.get("classname", ""), tc.get("name", ""))
                        dur = int(float(tc.get("time", "0")) * 1000)
                        status, msg, detail = "passed", "", ""
                        for ch in tc:
                            if ch.tag == "failure":
                                status = "xpassed" if "XPASS" in (ch.get("message") or "") else "failed"
                                msg, detail = ch.get("message") or "", ch.text or ""
                            elif ch.tag == "error":
                                status, msg, detail = "error", ch.get("message") or "", ch.text or ""
                            elif ch.tag == "skipped":
                                status = "xfailed" if "xfail" in (ch.get("type") or "") else "skipped"
                                msg = ch.get("message") or ""
                        prev = outs.get(tid)
                        if prev:                       # parametrized: aggregate, worst status wins
                            order = ["passed", "skipped", "xfailed", "xpassed", "failed", "error"]
                            if order.index(status) > order.index(prev.status):
                                prev.status, prev.message, prev.detail = status, msg, detail
                            prev.duration_ms += dur
                        else:
                            outs[tid] = TestOutcome(tid, status, dur, 1, False, msg[:500], detail[-6000:], "pytest")
            if not outs:
                if timed_out:
                    msg = f"pytest timed out after {ctx.timeout_s}s"
                elif out.strip():
                    msg = f"pytest produced no result (rc={rc}): " + out.strip().splitlines()[-1][:200]
                else:
                    msg = f"pytest produced no output (rc={rc})"
                return [TestOutcome(f"pytest::{label}::<collection>", "error", wall, 1, False, msg, out[-6000:], "pytest")], timed_out
            return list(outs.values()), timed_out

    def run(self, specs: list[TestSpec], ctx: RunCtx) -> list[TestOutcome]:
        files: dict[str, list[TestSpec]] = {}
        for s in specs:
            files.setdefault(s.source, []).append(s)          # `specs` arrive in priority order
        results: dict[str, TestOutcome] = {}

        def job(rel: str) -> list[TestOutcome]:
            ctx.log(f"pytest  {rel}")
            outs, _ = self._run_target(ctx, rel, rel)
            return outs

        with ThreadPoolExecutor(max_workers=max(1, ctx.workers)) as ex:
            futs = {ex.submit(job, rel): rel for rel in files}
            for f in as_completed(futs):
                rel = futs[f]
                try:
                    for o in f.result():
                        results[o.test_id] = o
                except Exception as e:                           # isolation: a runner bug must not kill the run
                    for s in files[rel]:
                        results[s.test_id] = TestOutcome(s.test_id, "error", 0, 1, False, f"runner exception: {e}", "", "pytest")
        # specs the file did not report (e.g. syntax error) become errors, not silent drops
        for rel, ss in files.items():
            for s in ss:
                if s.test_id not in results and not any(k.startswith(f"pytest::{rel}::") and k.endswith("::<collection>") for k in results):
                    results[s.test_id] = TestOutcome(s.test_id, "error", 0, 1, False, "test was discovered but not reported by pytest", "", "pytest")
        # retries: re-run each failed test on its own; pass-after-retry == flaky
        for tid in [t for t, o in results.items() if o.status in ("failed", "error") and not t.endswith("::<collection>")]:
            node = tid[len("pytest::"):]
            for attempt in range(1, ctx.retries + 1):
                ctx.log(f"retry {attempt}/{ctx.retries}  {tid}")
                outs, _ = self._run_target(ctx, node, node)
                r = next((o for o in outs if o.test_id == tid), None)
                first = results[tid]
                first.attempts = attempt + 1
                if r and r.status in ("passed", "xfailed"):
                    first.status, first.flaky = r.status, True
                    first.message = f"flaky: failed first, passed on retry {attempt}. First failure: {first.message}"[:500]
                    break
        return list(results.values())


# ---------------------------------------------------------------------------------------------------------------------------
_UNITY_LINE = re.compile(r"^(?P<file>.+?):(?P<line>\d+):(?P<name>\w+):(?P<res>PASS|FAIL|IGNORE)(?::\s*(?P<msg>.*))?$")


class HostCBackend(Backend):
    """Compile firmware modules with a host C compiler and run Unity-style tests (qa/c_unit/test_*.c)."""
    name = "hostc"

    def available(self, ctx: RunCtx) -> tuple[bool, str]:
        if ctx.cfg.get("testing.hostc.enabled", "auto") is False:
            return False, "disabled in config"
        cc = ctx.cfg.find_c_compiler()
        return (True, "") if cc else (False, "no C compiler (gcc/clang or `pip install ziglang` into qa/.tools)")

    def run(self, specs: list[TestSpec], ctx: RunCtx) -> list[TestOutcome]:
        cc = ctx.cfg.find_c_compiler() or []
        by_file: dict[str, list[TestSpec]] = {}
        for s in specs:
            by_file.setdefault(s.source, []).append(s)
        build_dir = ctx.cfg.data_path("hostc-build")
        build_dir.mkdir(parents=True, exist_ok=True)
        root = ctx.cfg.root
        inc = ["-I", str(ctx.cfg.qa_dir / "c_unit"), "-I", str(build_dir), "-I", str(root / "utilities" / "common"), "-I", str(root / "project" / "AP"),
               "-I", str(root / "utilities")]

        def job(rel: str) -> list[TestOutcome]:
            src = ctx.cfg.qa_dir / rel
            text = src.read_text(encoding="utf-8", errors="replace")
            try:
                from .extract_c import extract_for_test
                tdir = build_dir / src.stem; tdir.mkdir(parents=True, exist_ok=True); extract_for_test(ctx.cfg, src, tdir)
            except Exception as ex_:
                return [TestOutcome(s.test_id, "error", 0, 1, False, f"extract failed: {ex_}", "", "hostc") for s in by_file[rel]]
            links = re.search(r"//\s*links:\s*(.+)", text)
            extra = [str((src.parent / x.strip()).resolve()) for x in links.group(1).split(",")] if links else []
            defs = re.search(r"//\s*defines:\s*(.+)", text)
            dflags = ["-D" + d.strip() for d in defs.group(1).split(",")] if defs else []
            exe = build_dir / (src.stem + (".exe" if sys.platform == "win32" else ""))
            cmd = cc + ["-std=gnu99", "-O0", "-g", "-Wall", "-Wno-unused-function", "-I", str(tdir), *inc, *dflags, str(src), *extra, "-o", str(exe)]
            if exe.exists():
                exe.unlink()
            rc, out, to = run_proc(cmd, cwd=build_dir, timeout=ctx.timeout_s)
            if rc != 0 or not exe.exists():
                return [TestOutcome(s.test_id, "error", 0, 1, False, "compile failed: " + (out.strip().splitlines() or [""])[-1][:300], out[-6000:], "hostc")
                        for s in by_file[rel]]
            t0 = time.time()
            rc, out, to = run_proc([str(exe)], cwd=build_dir, timeout=min(ctx.timeout_s, 300))
            wall = int((time.time() - t0) * 1000)
            seen: dict[str, TestOutcome] = {}
            for ln in out.splitlines():
                m = _UNITY_LINE.match(ln.strip())
                if m:
                    tid = f"hostc::{src.stem}::{m.group('name')}"
                    st = {"PASS": "passed", "FAIL": "failed", "IGNORE": "skipped"}[m.group("res")]
                    seen[tid] = TestOutcome(tid, st, 0, 1, False, f"{m.group('file')}:{m.group('line')} {m.group('msg') or ''}".strip() if st == "failed" else "", "", "hostc")
            res = []
            for s in by_file[rel]:
                o = seen.get(s.test_id)
                if o is None:
                    o = TestOutcome(s.test_id, "error", wall, 1, False, "timed out" if to else f"no result line (exit {rc})", out[-4000:], "hostc")
                res.append(o)
            return res

        outs: list[TestOutcome] = []
        with ThreadPoolExecutor(max_workers=max(1, ctx.workers)) as ex:
            for fut in as_completed([ex.submit(job, r) for r in by_file]):
                outs += fut.result()
        return outs


# ---------------------------------------------------------------------------------------------------------------------------
class SimBackend(Backend):
    """Runs sim/run.sh. Needs Linux + bash + gcc-multilib (+ qemu-i386 where page 0 cannot be mapped). Elsewhere results are imported."""
    name = "sim"

    def available(self, ctx: RunCtx) -> tuple[bool, str]:
        mode = ctx.cfg.get("testing.sim.enabled", "auto")
        if mode is False or mode == "false":
            return False, "disabled in config"
        if not sys.platform.startswith("linux"):
            return False, f"the simulator needs Linux (running on {sys.platform}); stored results are imported instead"
        if not shutil.which("bash") or not shutil.which("gcc"):
            return False, "bash/gcc not found"
        return True, ""

    def run(self, specs: list[TestSpec], ctx: RunCtx) -> list[TestOutcome]:
        sim = ctx.cfg.root / ctx.cfg.get("testing.sim.dir", "sim")
        timeout = int(ctx.cfg.get("testing.sim.timeout_s", 3600))
        rc, out, to = run_proc(["bash", str(sim / "run.sh")], cwd=ctx.cfg.root, timeout=timeout)
        parsed = parse_sim_output(out)
        res = []
        for s in specs:
            r = parsed.get(s.name)
            if r is None:
                res.append(TestOutcome(s.test_id, "error" if (rc != 0 or to) else "skipped", 0, 1, False,
                                       "simulation did not report this scenario" + (" (timeout)" if to else ""), out[-3000:], "sim"))
            else:
                res.append(TestOutcome(s.test_id, r.status, 0, 1, False, " | ".join(r.fails[:3]), "\n".join(r.fails), "sim"))
        return res


# ---------------------------------------------------------------------------------------------------------------------------
class CTestBackend(Backend):
    name = "ctest"

    def _build(self, ctx: RunCtx) -> Path:
        return ctx.cfg.abs(ctx.cfg.get("testing.ctest.build_dir", "build"))

    def available(self, ctx: RunCtx) -> tuple[bool, str]:
        if not ctx.cfg.find_tool("ctest"):
            return False, "ctest not installed"
        if not (self._build(ctx) / "CTestTestfile.cmake").exists():
            return False, f"no CTest build tree at {self._build(ctx)}"
        return True, ""

    def discover(self, ctx: RunCtx) -> list[TestSpec]:
        ok, _ = self.available(ctx)
        if not ok:
            return []
        rc, out, _ = run_proc([ctx.cfg.find_tool("ctest") or "ctest", "-N"], cwd=self._build(ctx), timeout=60)
        return [TestSpec(f"ctest::{m.group(1)}", "ctest", m.group(1), "unit", "ctest", "", [], False, m.group(1))
                for m in re.finditer(r"Test\s+#\d+:\s+(\S+)", out)]

    def run(self, specs: list[TestSpec], ctx: RunCtx) -> list[TestOutcome]:
        with tempfile.TemporaryDirectory(prefix="fwqa_ct_") as td:
            xml = Path(td) / "ctest.xml"
            rc, out, to = run_proc([ctx.cfg.find_tool("ctest") or "ctest", "-j", str(ctx.workers), "--output-on-failure", "--timeout", str(ctx.timeout_s),
                                    "--output-junit", str(xml)], cwd=self._build(ctx), timeout=ctx.timeout_s * 2)
            res = []
            if xml.exists():
                for tc in ET.parse(xml).getroot().iter("testcase"):
                    st = "failed" if tc.find("failure") is not None else "skipped" if tc.find("skipped") is not None else "passed"
                    res.append(TestOutcome(f"ctest::{tc.get('name')}", st, int(float(tc.get("time", "0")) * 1000), 1, False, "", (tc.findtext("system-out") or "")[-4000:], "ctest"))
            return res


BACKENDS: dict[str, Backend] = {b.name: b for b in (PytestBackend(), HostCBackend(), SimBackend(), CTestBackend())}
