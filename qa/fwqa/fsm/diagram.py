"""State diagram generation: Mermaid, Graphviz DOT, and a dependency-free SVG."""
from __future__ import annotations

import html
import math
from collections import defaultdict

from ..models import FsmIssue
from .model import FsmModel


def _short(ev: str) -> str:
    return ev.replace("EVENT_", "").replace("_KEY", "").replace("(async)", "timer/async").replace("(any)", "any")


def _group_edges(model: FsmModel):
    g: dict[tuple[str, str], list[str]] = defaultdict(list)
    cert: dict[tuple[str, str], bool] = {}
    for e in model.edges:
        if e.src == e.dst:
            continue
        label = _short(e.event) if e.kind != "return" else "return(prev)"
        if label not in g[(e.src, e.dst)]:
            g[(e.src, e.dst)].append(label)
        cert[(e.src, e.dst)] = cert.get((e.src, e.dst), False) or e.certainty == "definite"
    return g, cert


def _classes(model: FsmModel, issues: list[FsmIssue]) -> dict[str, str]:
    cls: dict[str, str] = {}
    bad = {i.state for i in issues if i.code in ("FSM003", "FSM004") and i.state}
    unreach = {i.state for i in issues if i.code == "FSM001"}
    latent = {i.state for i in issues if i.code == "FSM002"}
    for s in model.states:
        cls[s] = "dead" if s in bad else "unreachable" if s in unreach else "latent" if s in latent else "ok"
    cls[model.init] = cls.get(model.init, "ok") if cls.get(model.init) != "ok" else "init"
    return cls


def to_mermaid(model: FsmModel, issues: list[FsmIssue] | None = None) -> str:
    issues = issues or []
    g, cert = _group_edges(model)
    cls = _classes(model, issues)
    lines = ["stateDiagram-v2", f"    [*] --> {model.init}"]
    for (a, b), labels in sorted(g.items()):
        txt = ", ".join(labels[:4]) + (f" +{len(labels) - 4}" if len(labels) > 4 else "")
        lines.append(f"    {a} --> {b}: {txt}")
    for s in model.states:
        if not any(a == s or b == s for (a, b) in g) and s != model.init:
            lines.append(f"    {s}")
    lines += ["    classDef dead fill:#ffd6d6,stroke:#c00,color:#600", "    classDef unreachable fill:#eee,stroke:#999,color:#555,stroke-dasharray: 4",
              "    classDef latent fill:#fff0c2,stroke:#c80,color:#640", "    classDef init fill:#d6f5d6,stroke:#080"]
    for s, c in cls.items():
        if c != "ok":
            lines.append(f"    class {s} {c}")
    return "\n".join(lines) + "\n"


def to_dot(model: FsmModel, issues: list[FsmIssue] | None = None) -> str:
    issues = issues or []
    g, cert = _group_edges(model)
    cls = _classes(model, issues)
    color = {"dead": "#ffd6d6", "unreachable": "#eeeeee", "latent": "#fff0c2", "init": "#d6f5d6", "ok": "#ffffff"}
    out = [f'digraph "{model.name}" {{', "  rankdir=LR; node [shape=box, style=\"rounded,filled\", fontname=Helvetica];"]
    for s in model.states:
        out.append(f'  "{s}" [fillcolor="{color[cls[s]]}"];')
    for (a, b), labels in sorted(g.items()):
        style = "solid" if cert[(a, b)] else "dashed"
        out.append(f'  "{a}" -> "{b}" [label="{", ".join(labels[:4])}", style={style}, fontsize=9];')
    out.append("}")
    return "\n".join(out) + "\n"


def to_svg(model: FsmModel, issues: list[FsmIssue] | None = None) -> str:
    """Circular-layout SVG. Solid edges are definite transitions, dashed ones are inferred."""
    issues = issues or []
    g, cert = _group_edges(model)
    cls = _classes(model, issues)
    states = model.states
    n = len(states)
    W = 1100
    H = 860
    cx, cy, R = W / 2, H / 2 + 10, min(W, H) / 2 - 130
    pos = {}
    for i, s in enumerate(states):
        a = -math.pi / 2 + 2 * math.pi * i / max(n, 1)
        pos[s] = (cx + R * math.cos(a), cy + R * math.sin(a))
    fill = {"dead": "#ffd6d6", "unreachable": "#eeeeee", "latent": "#fff0c2", "init": "#d6f5d6", "ok": "#ffffff"}
    stroke = {"dead": "#cc0000", "unreachable": "#999999", "latent": "#cc8800", "init": "#008800", "ok": "#334155"}
    bw, bh = 150, 34
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" width="100%" font-family="Segoe UI, Helvetica, Arial" font-size="11">',
           '<defs><marker id="ar" markerWidth="9" markerHeight="9" refX="8" refY="4" orient="auto"><path d="M0,0 L8,4 L0,8 z" fill="#475569"/></marker></defs>',
           f'<text x="14" y="22" font-size="15" font-weight="600">{html.escape(model.name)}: {html.escape(model.description)}</text>']

    def clip(p, q):
        (x1, y1), (x2, y2) = p, q
        dx, dy = x2 - x1, y2 - y1
        if dx == 0 and dy == 0:
            return x1, y1
        t = min((bw / 2) / abs(dx) if dx else 1e9, (bh / 2) / abs(dy) if dy else 1e9)
        return x1 + dx * t, y1 + dy * t

    for (a, b), labels in sorted(g.items()):
        if a not in pos or b not in pos:
            continue
        p, q = pos[a], pos[b]
        both = (b, a) in g
        mx, my = (p[0] + q[0]) / 2, (p[1] + q[1]) / 2
        nx, ny = -(q[1] - p[1]), (q[0] - p[0])
        ln = math.hypot(nx, ny) or 1
        off = 34 if both else 14
        if both and a > b:
            off = -off
        qx, qy = mx + nx / ln * off, my + ny / ln * off
        s = clip(p, (qx, qy))
        e = clip(q, (qx, qy))
        dash = "" if cert[(a, b)] else ' stroke-dasharray="5 4"'
        out.append(f'<path d="M{s[0]:.1f},{s[1]:.1f} Q{qx:.1f},{qy:.1f} {e[0]:.1f},{e[1]:.1f}" fill="none" stroke="#475569" stroke-width="1.2"{dash} marker-end="url(#ar)"/>')
        txt = ", ".join(labels[:3]) + ("…" if len(labels) > 3 else "")
        out.append(f'<text x="{qx:.1f}" y="{qy:.1f}" text-anchor="middle" fill="#1e293b" font-size="9.5" paint-order="stroke" stroke="#fff" stroke-width="3">{html.escape(txt)}</text>')
    for s in states:
        x, y = pos[s]
        c = cls[s]
        out.append(f'<rect x="{x - bw / 2:.1f}" y="{y - bh / 2:.1f}" width="{bw}" height="{bh}" rx="9" fill="{fill[c]}" stroke="{stroke[c]}" stroke-width="{2 if c != "ok" else 1.2}"/>')
        out.append(f'<text x="{x:.1f}" y="{y + 4:.1f}" text-anchor="middle" font-weight="600" fill="#0f172a">{html.escape(s)}</text>')
    ly = H - 22
    for i, (name, c) in enumerate([("initial", "init"), ("dead end / soft lock", "dead"), ("never entered", "unreachable"), ("only via unproducible event", "latent")]):
        out.append(f'<rect x="{14 + i * 210}" y="{ly}" width="14" height="14" rx="3" fill="{fill[c]}" stroke="{stroke[c]}"/><text x="{34 + i * 210}" y="{ly + 11}">{name}</text>')
    out.append(f'<text x="{W - 14}" y="{ly + 11}" text-anchor="end" fill="#64748b">dashed = inferred transition</text>')
    out.append("</svg>")
    return "\n".join(out)
