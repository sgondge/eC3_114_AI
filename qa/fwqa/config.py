"""Configuration loader (TOML). Everything project specific lives in qa/fwqa.toml."""
from __future__ import annotations

import hashlib
import shutil
import sys
import tomllib
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

QA_DIR = Path(__file__).resolve().parent.parent


@dataclass
class Config:
    raw: dict[str, Any]
    qa_dir: Path
    root: Path                       # firmware repository root
    path: Path | None = None

    # -- helpers -------------------------------------------------------------------------------------
    def get(self, dotted: str, default: Any = None) -> Any:
        cur: Any = self.raw
        for part in dotted.split("."):
            if not isinstance(cur, dict) or part not in cur:
                return default
            cur = cur[part]
        return cur

    def rel(self, p: Path | str) -> str:
        p = Path(p)
        try:
            return p.resolve().relative_to(self.root.resolve()).as_posix()
        except ValueError:
            return p.as_posix()

    def abs(self, rel: str) -> Path:
        p = Path(rel)
        return p if p.is_absolute() else (self.root / p)

    def data_path(self, *parts: str) -> Path:
        d = self.qa_dir / self.get("paths.data", "data")
        d = d.joinpath(*parts)
        return d

    @property
    def db_path(self) -> Path:
        return self.data_path(self.get("paths.database", "fwqa.sqlite"))

    @property
    def reports_dir(self) -> Path:
        return self.qa_dir / self.get("paths.reports", "data/reports")

    @property
    def generated_dir(self) -> Path:
        return self.qa_dir / self.get("paths.generated", "generated")

    @property
    def tools_dir(self) -> Path:
        return self.qa_dir / ".tools"

    @property
    def qa_root(self) -> Path:
        return self.qa_dir

    def digest(self) -> str:
        return hashlib.sha1(repr(sorted(self.raw.items(), key=lambda kv: kv[0])).encode()).hexdigest()[:12]

    # -- tool discovery ---------------------------------------------------------------------------
    def find_tool(self, name: str, extra: list[str] | None = None) -> str | None:
        """Locate an external tool: explicit config, env var, PATH, then well-known install dirs."""
        import os
        env = os.environ.get(f"FWQA_{name.upper().replace('-', '_')}")
        cands = [env, self.get(f"tools.{name}")] + (extra or [])
        for c in cands:
            if c and Path(c).exists():
                return str(c)
        w = shutil.which(name)
        if w:
            return w
        executable = f"{name}.exe" if sys.platform == "win32" else name
        local_dirs = (
            self.tools_dir / ("Scripts" if sys.platform == "win32" else "bin"),
            self.tools_dir / "cmake" / "data" / "bin",
        )
        for directory in local_dirs:
            p = directory / executable
            if p.exists():
                return str(p)
        if sys.platform == "win32":
            for base in (r"C:\Program Files", r"C:\Program Files (x86)"):
                for sub in (name, name.capitalize()):
                    p = Path(base) / sub / f"{name}.exe"
                    if p.exists():
                        return str(p)
        return None

    def find_c_compiler(self) -> list[str] | None:
        """Return a command prefix for a C compiler driver ('gcc', 'clang', or 'zig cc'), or None."""
        import os
        for name in ("gcc", "clang", "cc"):
            w = shutil.which(name)
            if w:
                return [w]
        zig = self._find_zig()
        if zig:
            return [zig, "cc"]
        return None

    def _find_zig(self) -> str | None:
        w = shutil.which("zig")
        if w:
            return w
        cand = self.tools_dir / "ziglang" / ("zig.exe" if sys.platform == "win32" else "zig")
        return str(cand) if cand.exists() else None


def load_config(path: str | Path | None = None) -> Config:
    p = Path(path) if path else QA_DIR / "fwqa.toml"
    with open(p, "rb") as fh:
        raw = tomllib.load(fh)
    root = (p.parent / raw.get("project", {}).get("root", "..")).resolve()
    return Config(raw=raw, qa_dir=p.parent.resolve(), root=root, path=p)
