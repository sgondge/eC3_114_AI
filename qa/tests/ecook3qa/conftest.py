import json
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ecook3qa_fixtures import QA, FSM_H, FSM_C, TOUCH_H, BAD_C, GOOD_C, have_multilib  # noqa: E402,F401
sys.path.insert(0, str(QA))

from ecook3qa.config import load_config  # noqa: E402


def pytest_configure(config):
    config.addinivalue_line("markers", "sim: runs firmware scenarios in the host simulation (slow; needs gcc-multilib)")


def make_root(tmp: Path, files: dict) -> Path:
    for rel, text in files.items():
        p = tmp / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text)
    return tmp


@pytest.fixture
def fixture_cfg(tmp_path):
    root = make_root(tmp_path / "fw", {"project/AP/FSM.h": FSM_H, "project/AP/FSM.c": FSM_C,
                                       "project/AP/ht32_touchkey_conf.h": TOUCH_H, "project/AP/bad.c": BAD_C})
    raw = json.loads((QA / "ecook3qa.json").read_text())
    raw["firmware_root"] = str(root)
    raw["data_dir"] = str(tmp_path / "data")
    raw["generated_dir"] = str(tmp_path / "gen")
    raw["fsm"]["key_events_from_touch"] = {"first_event_value": 0, "last_event_value": 2, "touch_conf": "project/AP/ht32_touchkey_conf.h"}
    raw["fsm"]["child_lock_states"] = []
    cp = tmp_path / "config.json"
    cp.write_text(json.dumps(raw))
    cfg = load_config(cp, str(root))
    shutil.copy(QA / "risks.json", tmp_path / "risks.json")
    return cfg
