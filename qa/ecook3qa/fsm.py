"""State machine validator: extract the eCook3 FSM from source, check it, draw it.

Model (configured in ecook3qa.json "fsm"):
  * states/events: the typedef enums in FSM.h
  * dispatch: handleEvent() switches on currentState and calls one handler per state
  * transitions: enterState(X) inside a handler's `case EVENT_...:` (directly or via helpers, depth 3);
    enterState() called from anywhere else is an "any-state" exit triggered by that function (shut-off, mains loss)
  * events raised: touch keys raise event N for tkeyN when KEYn_EN = 1; any other EVENT_* use outside case labels
"""
from __future__ import annotations

import re
from collections import defaultdict
from dataclasses import dataclass, field

from . import csrc
from .rules import Graph

ANY = "*"
PREVIOUS = "previousState"


@dataclass
class Transition:
    src: str
    dst: str
    events: tuple
    via: str = ""            # helper function or global trigger
    file: str = ""
    line: int = 0


@dataclass
class FsmModel:
    states: list
    events: list
    initial: str
    handlers: dict                                     # state -> handler function
    handled: dict = field(default_factory=dict)        # state -> set(events with any code)
    transitions: list = field(default_factory=list)
    raisable: dict = field(default_factory=dict)       # event -> reason
    blocked_keys: dict = field(default_factory=dict)   # event -> "KEYnn disabled"
    issues: list = field(default_factory=list)


def _touch_enabled(cfg, n):
    conf = cfg.fw_root / cfg.raw["fsm"]["key_events_from_touch"]["touch_conf"]
    if not conf.exists():
        return True
    m = re.search(r"#define\s+KEY%02d_EN\s+(\d+)" % n, conf.read_text(errors="replace"))
    return bool(int(m.group(1))) if m else True


def extract(cfg) -> FsmModel:
    f = cfg.raw["fsm"]
    root = cfg.fw_root
    header = (root / f["header"]).read_text(errors="replace")
    states = [n for n, _ in csrc.enum_members(header, f["state_enum"])]
    events_v = csrc.enum_members(header, f["event_enum"])
    events = [n for n, _ in events_v]
    sources = csrc.firmware_sources(cfg)
    g = Graph(sources)
    tfn, var = f["transition_function"], f["state_var"]
    model = FsmModel(states=states, events=events, initial=f["initial_state"], handlers={})

    # -- dispatch table
    disp = g.defs.get(f["dispatch_function"])
    if disp:
        sf, fn = disp
        body = sf.body(fn)
        for m in re.finditer(r"case\s+(STATE_\w+)\s*:\s*([A-Za-z_]\w*)\s*\(", body):
            model.handlers[m.group(1)] = m.group(2)

    # -- which functions (transitively) call enterState, and with what
    direct = defaultdict(list)                          # fn -> [(target, sf, line)]
    for sf in sources:
        for fn in sf.functions:
            for m in re.finditer(re.escape(tfn) + r"\s*\(\s*(\w+)\s*\)", sf.body(fn)):
                if fn.name != tfn:
                    direct[fn.name].append((m.group(1), sf, sf.line_of(fn.body_start + m.start())))

    def targets_via(name, depth=3, seen=None):
        seen = seen or set()
        if name in seen or depth < 0:
            return []
        seen.add(name)
        res = [(t, name, s, l) for t, s, l in direct.get(name, [])]
        for c in g.calls.get(name, ()):
            if c in g.defs and c not in model.handlers.values():
                res += targets_via(c, depth - 1, seen)
        return res

    handler_fns = set(model.handlers.values())
    # -- per handler: event labels -> transitions
    for state, hname in model.handlers.items():
        if hname not in g.defs:
            continue
        sf, fn = g.defs[hname]
        body = sf.body(fn)
        handled = set()
        tokens = re.finditer(r"case\s+(\w+)\s*:|default\s*:|" + re.escape(tfn) + r"\s*\(\s*(\w+)\s*\)|\b([A-Za-z_]\w*)\s*\(|;", body)
        labels, stmt = [], True
        for t in tokens:
            if t.group(1) is not None:
                if t.group(1) in events:
                    if stmt:
                        labels = []
                    labels.append(t.group(1)); stmt = False
                    handled.add(t.group(1))
                continue
            if t.group(0).startswith("default"):
                if stmt:
                    labels = []
                labels.append("default"); stmt = False
                continue
            stmt = True
            line = sf.line_of(fn.body_start + t.start())
            evs = tuple(labels) if labels else ("(any event)",)
            if t.group(2):
                model.transitions.append(Transition(state, t.group(2), evs, "", sf.rel, line))
            elif t.group(3) and t.group(3) in g.defs and t.group(3) != tfn and t.group(3) not in handler_fns:
                for tgt, via, s2, l2 in targets_via(t.group(3)):
                    model.transitions.append(Transition(state, tgt, evs, via, s2.rel, l2))
        model.handled[state] = handled

    # -- any-state exits: enterState from functions not reachable from a handler
    reach = set()
    stack = list(handler_fns)
    while stack:
        n = stack.pop()
        if n in reach:
            continue
        reach.add(n)
        stack += [c for c in g.calls.get(n, ()) if c in g.defs]
    for name, lst in direct.items():
        if name in reach or name == f["dispatch_function"]:
            continue
        for tgt, sf, line in lst:
            model.transitions.append(Transition(ANY, tgt, (), name, sf.rel, line))

    # -- raisable events
    kf = f.get("key_events_from_touch")
    for name, val in events_v:
        if kf and kf["first_event_value"] <= val <= kf["last_event_value"]:
            if _touch_enabled(cfg, val):
                model.raisable[name] = f"touch key {val}"
            else:
                model.blocked_keys[name] = f"KEY{val:02d}_EN = 0"
    imap = g.defs.get(f.get("input_map_function", ""))
    for sf in sources:
        txt = sf.clean
        for m in re.finditer(r"\b(EVENT_\w+)\b", txt):
            if m.group(1) not in events or m.group(1) in model.raisable:
                continue
            before = txt[max(0, m.start() - 8):m.start()]
            if re.search(r"case\s*$", before) or sf.rel.endswith(".h"):
                continue
            if imap and imap[0] is sf and imap[1].body_start <= m.start() <= imap[1].body_end:
                continue                       # the input-code -> event map is a translation, not a source
            model.raisable[m.group(1)] = f"{sf.rel}:{sf.line_of(m.start())}"
    return model


def _resolve(model):
    """Expand previousState into the states that can enter each state; return edges {(src,dst): [events]}."""
    preds = defaultdict(set)
    for t in model.transitions:
        if t.dst != PREVIOUS and t.src != ANY:
            preds[t.dst].add(t.src)
    edges = defaultdict(set)
    for t in model.transitions:
        dsts = sorted(preds[t.src]) if t.dst == PREVIOUS else [t.dst]
        for d in dsts:
            if d in model.states:
                edges[(t.src, d)].update(t.events or (f"via {t.via}()",))
    return edges


def validate(cfg, model: FsmModel) -> list:
    f = cfg.raw["fsm"]
    issues = []
    edges = _resolve(model)
    def add(kind, sev, state, event, msg):
        issues.append({"kind": kind, "severity": sev, "state": state, "event": event, "message": msg})

    def usable(evs):
        """An edge can fire if one of its events can be raised (global exits and catch-all cases always can)."""
        return any(e in model.raisable or e in ("default", "(any event)") or e.startswith("via ") for e in evs)
    live = {k: v for k, v in edges.items() if usable(v)}
    entered = {d for (_, d) in live} | {model.initial}
    any_exits = {d for (s, d) in live if s == ANY}
    # reachability from the initial state (handler transitions + any-state exits) over edges that can fire
    reach, stack = set(), [model.initial]
    while stack:
        s = stack.pop()
        if s in reach:
            continue
        reach.add(s)
        stack += [d for (a, d) in live if a in (s, ANY)]

    for s in model.states:
        if s not in entered:
            dead_in = sorted({e for (a, d), evs in edges.items() if d == s for e in evs})
            add("unreachable-state", "medium", s, "", f"{s} is never entered" +
                (f": its only entries use events nothing raises ({', '.join(dead_in)})" if dead_in else " by any transition") +
                " (dead state; its handling is dead code)")
        elif s not in model.handlers:
            add("no-handler", "high", s, "", f"{s} can be entered but {f['dispatch_function']}() has no case for it: every event is ignored "
                "there; only any-state exits ({}) can leave it".format(", ".join(sorted(any_exits)) or "none"))
        outs = {d for (a, d) in live if a == s and d != s}
        if s in reach and not outs:
            sev = "critical" if not any_exits else "high"
            add("dead-end", sev, s, "", f"{s} has no transition out through its own handler" +
                (f"; only global exits to {', '.join(sorted(any_exits))}" if any_exits else ": the stove halts permanently"))
        if s in reach and s != f.get("off_state") and s not in f.get("child_lock_states", []):
            # can the user switch off from s by key, possibly through intermediate states?
            seen, st = set(), [s]
            ok = False
            while st and not ok:
                cur = st.pop()
                if cur in seen:
                    continue
                seen.add(cur)
                for (a, d), evs in live.items():
                    if a == cur and d == f.get("off_state") and (f.get("off_event") in evs or "default" in evs):
                        ok = True
                    elif a == cur and d not in seen and any(e in model.raisable for e in evs):
                        st.append(d)
            if not ok:
                add("no-user-off-path", "high", s, f.get("off_event", ""), f"From {s} the user cannot reach {f.get('off_state')} with {f.get('off_event')}")

    handled_any = set().union(*model.handled.values()) if model.handled else set()
    for e in model.events:
        if e in model.blocked_keys:
            states = sorted(s for s, h in model.handled.items() if e in h)
            add("event-key-disabled", "high", "", e, f"{e} can only come from a touch key that is disabled ({model.blocked_keys[e]}); "
                f"its handling in {', '.join(states) or 'no state'} is unreachable")
        elif e in handled_any and e not in model.raisable:
            states = sorted(s for s, h in model.handled.items() if e in h)
            add("event-never-raised", "medium", "", e, f"{e} is handled in {', '.join(states)} but nothing raises it (dead handler / missing source)")
        elif e in model.raisable and e not in handled_any and e != "EVENT_INVALID":
            add("event-unhandled", "low", "", e, f"{e} is raised ({model.raisable[e]}) but no state handles it")
    prev = [t for t in model.transitions if t.dst == PREVIOUS]
    if prev:
        loops = sorted({t.src for t in prev})
        add("previous-state", "info", ",".join(loops), "", f"{', '.join(loops)} return to previousState; a chain of such states can return "
            "to a state whose entry conditions no longer hold (check LOCK/SYNC/PAYGO combinations)")
    model.issues = issues
    return issues


def mermaid(model) -> str:
    edges = _resolve(model)
    short = lambda s: s.replace("STATE_", "")
    ev = lambda e: e.replace("EVENT_", "").replace("_KEY", "").replace("KEY_PRESS_", "K")
    lines = ["stateDiagram-v2", f"    [*] --> {short(model.initial)}"]
    for (a, d), evs in sorted(edges.items()):
        label = ", ".join(sorted(ev(e) for e in evs))
        if len(label) > 60:
            label = label[:57] + "..."
        src = "ANY" if a == ANY else short(a)
        lines.append(f"    {src} --> {short(d)} : {label}")
    for i in model.issues:
        if i["kind"] in ("unreachable-state", "no-handler"):
            lines.append(f"    note right of {short(i['state'])} : {i['kind']}")
    return "\n".join(lines)


def dot(model) -> str:
    edges = _resolve(model)
    bad = {i["state"] for i in model.issues if i["kind"] in ("unreachable-state", "no-handler", "dead-end")}
    out = ["digraph ecook3_fsm {", "  rankdir=LR; node [shape=box, style=rounded];", f'  start [shape=point]; start -> "{model.initial}";']
    for s in model.states:
        out.append(f'  "{s}"' + (' [color=red, fontcolor=red]' if s in bad else ""))
    out.append('  "*" [label="any state", shape=ellipse, style=dashed];')
    for (a, d), evs in sorted(edges.items()):
        lab = "\\n".join(sorted(e.replace("EVENT_", "") for e in evs))[:120]
        out.append(f'  "{a}" -> "{d}" [label="{lab}"' + (", style=dashed" if a == ANY else "") + "];")
    out.append("}")
    return "\n".join(out)


def matrix(model) -> list:
    """Rows: state; columns: event -> 'T:DEST' (transition), 'H' (handled), '' (ignored)."""
    rows = []
    for s in model.states:
        row = {"state": s}
        for e in model.events:
            dsts = sorted({t.dst.replace("STATE_", "") for t in model.transitions if t.src == s and e in t.events})
            row[e] = ("->" + "/".join(dsts)) if dsts else ("H" if e in model.handled.get(s, set()) else "")
        rows.append(row)
    return rows
