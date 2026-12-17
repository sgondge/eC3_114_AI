"""Test prioritisation: run what is most likely to fail (and cheapest) first."""
from __future__ import annotations

import math
from typing import Any

from ..models import TestSpec, STATUS_BAD


def score(spec: TestSpec, hist: dict[str, Any] | None, changed: list[str]) -> float:
    s = 0.0
    h = hist or {}
    if h.get("last_status") in STATUS_BAD:
        s += 100
    s += 12 * min(int(h.get("recent_fails") or 0), 5)
    s += 5 * min(int(h.get("flaky_total") or 0), 3)
    if not h:
        s += 40                                   # never run before: new tests first
    if spec.source and any(spec.source == c or c.endswith(spec.source) for c in changed):
        s += 60                                   # the test itself changed
    for cov in spec.covers:
        tgt = cov.split(":", 1)[-1]
        if any(tgt and (tgt in c or c.endswith(tgt)) for c in changed):
            s += 50
            break
    if spec.kind in ("model", "static", "unit"):
        s += 15                                   # fast, high signal
    if spec.generated:
        s += 5
    dur = float(h.get("avg_duration_ms") or 0)
    s -= math.log1p(dur) * 1.5
    return s


def order(specs: list[TestSpec], inputs: dict[str, dict[str, Any]], changed: list[str]) -> list[TestSpec]:
    return sorted(specs, key=lambda sp: -score(sp, inputs.get(sp.test_id), changed))
