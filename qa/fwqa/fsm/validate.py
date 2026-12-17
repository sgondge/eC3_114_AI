"""State-machine validation: structural defects and soft-lock analysis."""
from __future__ import annotations

import re
from collections import defaultdict

from ..models import FsmIssue
from ..sourceset import SourceSet
from .model import FsmModel


def _loc(model: FsmModel, state: str) -> tuple[str, int]:
    for e in model.edges:
        if e.dst == state and e.certainty == "definite":
            return e.file, e.line
    h = model.handlers.get(state)
    return (model.handler_file.get(state, ""), 0) if h else ("", 0)


def _flag_clearers(ss: SourceSet, flag: str) -> tuple[int, int]:
    """(# places that set the flag true, # places that clear it) across the target."""
    sets = clears = 0
    for sf in ss.c_files:
        for m in re.finditer(rf"(?<![\w.>]){re.escape(flag)}\s*=(?!=)\s*([^;,)]+)", sf.code):
            v = m.group(1).strip()
            if re.fullmatch(r"(?:0|false|FALSE|RESET|DISABLE)", v):
                clears += 1
            else:
                sets += 1
    return sets, clears


def validate(model: FsmModel, ss: SourceSet) -> list[FsmIssue]:
    issues: list[FsmIssue] = []
    add = issues.append
    n = model.name
    reach = model.reachable()
    reach_eff = model.reachable(effective=True) if model.events else reach
    adj = model.adjacency(strict=True)
    safe_from = model.can_reach(model.safe, strict=True)
    safe_from_lenient = model.can_reach(model.safe)
    producible = {e for e, p in model.producers.items() if p}
    has_dispatch = bool(model.handlers)

    for s in model.states:
        in_edges = [e for e in model.edges if e.dst == s]
        file, line = _loc(model, s)
        # --- unreachable / latent ---------------------------------------------------------------------
        if s != model.init and s not in reach:
            refs = ss.references(s)
            add(FsmIssue(n, "FSM001", "MEDIUM" if refs > 2 else "LOW", f"State {s} is never entered",
                         f"No transition to {s} exists in the extracted graph ({refs} identifier uses across the build, "
                         f"including the enum definition)." + (f" A handler ({model.handlers[s]}) exists for it: dead code." if s in model.handlers else ""),
                         state=s, file=file, line=line,
                         recommendation="Remove the state and its handler, or implement/restore the transition that enters it."))
        elif s != model.init and s in reach and s not in reach_eff:
            ev = sorted({e.event for e in in_edges if e.kind == "event"})
            add(FsmIssue(n, "FSM002", "MEDIUM", f"State {s} is only reachable through an event nothing produces",
                         f"{s} is entered solely on {', '.join(ev) or 'events'}, but no producer for that event exists "
                         f"(no `touchkey = EVENT_x` / handleEvent(EVENT_x) call site). The state is structurally reachable and "
                         f"effectively unreachable.", state=s, event=",".join(ev), file=file, line=line,
                         recommendation="Wire the event to its source (e.g. power-board error -> EVENT_READ_ERROR) or remove the state."))
        # --- dead end ------------------------------------------------------------------------------------
        if s in reach and has_dispatch and s not in model.handlers:
            outs = [e for e in model.edges if e.src == s and e.dst != s and e.certainty != "any"]
            latent = s not in reach_eff
            any_outs = sorted({f"{e.function}() {e.file}:{e.line}" for e in model.edges if e.src == s and e.dst != s and e.certainty == "any"})
            add(FsmIssue(n, "FSM003", "HIGH" if latent else "CRITICAL",
                         f"State {s} has no event handler and no state-owned exit" if not outs else f"State {s} has no event handler",
                         f"handleEvent() has no `case {s}:`, so every key press is silently dropped while in {s}"
                         + ("" if outs else (". The only ways out are call sites that do not test the state ("
                                            + "; ".join(any_outs[:3]) + ("; ..." if len(any_outs) > 3 else "")
                                            + "), i.e. shut-off/idle timers; if those do not fire, only a power cycle or watchdog reset recovers the stove"
                                            if any_outs else ". No function leaves it: once entered only a power cycle or watchdog reset recovers the stove"))
                         + (" (currently latent because the event that enters it is never produced)." if latent else "."),
                         state=s, file=model.dispatch_loc.rsplit(":", 1)[0], line=int(model.dispatch_loc.rsplit(":", 1)[1] or 0) if model.dispatch_loc else 0,
                         recommendation=f"Add a handler for {s} with at least an ON/OFF exit and a timeout back to a safe state."))
        elif s in reach and not model.adjacency().get(s) and not has_dispatch and s != model.safe:
            add(FsmIssue(n, "FSM003", "HIGH", f"State {s} is a dead end", f"No transition leaves {s}.", state=s, file=file, line=line,
                         recommendation="Add an exit path (timeout, error, reset) or document the state as terminal."))
        # --- soft lock: cannot get back to the safe state ---------------------------------------------------
        if s in reach and s not in safe_from and s != model.safe:
            if s not in safe_from_lenient:
                add(FsmIssue(n, "FSM004", "CRITICAL", f"State {s} cannot reach {model.safe}",
                             f"No path exists from {s} to the safe state {model.safe}: the machine can halt there permanently "
                             f"(soft lock).", state=s, file=file, line=line,
                             recommendation=f"Provide a user key and a timeout path from {s} to {model.safe}."))
            else:
                add(FsmIssue(n, "FSM005", "MEDIUM", f"State {s} has no exit of its own to {model.safe}",
                             f"The only way out of {s} is a call site that does not test the current state, so the exit is "
                             f"not owned by {s} and is easy to break.", state=s, file=file, line=line,
                             recommendation=f"Give {s} an explicit exit (key or timeout) to {model.safe}."))
        elif s in reach and s != model.safe and s not in model.can_reach(model.safe, effective=True, strict=True) and model.events:
            add(FsmIssue(n, "FSM016", "HIGH", f"State {s} has an exit to {model.safe} that depends on an unproducible event",
                         f"The only structural paths from {s} to {model.safe} use events that nothing generates.", state=s, file=file, line=line,
                         recommendation="Verify event producers for the exit path."))
        # --- single-exit states ---------------------------------------------------------------------------
        outs = {(e.event, e.dst) for e in model.edges if e.src == s and e.dst != s and e.certainty == "definite"}
        if s in reach and s in model.handlers and s != model.safe and len({e for e, _ in outs}) == 1 and not any(
                e.kind == "async" and e.src == s for e in model.edges):
            add(FsmIssue(n, "FSM006", "INFO", f"State {s} has a single exit event",
                         f"{s} is left only on {next(iter(outs))[0]} and has no timeout. If that touch key fails, the user is stuck "
                         f"in {s} until the idle shut-off (if any) or a power cycle.", state=s, event=next(iter(outs))[0], file=file, line=line,
                         recommendation="Confirm a timeout or an ON/OFF override exists; add a test that holds the state for the maximum idle time."))

    # --- events ---------------------------------------------------------------------------------------------
    handled_any = {e for ev in model.handled.values() for e in ev}
    for ev in model.events:
        if ev in ("EVENT_INVALID",):
            continue
        if not model.producers.get(ev) and ev in handled_any:
            states = [s for s, h in model.handled.items() if ev in h]
            add(FsmIssue(n, "FSM007", "MEDIUM", f"{ev} is handled but never produced",
                         f"{ev} has a `case` in {', '.join(states)} but no producer: the branch is dead code and anything that depends on it "
                         f"(e.g. entering an error state) never happens.", event=ev, state=",".join(states),
                         recommendation="Connect the producer or delete the dead branch."))
        elif not model.producers.get(ev) and ev not in handled_any:
            add(FsmIssue(n, "FSM008", "LOW", f"{ev} is neither produced nor handled", f"{ev} appears only in the enum and the input map.", event=ev,
                         recommendation="Remove the enumerator to keep the code <-> value table small."))
        elif model.producers.get(ev) and ev not in handled_any and ev not in ("EVENT_INVALID",):
            add(FsmIssue(n, "FSM009", "LOW", f"{ev} is produced but no state handles it",
                         f"{ev} is generated ({model.producers[ev][0]}) but no state has a `case` for it: always ignored.", event=ev,
                         recommendation="Handle it or stop producing it."))
    # --- unhandled events per state (informational; default: drop) -------------------------------------------
    for s, h in model.handled.items():
        if s in reach_eff:
            if not model.has_default.get(s) and not h:
                add(FsmIssue(n, "FSM010", "MEDIUM", f"Handler for {s} handles no events",
                             f"{model.handlers.get(s)}() contains no `case EVENT_*` label.", state=s,
                             recommendation="Review: the state can only be left by async functions."))
    # --- event code table drift --------------------------------------------------------------------------------
    for code, ev in sorted(model.event_codes.items()):
        val = model.event_values.get(ev)
        if val is not None and val != code:
            add(FsmIssue(n, "FSM011", "HIGH", f"Input code {code} maps to {ev} whose enum value is {val}",
                         f"Producers assign `touchkey = {ev}` (value {val}) but the input table decodes {code} as {ev}: the table and "
                         f"the enum have drifted, so key presses map to the wrong event.", event=ev,
                         recommendation="Keep enum values and the input table in sync (static assert) or index by enum."))
    mapped = set(model.event_codes.values())
    for ev, val in model.event_values.items():
        if ev != "EVENT_INVALID" and ev not in mapped and model.producers.get(ev):
            add(FsmIssue(n, "FSM012", "HIGH", f"{ev} is produced but not decodable",
                         f"{ev} (value {val}) is written to the key queue but getEventFromInput() has no case for it, so it becomes "
                         f"EVENT_INVALID and is dropped.", event=ev, recommendation="Add the missing case."))
    # --- state name table -----------------------------------------------------------------------------------------
    if model.state_name_missing:
        add(FsmIssue(n, "FSM013", "LOW", "State name table does not match the enum",
                     f"The name table is missing or mis-ordered for {', '.join(model.state_name_missing)}; the table is indexed by enum "
                     f"value, so logs would show a wrong name or '?'.",
                     recommendation="Add the missing names so field logs are readable."))
    # --- blocking guards ----------------------------------------------------------------------------------------------
    for g in model.guards:
        if g["kind"] == "blocking-guard":
            sets, clears = _flag_clearers(ss, g["flag"])
            if sets and not clears:
                add(FsmIssue(n, "FSM014", "CRITICAL", f"Transition guard flag {g['flag']} is never cleared",
                             f"{g['function']}() silently refuses transitions while `{g['cond']}`, and `{g['flag']}` is set but never cleared.",
                             file=g["file"], line=g["line"], recommendation="Clear the flag on every completion/failure/timeout path."))
            else:
                add(FsmIssue(n, "FSM015", "INFO", f"Transition guard on {g['flag']} (set at {sets} site(s), cleared at {clears})",
                             f"{g['function']}() drops a transition while `{g['cond']}`. If `{g['flag']}` stays set the state machine cannot "
                             f"leave the current state. Verify every set has a bounded clear.", file=g["file"], line=g["line"],
                             recommendation="Add a test that starts the guarded activity and aborts it (power cut, timeout) and checks the guard clears."))
    issues.sort(key=lambda i: (-["INFO", "LOW", "MEDIUM", "HIGH", "CRITICAL"].index(i.severity), i.code, i.state))
    return issues
