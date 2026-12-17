"""Every simulation scenario as a pytest test (automatic discovery through `ecook3_sim --list`).

    pytest -m sim                    # all scenarios
    pytest -m sim -k "T9 or SMS"     # a subset
The QA agent (`python -m ecook3qa all`) is the main runner; this exists so the scenarios also show up in any
pytest-based tooling and IDE test explorer.
"""
import pytest

from ecook3qa_fixtures import QA, have_multilib

pytestmark = pytest.mark.sim

_sim = None


def _get_sim():
    global _sim
    if _sim is None:
        from ecook3qa.config import load_config
        from ecook3qa.sim import Sim
        _sim = Sim(load_config(QA / "ecook3qa.json"))
        _sim.build()
    return _sim


def _ids():
    if not have_multilib():
        return []
    try:
        return _get_sim().list()
    except Exception:
        return []


def pytest_generate_tests(metafunc):
    """Build and list the simulation only when the sim marker is selected (pytest -m sim), so a plain pytest run of
    the qa/ suites stays fast and works on Windows."""
    if "scenario" in metafunc.fixturenames:
        expr = metafunc.config.getoption("markexpr") or ""
        want = "sim" in expr and "not sim" not in expr
        metafunc.parametrize("scenario", _ids() if want else [])


def test_scenario(scenario):
    from ecook3qa.runner import classify
    sim = _get_sim()
    rc, out, dur, timed_out = sim.run(scenario, timeout=900)
    r = classify(scenario, rc, out, timed_out)
    if r.status != "pass":
        lines = "\n".join(f"  {f['kind']}: {f['check']} -> {f['detail'][:200]}" for f in r.failures)
        pytest.fail(f"{scenario} {r.status}:\n{lines}", pytrace=False)
