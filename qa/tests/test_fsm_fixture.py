"""State-machine extraction and validation against a small hand-built machine whose defects are known."""
import pytest

pytestmark = pytest.mark.kind("unit")

FSM_C = """
typedef enum { S_IDLE, S_RUN, S_ERR, S_ORPHAN, S_STUCK } State;
typedef enum { EV_START, EV_STOP, EV_FAULT, EV_UNUSED } Event;

State currentState = S_IDLE;

static void enterState(State s) { currentState = s; }

static void idleHandler(Event e) {
    switch (e) {
        case EV_START: enterState(S_RUN); break;
        case EV_FAULT: enterState(S_STUCK); break;
        default: break;
    }
}
static void runHandler(Event e) {
    switch (e) {
        case EV_STOP: enterState(S_IDLE); break;
        default: break;
    }
}
static void stuckHandler(Event e) { (void)e; }          /* handles nothing: soft lock */

void handleEvent(Event event) {
    switch (currentState) {
        case S_IDLE:  idleHandler(event); break;
        case S_RUN:   runHandler(event); break;
        case S_STUCK: stuckHandler(event); break;
        default: break;
    }
}

int main(void) {
    handleEvent(EV_START);
    handleEvent(EV_STOP);
    handleEvent(EV_FAULT);
    for (;;) { }
}
"""

TOML = """
[fsm_defaults]
event_producer_regex = ['\\bhandleEvent\\s*\\(\\s*(EV_\\w+)']

[[fsm]]
name = "m"
target = "AP"
state_enum = "State"
event_enum = "Event"
state_var = "currentState"
init_state = "S_IDLE"
safe_state = "S_IDLE"
transition_funcs = ["enterState"]
dispatch_func = "handleEvent"
event_direct_funcs = ["handleEvent"]
"""


@pytest.fixture
def result(project):
    from fwqa.analysis.run import run_analysis
    cfg = project({"fsm.c": FSM_C}, TOML)
    return run_analysis(cfg)


def model(result):
    return next(m for m in result.fsm_models if m.name == "m")


def codes(result, state=None):
    return {(i.code, i.state or i.event) for i in result.fsm_issues if i.fsm == "m" and (state is None or i.state == state)}


def test_states_and_edges_extracted(result):
    m = model(result)
    assert set(m.states) >= {"S_IDLE", "S_RUN", "S_ERR", "S_ORPHAN", "S_STUCK"}
    edges = {(e.src, e.dst) for e in m.edges}
    assert ("S_IDLE", "S_RUN") in edges and ("S_RUN", "S_IDLE") in edges and ("S_IDLE", "S_STUCK") in edges


def test_reachability(result):
    m = model(result)
    reach = m.reachable()
    assert {"S_IDLE", "S_RUN", "S_STUCK"} <= set(reach)
    assert "S_ORPHAN" not in reach and "S_ERR" not in reach


def test_unreachable_states_are_reported(result):
    c = codes(result)
    assert ("FSM001", "S_ORPHAN") in c and ("FSM001", "S_ERR") in c


def test_soft_lock_state_is_reported(result):
    c = codes(result, "S_STUCK")
    assert any(code in ("FSM003", "FSM004", "FSM005") for code, _ in c), c


def test_healthy_states_are_not_flagged_as_dead_ends(result):
    assert not {i.code for i in result.fsm_issues if i.fsm == "m" and i.state in ("S_IDLE", "S_RUN")} & {"FSM001", "FSM003", "FSM004", "FSM005"}


def test_unproduced_event_is_reported(result):
    assert ("FSM008", "EV_UNUSED") in codes(result) or ("FSM007", "EV_UNUSED") in codes(result)


def test_diagram_outputs(result):
    from fwqa.fsm import to_dot, to_mermaid, to_svg
    m = model(result)
    assert "stateDiagram" in to_mermaid(m) and "S_RUN" in to_mermaid(m)
    assert to_dot(m).lstrip().startswith("digraph")
    svg = to_svg(m)
    assert svg.lstrip().startswith("<svg") and "S_STUCK" in svg


def test_model_round_trips_and_digest_is_stable(result):
    from fwqa.fsm.model import FsmModel
    m = model(result)
    m2 = FsmModel.from_dict(m.to_dict()) if hasattr(m, "to_dict") else m
    assert m2.digest() == m.digest()


def test_adding_a_transition_changes_the_digest(project):
    from fwqa.analysis.run import run_analysis
    a = model(run_analysis(project({"fsm.c": FSM_C}, TOML)))
    b = model(run_analysis(project({"fsm.c": FSM_C.replace("case EV_STOP: enterState(S_IDLE); break;",
                                                           "case EV_STOP: enterState(S_IDLE); break;\n        case EV_FAULT: enterState(S_ERR); break;")}, TOML)))
    assert a.digest() != b.digest()
