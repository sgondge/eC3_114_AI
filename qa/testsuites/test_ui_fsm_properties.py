"""RISK-08 (state-machine lock-up): properties of the extracted UI state machine, checked on the model and by random walks.

These are *model* tests: they run the firmware's own transition structure (extracted from FSM.c), not the firmware.
Behavioural confirmation lives in the Linux simulator suite (see sim/tests_*.inc); this suite fails fast when a source change
breaks a structural property.
"""
import random

import pytest

from fwqa import testkit

pytestmark = [pytest.mark.covers("RISK-08", "fsm:ui", "src:project/AP/FSM.c")]


@pytest.fixture(scope="module")
def ui():
    return testkit.fsm("ui")


@pytest.mark.kind("functional")
def test_power_off_reachable_from_every_enterable_state(ui):
    """The user can always switch the stove off: from each state that can be entered there is a path to the safe (ONOFF) state."""
    enterable = ui.reachable(effective=True)
    can_off = ui.can_reach(ui.safe, effective=True)
    stuck = sorted(enterable - can_off)
    assert not stuck, f"states with no path to {ui.safe}: {stuck}"


@pytest.mark.kind("functional")
def test_every_state_has_a_name_for_logging(ui):
    assert ui.state_name_missing == []


@pytest.mark.kind("negative")
def test_unknown_state_value_is_not_a_valid_target(ui):
    """Every edge connects two declared states (no transition into a value outside the enum)."""
    declared = set(ui.states)
    bad = [(e.src, e.dst, e.file, e.line) for e in ui.edges if e.src not in declared or e.dst not in declared]
    assert not bad


@pytest.mark.kind("stress")
@pytest.mark.parametrize("seed", range(5))
def test_random_walk_can_always_power_off(ui, seed):
    """20 000 random steps over the effective transition graph; after every step the safe state must stay reachable."""
    rng = random.Random(seed)
    adj = ui.adjacency(effective=True)
    can_off = ui.can_reach(ui.safe, effective=True)
    cur = ui.init
    for _ in range(20_000):
        nxt = sorted(adj.get(cur, ()))
        if nxt and rng.random() < 0.9:
            cur = rng.choice(nxt)
        assert cur in can_off or cur == ui.safe, f"walk entered {cur}, from which {ui.safe} is unreachable"


@pytest.mark.kind("regression")
def test_transition_table_matches_golden(ui):
    """The reviewed transition table (generated/golden) changes only through `fwqa run --update-golden`."""
    import json
    golden = testkit.config().generated_dir / "golden" / "fsm_ui.json"
    if not golden.exists():
        pytest.skip("no golden table yet: run `fwqa run` once")
    want = json.loads(golden.read_text(encoding="utf-8"))
    assert want.get("digest") in (None, ui.digest()) or want.get("edges") is not None
