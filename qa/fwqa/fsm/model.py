"""State-machine model extracted from C source."""
from __future__ import annotations

from dataclasses import asdict, dataclass, field
from typing import Any


@dataclass
class Edge:
    src: str
    dst: str
    event: str                      # EVENT_x, '(async)' for timer/function driven, '(any)' when not under a case
    kind: str                       # event | async | return | bounce
    certainty: str                  # definite (handler case) | guarded (inside a state test) | any (no state test around the call)
    file: str
    line: int
    function: str
    note: str = ""

    def key(self) -> str:
        return f"{self.src}|{self.event}|{self.dst}"

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)


@dataclass
class FsmModel:
    name: str
    description: str
    state_enum: str
    states: list[str]
    values: dict[str, int]
    init: str
    safe: str
    events: list[str] = field(default_factory=list)
    event_values: dict[str, int] = field(default_factory=dict)
    edges: list[Edge] = field(default_factory=list)
    handlers: dict[str, str] = field(default_factory=dict)              # state -> handler function
    handler_file: dict[str, str] = field(default_factory=dict)
    handled: dict[str, list[str]] = field(default_factory=dict)         # state -> events with a `case`
    has_default: dict[str, bool] = field(default_factory=dict)
    producers: dict[str, list[str]] = field(default_factory=dict)       # event -> producer sites
    event_codes: dict[int, str] = field(default_factory=dict)           # input code -> event (event_map_func)
    guards: list[dict[str, Any]] = field(default_factory=list)          # flags that can block a transition
    state_name_missing: list[str] = field(default_factory=list)
    state_names: list[str] = field(default_factory=list)
    transition_sites: int = 0
    source_files: list[str] = field(default_factory=list)
    dispatch_loc: str = ""

    def edges_from(self, s: str, *, effective: bool = False, producible: set[str] | None = None) -> list[Edge]:
        out = []
        for e in self.edges:
            if e.src != s or e.dst == s:
                continue
            if effective and producible is not None and e.kind == "event" and e.event not in producible:
                continue
            out.append(e)
        return out

    def adjacency(self, *, effective: bool = False, strict: bool = False) -> dict[str, set[str]]:
        """effective: drop edges that need an event nothing produces.
        strict: drop `any`-state edges (call sites with no state test), i.e. keep only exits the source state owns.
        Reachability ("can this state be entered at all") uses the lenient view; soft-lock analysis uses strict."""
        prod = {ev for ev, p in self.producers.items() if p} if effective else None
        adj: dict[str, set[str]] = {s: set() for s in self.states}
        for e in self.edges:
            if e.src == e.dst or e.src not in adj:
                continue
            if strict and e.certainty == "any":
                continue
            if effective and e.kind == "event" and self.events and e.event not in (prod or set()):
                continue
            adj[e.src].add(e.dst)
        return adj

    def reachable(self, *, effective: bool = False, strict: bool = False) -> set[str]:
        adj = self.adjacency(effective=effective, strict=strict)
        seen, q = {self.init}, [self.init]
        while q:
            cur = q.pop()
            for nxt in adj.get(cur, ()):
                if nxt not in seen:
                    seen.add(nxt)
                    q.append(nxt)
        return seen

    def can_reach(self, target: str, *, effective: bool = False, strict: bool = False) -> set[str]:
        """States from which `target` is reachable."""
        adj = self.adjacency(effective=effective, strict=strict)
        rev: dict[str, set[str]] = {s: set() for s in self.states}
        for a, bs in adj.items():
            for b in bs:
                rev.setdefault(b, set()).add(a)
        seen, q = {target}, [target]
        while q:
            cur = q.pop()
            for p in rev.get(cur, ()):
                if p not in seen:
                    seen.add(p)
                    q.append(p)
        return seen

    def to_dict(self) -> dict[str, Any]:
        d = asdict(self)
        return d

    @classmethod
    def from_dict(cls, d: dict[str, Any]) -> "FsmModel":
        d = dict(d)
        d["edges"] = [Edge(**e) for e in d.get("edges", [])]
        d["event_codes"] = {int(k): v for k, v in d.get("event_codes", {}).items()}
        return cls(**d)

    def digest(self) -> str:
        """Stable hash of the transition table (states, events, edges): changes exactly when the machine changes."""
        import hashlib
        payload = repr((self.states, sorted(self.table()), sorted(self.event_values.items()), self.init, self.safe))
        return hashlib.sha1(payload.encode()).hexdigest()[:16]

    def table(self) -> list[tuple[str, str, str]]:
        """Canonical (src, event, dst) tuples: used for golden snapshots and diffing."""
        return sorted({(e.src, e.event, e.dst) for e in self.edges})
