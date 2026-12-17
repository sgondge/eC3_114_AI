"""Shared data model. Plain dataclasses so everything serialises to JSON/SQLite without ceremony."""
from __future__ import annotations

import hashlib
import re
from dataclasses import asdict, dataclass, field
from typing import Any

SEVERITIES = ["INFO", "LOW", "MEDIUM", "HIGH", "CRITICAL"]
SEV_RANK = {s: i for i, s in enumerate(SEVERITIES)}


def sev_at_least(sev: str, floor: str) -> bool:
    return SEV_RANK.get(sev, 0) >= SEV_RANK.get(floor, 0)


def _norm(s: str) -> str:
    return re.sub(r"\s+", " ", s or "").strip()


def make_fingerprint(*parts: str) -> str:
    """Stable id of a defect. Deliberately excludes line numbers so moving code does not create 'new' bugs."""
    h = hashlib.sha1("|".join(_norm(p) for p in parts).encode("utf-8", "replace")).hexdigest()
    return h[:16]


@dataclass
class Finding:
    """One static-analysis / review finding."""
    rule_id: str
    severity: str
    title: str
    description: str
    root_cause: str
    risk_impact: str
    recommendation: str
    file: str                      # repo-relative, forward slashes
    function: str = ""
    line: int = 0
    end_line: int = 0
    category: str = "logic"
    confidence: str = "medium"     # low | medium | high  (how likely it is a true positive)
    source: str = "fwqa"           # fwqa | cppcheck | clang-tidy
    target: str = "AP"
    snippet: str = ""
    fingerprint: str = ""
    tags: list[str] = field(default_factory=list)

    def __post_init__(self) -> None:
        if not self.fingerprint:
            self.fingerprint = make_fingerprint(self.rule_id, self.file, self.function, self.snippet or self.title)

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)

    @property
    def location(self) -> str:
        return f"{self.file}:{self.line}" if self.line else self.file


@dataclass
class FsmIssue:
    fsm: str
    code: str
    severity: str
    title: str
    description: str
    state: str = ""
    event: str = ""
    file: str = ""
    line: int = 0
    recommendation: str = ""
    fingerprint: str = ""

    def __post_init__(self) -> None:
        if not self.fingerprint:
            self.fingerprint = make_fingerprint("fsm", self.fsm, self.code, self.state, self.event, self.title)

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


@dataclass
class TestSpec:
    __test__ = False
    """A discovered test case (any backend)."""
    test_id: str                   # globally unique, e.g. pytest::testsuites/test_x.py::test_y  |  sim::T7-01
    suite: str
    name: str
    kind: str = "functional"       # functional | negative | stress | regression | fault | model | static | unit
    backend: str = "pytest"        # pytest | sim | hostc | ctest | import
    source: str = ""               # file that defines it
    covers: list[str] = field(default_factory=list)   # source files / functions / risk ids / fsm names it exercises
    generated: bool = False
    title: str = ""


@dataclass
class TestOutcome:
    __test__ = False
    test_id: str
    status: str                    # passed | failed | skipped | error | xfailed | xpassed
    duration_ms: int = 0
    attempts: int = 1
    flaky: bool = False
    message: str = ""
    detail: str = ""
    backend: str = "pytest"


STATUS_OK = {"passed", "xfailed"}
STATUS_BAD = {"failed", "error", "xpassed"}   # xpassed on strict markers means a known bug got fixed: needs attention
