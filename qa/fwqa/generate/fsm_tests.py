"""Model-based tests generated from the extracted state machines.

  * golden transition table: any added/removed transition fails the test until a human accepts it (`generate --update-golden`)
  * per-state invariants: reachable from init, owns an exit, can return to the safe state, has a handler (dispatcher style)
  Invariants that are known to be violated today are generated `xfail(strict=True)`, so they turn into hard regression tests the
  moment the defect is fixed and the generator re-runs.
"""
from __future__ import annotations

import json
from pathlib import Path

from ..analysis.run import AnalysisResult
from ..config import Config
from ..fsm.model import FsmModel
from ..models import FsmIssue
from .common import HEADER, pyrepr, slug, write_if_changed

_BROKEN = {
    "reachable": {"FSM001"},
    "effective": {"FSM001", "FSM002"},
    "safe": {"FSM004", "FSM005", "FSM016"},
    "handler": {"FSM003"},
}


def golden_payload(m: FsmModel) -> dict:
    return {"fsm": m.name, "init": m.init, "safe": m.safe, "states": m.states, "state_values": m.values,
            "transitions": sorted({f"{e.src}|{e.event}|{e.dst}|{e.certainty}" for e in m.edges})}


def _xfail(issues: list[FsmIssue], fsm: str, state: str, inv: str) -> str:
    codes = _BROKEN[inv]
    hit = [i for i in issues if i.fsm == fsm and i.state == state and i.code in codes]
    if not hit:
        return ""
    return f'@pytest.mark.xfail(strict=True, reason={pyrepr(hit[0].code + ": " + hit[0].title)})\n'


def generate_fsm_tests(cfg: Config, res: AnalysisResult, *, update_golden: bool = False) -> dict[str, int]:
    gdir = cfg.generated_dir / "golden"
    gdir.mkdir(parents=True, exist_ok=True)
    out = [HEADER.format(what="State-machine model tests", gen="generate.fsm_tests"),
           "import json\nfrom pathlib import Path\n\nimport pytest\n\nfrom fwqa import testkit\nfrom fwqa.generate.fsm_tests import golden_payload\n\n"
           "GOLDEN = Path(__file__).parent / 'golden'\n\n\n"
           "def _golden(name):\n    return json.loads((GOLDEN / f'fsm_{name}.json').read_text(encoding='utf-8'))\n\n\n"]
    n = 0
    for m in res.fsm_models:
        gp = gdir / f"fsm_{m.name}.json"
        if update_golden or not gp.exists():
            gp.write_text(json.dumps(golden_payload(m), indent=1), encoding="utf-8", newline="\n")
        out.append(
            f'@pytest.mark.covers("fsm:{m.name}")\n@pytest.mark.kind("model")\n'
            f'def test_{m.name}_transition_table_matches_golden():\n'
            f'    """[{m.name}] extracted transition table equals the accepted golden table"""\n'
            f'    cur, gold = golden_payload(testkit.fsm({m.name!r})), _golden({m.name!r})\n'
            f'    added, removed = sorted(set(cur["transitions"]) - set(gold["transitions"])), sorted(set(gold["transitions"]) - set(cur["transitions"]))\n'
            f'    assert cur["states"] == gold["states"] and cur["state_values"] == gold["state_values"], "state enum changed"\n'
            f'    assert not added and not removed, (f"{{len(added)}} transitions added, {{len(removed)}} removed. Review, then run: python -m fwqa generate --update-golden. "\n'
            f'                                       f"added={{added[:6]}} removed={{removed[:6]}}")\n\n\n')
        n += 1
        has_handlers = bool(m.handlers)
        for s in m.states:
            sl = slug(s, 50)
            out.append(
                f'{_xfail(res.fsm_issues, m.name, s, "reachable")}@pytest.mark.covers("fsm:{m.name}")\n@pytest.mark.kind("model")\n'
                f'def test_{m.name}_{sl}_is_reachable():\n    """[{m.name}] {s} is entered by some transition"""\n'
                f'    m = testkit.fsm({m.name!r})\n    assert {s!r} in m.reachable(), "no transition enters {s}"\n\n\n')
            n += 1
            if s != m.safe:
                out.append(
                    f'{_xfail(res.fsm_issues, m.name, s, "safe")}@pytest.mark.covers("fsm:{m.name}")\n@pytest.mark.kind("model")\n'
                    f'def test_{m.name}_{sl}_can_reach_safe_state():\n    """[{m.name}] {s} owns an exit path to {m.safe} (no soft lock)"""\n'
                    f'    m = testkit.fsm({m.name!r})\n    assert {s!r} in m.can_reach({m.safe!r}, strict=True), "{s} cannot reach {m.safe} through an exit it owns"\n\n\n')
                n += 1
            if has_handlers:
                out.append(
                    f'{_xfail(res.fsm_issues, m.name, s, "handler")}@pytest.mark.covers("fsm:{m.name}")\n@pytest.mark.kind("model")\n'
                    f'def test_{m.name}_{sl}_has_event_handler():\n    """[{m.name}] {s} has a handler in the event dispatcher"""\n'
                    f'    m = testkit.fsm({m.name!r})\n    assert {s!r} in m.handlers, "dispatcher has no case for {s}"\n\n\n')
                n += 1
    changed = write_if_changed(cfg.generated_dir / "test_fsm_model.py", "".join(out))
    return {"tests": n, "written": int(changed)}
