"""Fixtures for the fwqa self-tests: build a throw-away firmware project in tmp_path and run the real engine on it."""
from __future__ import annotations

import textwrap
from pathlib import Path

import pytest

from fwqa.config import Config, load_config

_BASE_TOML = """
[project]
name = "fixture"
root = ".."

[paths]
data = "data"
database = "fwqa.sqlite"
reports = "data/reports"
generated = "generated"

[[target]]
name = "AP"
source_globs = ["src/*.c"]
header_globs = ["src/*.h"]

[analysis]
bug_min_severity = "HIGH"
entry_points = ["main"]
blocking_apis = ["delay", "printf"]
flash_api_regex = '\\bFLASH_\\w*(?:Erase|Program)\\w*\\s*\\('
stack_bytes = 2560

[testing]
suites = ["testsuites", "generated"]
workers = 2
timeout_s = 120
retries = 0

[testing.sim]
enabled = false

[testing.hostc]
enabled = false

[monitor]
ram_total = 16384
flash_total = 131072
leak_slope_bytes_per_hour = 8
task_overrun_factor = 1.5
starvation_gap_ms = 2000
stack_warn_pct = 75
"""


def build_project(root: Path, files: dict[str, str], extra_toml: str = "") -> Config:
    """Create <root>/qa/fwqa.toml and <root>/src/<files>; return the loaded Config."""
    (root / "qa").mkdir(parents=True, exist_ok=True)
    (root / "src").mkdir(parents=True, exist_ok=True)
    (root / "qa" / "fwqa.toml").write_text(_BASE_TOML + "\n" + textwrap.dedent(extra_toml), encoding="utf-8")
    for name, text in files.items():
        p = root / "src" / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(textwrap.dedent(text).lstrip("\n"), encoding="utf-8", newline="\n")
    return load_config(root / "qa" / "fwqa.toml")


@pytest.fixture
def project(tmp_path):
    def make(files: dict[str, str], extra_toml: str = "") -> Config:
        return build_project(tmp_path, files, extra_toml)
    return make


@pytest.fixture
def analyse(project):
    """analyse({'a.c': '...'}) -> list[Finding] from the real rule engine."""
    def run(files: dict[str, str], only: set[str] | None = None):
        from fwqa.analysis.engine import AnalysisEngine
        return AnalysisEngine(project(files)).run_all(only=only)
    return run
