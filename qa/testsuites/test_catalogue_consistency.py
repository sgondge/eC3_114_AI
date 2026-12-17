"""The agent's own knowledge base must stay consistent with the simulator and the requirements (fault + risk catalogues)."""
import re
from pathlib import Path

import pytest

from fwqa import testkit
from fwqa.faults.catalog import FAULTS
from fwqa.risks.catalog import RISKS

pytestmark = pytest.mark.kind("static")

REQUIRED_RISKS = {
    "RISK-01": "never reconnects", "RISK-02": "infinite retry", "RISK-03": "power measurement", "RISK-04": "session log",
    "RISK-05": "cloud sync", "RISK-06": "rtc", "RISK-07": "watchdog", "RISK-08": "state", "RISK-09": "battery",
    "RISK-10": "modem", "RISK-11": "memory", "RISK-12": "flash wear", "RISK-13": "power failure",
}


@pytest.mark.covers("RISK-01", "RISK-13")
def test_all_thirteen_required_risk_scenarios_are_present():
    names = {r.id: r.name.lower() for r in RISKS}
    assert set(names) == set(REQUIRED_RISKS)
    for rid, kw in REQUIRED_RISKS.items():
        assert kw in names[rid], f"{rid} is '{names[rid]}', expected a mention of '{kw}'"


@pytest.mark.parametrize("risk", RISKS, ids=lambda r: r.id)
def test_each_risk_has_the_required_fields(risk):
    assert risk.trigger.strip() and risk.impact.strip() and risk.mitigation.strip()
    assert risk.level in {"CRITICAL", "HIGH", "MEDIUM", "LOW"}
    assert len(risk.proposed) >= 2, "each risk needs proposed test coverage"
    assert len({p.id for p in risk.proposed}) == len(risk.proposed)


def test_risk_faults_exist():
    known = {f.id for f in FAULTS}
    for r in RISKS:
        assert set(r.faults) <= known, (r.id, set(r.faults) - known)
        for p in r.proposed:
            assert set(p.faults) <= known, (r.id, p.id)


def test_faults_cover_the_required_injection_list():
    text = " ".join((f.name + " " + f.inject).lower() for f in FAULTS)
    for needle in ("disconnect", "signal", "sim", "cloud", "eeprom", "rtc", "sensor", "brownout", "power", "heap"):
        assert needle in text, f"no fault for '{needle}'"


def test_unsupported_faults_state_what_is_missing():
    for f in FAULTS:
        if f.support != "full":
            assert f.gap_note.strip(), f"{f.id} is {f.support} but has no gap_note"


def test_fully_supported_faults_use_real_simulator_symbols():
    """A 'full' fault must inject through a symbol that exists in sim/: otherwise generated scenarios would not compile."""
    cfg = testkit.config()
    sim_dir = cfg.root / cfg.get("testing.sim.dir", "sim")          # the simulator moved once (sim/ -> qa/sim/): follow the config
    files = list(sim_dir.glob("*.[ch]"))
    assert files, f"no simulator sources in {sim_dir}"
    sim = "".join(p.read_text(encoding="utf-8", errors="replace") for p in files)
    missing = []
    for f in FAULTS:
        if f.support != "full":
            continue
        for sym in set(re.findall(r"\b(?:modem_\w+|NF_\w+|m_[a-z_0-9]+)\b", f.inject)):
            if not re.search(rf"\b{re.escape(sym)}\b", sim):
                missing.append((f.id, sym))
    assert not missing, missing


def test_fault_existing_patterns_are_valid_regexes():
    for f in FAULTS:
        if f.existing:
            re.compile(f.existing)
    for r in RISKS:
        if r.sim_match:
            re.compile(r.sim_match)
