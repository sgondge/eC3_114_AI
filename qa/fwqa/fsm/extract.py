"""Extract a state machine (states, events, transitions, handlers) from C source.

Supported coding styles (both occur in the eCook3 firmware):
  * dispatcher style  - handleEvent(): switch (currentState) { case S: handler(event); }  and per-state
                        handlers with `switch (event) { case EVENT_X: ... enterState(S2); }`
  * assignment style  - a transition function (enterConnState) and/or direct `stateVar = X;` assignments

Transitions outside a state handler (timers, background tasks) are attributed to the states named in a
`stateVar == S` guard inside the enclosing function; without a guard they are attributed to every state and marked
'inferred'.
"""
from __future__ import annotations

import re
from typing import Iterable

from ..clex import Function, SourceFile, match_brace, split_args
from ..config import Config
from ..sourceset import SourceSet
from .model import Edge, FsmModel


def _switch_blocks(body: str, var_regex: str) -> list[tuple[int, int]]:
    """(start, end) offsets of `switch (<var>) { ... }` blocks in body."""
    out = []
    for m in re.finditer(rf"\bswitch\s*\(\s*(?:{var_regex})\s*\)\s*\{{", body):
        o = m.end() - 1
        out.append((o, match_brace(body, o)))
    return out


def _case_labels(body: str, prefix_re: str) -> list[tuple[int, str]]:
    return [(m.start(), m.group(1)) for m in re.finditer(rf"\bcase\s+({prefix_re}\w*)\s*:", body)]


def _event_for_site(body: str, pos: int, events: set[str], blocks: list[tuple[int, int]]) -> str:
    """Nearest `case EVENT_X:` label before pos inside an enclosing switch(event) block."""
    best_label, best_pos = "", -1
    for bs, be in blocks:
        if not (bs < pos < be):
            continue
        for m in re.finditer(r"\bcase\s+(\w+)\s*:", body[bs:be]):
            p = bs + m.start()
            if p < pos and p > best_pos and m.group(1) in events:
                best_label, best_pos = m.group(1), p
    return best_label


def _state_guards(body: str, pos: int, state_var: str, states: set[str]) -> set[str]:
    """States that provably hold at `pos`: enclosing `if (stateVar == S ...) {}` blocks, a `cond ? (...)` ternary
    in the same statement, an enclosing `case S:` of switch(stateVar), or an earlier `if (stateVar != S) return;`."""
    out: set[str] = set()
    eq = re.compile(rf"\b{re.escape(state_var)}\s*==\s*(\w+)")
    ne = re.compile(rf"\b{re.escape(state_var)}\s*!=\s*(\w+)")
    for m in re.finditer(r"\bif\s*\(", body[:pos]):
        close = match_brace(body, m.end() - 1, "(", ")")
        j = close + 1
        while j < len(body) and body[j].isspace():
            j += 1
        cond = body[m.end(): close]
        if j < len(body) and body[j] == "{":
            end = match_brace(body, j)
            if j < pos < end:
                # positive guards only: `==` that is not under a `||` or negation
                if "||" not in cond:
                    out |= {g for g in eq.findall(cond) if g in states}
        elif close < pos:
            # unbraced if: `if (stateVar != S) return;` early exit makes S hold afterwards
            stmt_end = body.find(";", close)
            if stmt_end >= 0 and stmt_end < pos and re.match(r"\s*return\b", body[close + 1: stmt_end + 1]):
                out |= {g for g in ne.findall(cond) if g in states} if "||" not in cond and "&&" not in cond else set()
    stmt_start = max(body.rfind(";", 0, pos), body.rfind("{", 0, pos), body.rfind("}", 0, pos)) + 1
    prefix = body[stmt_start:pos]
    for m in re.finditer(r"\(([^()]*)\)\s*\?", prefix):
        out |= {g for g in eq.findall(m.group(1)) if g in states}
    for sw in re.finditer(rf"\bswitch\s*\(\s*{re.escape(state_var)}\s*\)\s*\{{", body[:pos]):
        o = sw.end() - 1
        e = match_brace(body, o)
        if o < pos < e:
            labs = [m for m in re.finditer(r"\bcase\s+(\w+)\s*:", body[o:pos]) if m.group(1) in states]
            if labs:
                out.add(labs[-1].group(1))
    return out


def _dests(arg: str, states: set[str], prev_vars: set[str]) -> list[tuple[str, str]]:
    """(dest, note) list for a transition argument expression."""
    a = arg.strip()
    ids = [t for t in re.findall(r"[A-Za-z_]\w*", a) if t in states]
    if re.fullmatch(r"[A-Za-z_]\w*", a):
        if a in states:
            return [(a, "")]
        if a in prev_vars:
            return [("<previous>", "")]
        return [("<dynamic>", a)]
    if ids:
        # ternary / expression selecting between enumerators
        return [(i, "conditional") for i in dict.fromkeys(ids)]
    return [("<dynamic>", a)]


def extract_fsm(cfg: Config, ss: SourceSet, spec: dict) -> FsmModel | None:
    enums = ss.enums
    se = spec["state_enum"]
    if se not in enums:
        return None
    members = enums[se]
    states = list(members)
    state_set = set(states)
    ev_enum = spec.get("event_enum")
    events = list(enums.get(ev_enum, {})) if ev_enum else []
    ev_set = set(events)
    state_var = spec["state_var"]
    trans_funcs: list[str] = spec.get("transition_funcs", [])
    prev_vars = set(spec.get("previous_vars", []))
    use_assign = bool(spec.get("assign", False))

    model = FsmModel(
        name=spec["name"], description=spec.get("description", ""), state_enum=se, states=states, values=members,
        init=spec["init_state"], safe=spec.get("safe_state", spec["init_state"]), events=events,
        event_values=dict(enums.get(ev_enum, {})) if ev_enum else {})

    # ---- dispatcher -> per-state handler ------------------------------------------------------------
    handler_fns: dict[str, Function] = {}
    disp = spec.get("dispatch_func")
    if disp and ss.find_function(disp):
        dfn = ss.find_function(disp)
        dsf = ss.files[dfn.file]
        dbody = dsf.body(dfn)
        model.dispatch_loc = f"{dfn.file}:{dfn.line}"
        for sw_s, sw_e in _switch_blocks(dbody, re.escape(state_var)):
            for lm in re.finditer(r"\bcase\s+(\w+)\s*:\s*([A-Za-z_]\w*)\s*\(", dbody[sw_s:sw_e]):
                st, h = lm.group(1), lm.group(2)
                if st in state_set and ss.find_function(h):
                    model.handlers[st] = h
                    handler_fns[st] = ss.find_function(h)
                    model.handler_file[st] = ss.find_function(h).file
    for st, fn in handler_fns.items():
        sf = ss.files[fn.file]
        body = sf.body(fn)
        blocks = _switch_blocks(body, r"\w+")                       # switch(event) or any switch on the handler arg
        ev_param = fn.params[0].name if fn.params else "event"
        eblocks = _switch_blocks(body, re.escape(ev_param))
        labels = set()
        for bs, be in eblocks:
            labels |= {m.group(1) for m in re.finditer(r"\bcase\s+(\w+)\s*:", body[bs:be]) if m.group(1) in ev_set}
        model.handled[st] = sorted(labels, key=lambda e: model.event_values.get(e, 0))
        model.has_default[st] = any(re.search(r"\bdefault\s*:", body[bs:be]) for bs, be in eblocks)

    # ---- transition sites ---------------------------------------------------------------------------
    handler_of_fn = {fn.name: st for st, fn in handler_fns.items()}
    edges: list[Edge] = []
    sites = 0
    for sf in ss.c_files:
        for fn in sf.functions:
            if fn.name in trans_funcs:
                continue
            body = sf.body(fn)
            off = sf.body_offset(fn)
            site_list: list[tuple[int, str]] = []
            for tf in trans_funcs:
                for m in re.finditer(rf"\b{re.escape(tf)}\s*\(", body):
                    close = match_brace(body, m.end() - 1, "(", ")")
                    site_list.append((m.start(), body[m.end(): close]))
            if use_assign:
                for m in re.finditer(rf"(?<![\w.>]){re.escape(state_var)}\s*=(?!=)\s*([^;]+);", body):
                    site_list.append((m.start(), m.group(1)))
            if not site_list:
                continue
            cur_handler = handler_of_fn.get(fn.name)
            eparam = fn.params[0].name if fn.params else "event"
            blocks = _switch_blocks(body, re.escape(eparam)) if cur_handler else []
            for pos, arg in site_list:
                sites += 1
                line = sf.line_of(off + pos)
                guards = _state_guards(body, pos, state_var, state_set) if not cur_handler else set()
                for dst, note in _dests(arg, state_set, prev_vars):
                    if dst == "<dynamic>":
                        edges.append(Edge("*", dst, "(async)", "async", "any", fn.file, line, fn.name, f"dynamic target `{note}`"))
                        continue
                    if cur_handler:
                        ev = _event_for_site(body, pos, ev_set, blocks) or "(any)"
                        kind = "return" if dst == "<previous>" else "event"
                        edges.append(Edge(cur_handler, dst, ev, kind, "definite", fn.file, line, fn.name, note))
                    elif guards:
                        for g in sorted(guards):
                            kind = "return" if dst == "<previous>" else "async"
                            edges.append(Edge(g, dst, "(async)", kind, "guarded", fn.file, line, fn.name, note or "inside a state test"))
                    else:
                        edges.append(Edge("*", dst, "(async)", "return" if dst == "<previous>" else "async", "any", fn.file, line, fn.name,
                                          note or "no state guard around the call"))
    # transitions performed inside the transition function itself: `case NEW: ... stateVar = OTHER` (bounce)
    for tf in trans_funcs:
        fn = ss.find_function(tf)
        if not fn:
            continue
        sf = ss.files[fn.file]
        body, off = sf.body(fn), sf.body_offset(fn)
        pname = fn.params[0].name if fn.params else ""
        for sw_s, sw_e in _switch_blocks(body, re.escape(pname)) if pname else []:
            block = body[sw_s:sw_e]
            for m in re.finditer(rf"(?<![\w.>]){re.escape(state_var)}\s*=(?!=)\s*([^;]+);", block):
                lab = [(p, n) for p, n in _case_labels(block, r"[A-Z_]") if p < m.start() and n in state_set]
                if not lab:
                    continue
                src = lab[-1][1]
                for dst, note in _dests(m.group(1), state_set, prev_vars):
                    if dst in state_set and dst != src:
                        edges.append(Edge(src, dst, "(async)", "bounce", "guarded", fn.file, sf.line_of(off + sw_s + m.start()), fn.name,
                                          "redirect inside the transition function"))
    model.transition_sites = sites

    # ---- expand '<previous>' and '*' ----------------------------------------------------------------
    concrete = [e for e in edges if e.dst in state_set and e.src in state_set]
    preds: dict[str, set[str]] = {}
    for e in concrete:
        preds.setdefault(e.dst, set()).add(e.src)
    # `previousState` can only hold a state that was really entered: restrict to predecessors reachable without
    # return edges, otherwise a handler for a never-entered state (PAYGO) makes itself reachable via the expansion.
    base_adj: dict[str, set[str]] = {}
    for e in concrete:
        if e.kind != "return":
            base_adj.setdefault(e.src, set()).add(e.dst)
        elif e.certainty == "any":
            pass
    for e in edges:
        if e.src == "*" and e.dst in state_set and e.kind != "return":
            for s in states:
                base_adj.setdefault(s, set()).add(e.dst)
    base_reach, _q = {model.init}, [model.init]
    while _q:
        cur = _q.pop()
        for nx in base_adj.get(cur, ()):
            if nx not in base_reach:
                base_reach.add(nx)
                _q.append(nx)
    final: list[Edge] = list(concrete)
    for e in edges:
        if e in concrete:
            continue
        if e.dst == "<previous>":
            srcs = [e.src] if e.src in state_set else states
            for s in srcs:
                for p in sorted(preds.get(s, ())):
                    if p not in base_reach or s not in base_reach:
                        continue
                    final.append(Edge(s, p, e.event, "return", "guarded" if e.src in state_set else "any", e.file, e.line, e.function,
                                      "returns to previousState (any state that can enter it)"))
        elif e.dst in state_set and e.src == "*":
            for s in states:
                if s != e.dst:
                    final.append(Edge(s, e.dst, e.event, e.kind, "any", e.file, e.line, e.function, e.note))
        elif e.dst == "<dynamic>":
            model.guards.append({"kind": "dynamic-target", "function": e.function, "file": e.file, "line": e.line, "note": e.note})
    seen_keys: set[tuple] = set()
    model.edges = []
    for e in final:
        k = (e.src, e.dst, e.event, e.kind, e.line, e.function)
        if k not in seen_keys:
            seen_keys.add(k)
            model.edges.append(e)

    # ---- event producers / input code table ----------------------------------------------------------
    patterns = spec.get("event_producer_regex") or cfg.get("fsm_defaults.event_producer_regex", [])
    if events:
        prod: dict[str, list[str]] = {e: [] for e in events}
        for sf in ss.c_files:
            for pat in patterns:
                for m in re.finditer(pat, sf.code):
                    ev = m.group(1)
                    if ev in prod:
                        prod[ev].append(f"{sf.rel}:{sf.line_of(m.start())}")
        model.producers = prod
        mf = spec.get("event_map_func")
        if mf and ss.find_function(mf):
            fn = ss.find_function(mf)
            sf = ss.files[fn.file]
            for m in re.finditer(r"\bcase\s+(\d+)\s*:\s*return\s+(\w+)\s*;", sf.body(fn)):
                model.event_codes[int(m.group(1))] = m.group(2)

    # ---- state name table coverage ----------------------------------------------------------------------
    nf = spec.get("state_name_func")
    if nf and ss.find_function(nf):
        fn = ss.find_function(nf)
        for _hop in range(3):                                   # follow `return otherNameFunc(x);` delegation
            sf = ss.files[fn.file]
            raw = sf.raw[fn.body_start: fn.body_end]            # strings are blanked in .code, so read the raw text
            d = re.fullmatch(r"\s*\{?\s*return\s+(\w+)\s*\(.*\)\s*;\s*", raw, flags=re.S)
            nxt = ss.find_function(d.group(1)) if d else None
            if nxt is None:
                break
            fn = nxt
        sf = ss.files[fn.file]
        raw = sf.raw[fn.body_start: fn.body_end]
        mt = re.search(r"\[\s*\w*\s*\]\s*=\s*\{([^}]*)\}", raw, flags=re.S)
        if mt:
            names = re.findall(r'"([^"]*)"', mt.group(1))
            model.state_names = names
            prefix = re.match(r"^[A-Z]+_", states[0]).group(0) if states and re.match(r"^[A-Z]+_", states[0]) else ""

            def norm(x: str) -> str:
                return x[len(prefix):] if prefix and x.startswith(prefix) else x
            model.state_name_missing = [s for i, s in enumerate(states)
                                        if i >= len(names) or names[i].upper() != norm(s).upper()]
        else:
            model.state_name_missing = [s for s in states if not re.search(rf"\b{re.escape(s)}\b", raw)]

    # ---- transition guards that can block forever -------------------------------------------------------------
    for tf in trans_funcs:
        fn = ss.find_function(tf)
        if not fn:
            continue
        sf = ss.files[fn.file]
        body = sf.body(fn)
        for m in re.finditer(r"\bif\s*\(([^{;]*)\)\s*\{[^{}]*\breturn\b", body):
            cond = m.group(1)
            for v in {t for t in re.findall(r"[A-Za-z_]\w*", cond) if t in ss.variables and t != state_var}:
                model.guards.append({"kind": "blocking-guard", "function": tf, "file": fn.file,
                                     "line": sf.line_of(sf.body_offset(fn) + m.start()), "flag": v, "cond": re.sub(r"\s+", " ", cond).strip()})
    model.source_files = sorted({e.file for e in model.edges} | set(model.handler_file.values()))
    return model


def extract_all(cfg: Config, ss_by_target: dict[str, SourceSet]) -> list[FsmModel]:
    out = []
    for spec in cfg.get("fsm", []):
        ss = ss_by_target.get(spec.get("target", "AP"))
        if not ss:
            continue
        m = extract_fsm(cfg, ss, spec)
        if m is None:
            if not spec.get("optional"):
                import logging
                logging.getLogger("fwqa.fsm").warning("state enum %s not found for FSM %s", spec["state_enum"], spec["name"])
            continue
        out.append(m)
    return out
