"""Self-learning loop. After each run the agent turns what it saw into durable knowledge:

  1. classify every bug (taxonomy) and remember which files/functions/classes of defect recur (hotspots)
  2. record failure signatures: a signature seen in several runs is a *recurring* failure and gets priority
  3. rule precision: triage decisions (false positive vs accepted) become per-rule statistics; noisy rules are flagged
  4. coverage gaps: risks without a passing dynamic test, faults the simulator cannot inject, FSM events never exercised,
     files with defects but no test that names them
  5. the next generation pass (generate.*) uses 1-4: regression guards for every bug, hotspot files get static gates,
     fix commits become tripwires
Everything is stored in the Knowledge table so it survives across runs and is human-inspectable (`fwqa learn --show`).
"""
from __future__ import annotations

import json
import re
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from typing import Any

from ..config import Config
from ..db import Store
from ..models import TestSpec
from .taxonomy import CATEGORIES, classify


@dataclass
class LearnReport:
    classified: int = 0
    hotspots: list[dict[str, Any]] = field(default_factory=list)
    recurring_failures: list[dict[str, Any]] = field(default_factory=list)
    noisy_rules: list[dict[str, Any]] = field(default_factory=list)
    gaps: list[dict[str, Any]] = field(default_factory=list)
    category_counts: dict[str, int] = field(default_factory=dict)

    def to_dict(self) -> dict[str, Any]:
        return self.__dict__.copy()


def classify_bugs(store: Store) -> tuple[int, Counter]:
    n = 0
    counts: Counter = Counter()
    for b in store.bugs():
        cat = b["category"]
        if not cat:
            code = b["rule_id"] if b["origin"] == "fsm" else ""
            cat = classify("" if b["origin"] == "fsm" else (b["rule_id"] or ""), b["title"] or "", b["description"] or "", code or "")
            if b["origin"] == "test":
                cat = classify("", b["title"] or "", b["description"] or "")
            store.set_bug_fields(b["bug_id"], category=cat)
            n += 1
        counts[cat] += 1
    return n, counts


def hotspots(store: Store, top: int = 8) -> list[dict[str, Any]]:
    by_file: dict[str, list[Any]] = defaultdict(list)
    for b in store.bugs():
        if b["file"] and not str(b["file"]).startswith(("map:", "qa/")):
            by_file[b["file"]].append(b)
    out = []
    for f, bs in by_file.items():
        w = {"CRITICAL": 8, "HIGH": 4, "MEDIUM": 2, "LOW": 1, "INFO": 0}
        score = sum(w.get(b["severity"], 1) * (1 if b["status"] == "open" else 0.5) + 2 * b["reopen_count"] for b in bs)
        cats = Counter(b["category"] or "logic" for b in bs)
        out.append({"file": f, "score": round(score, 1), "open": sum(1 for b in bs if b["status"] == "open"), "total": len(bs),
                    "top_category": cats.most_common(1)[0][0]})
    out.sort(key=lambda x: -x["score"])
    return out[:top]


def recurring_failures(store: Store, min_runs: int = 2) -> list[dict[str, Any]]:
    rows = store.q("SELECT signature, test_id, COUNT(DISTINCT run_id) AS runs, MAX(run_id) AS last_run, MIN(message) AS message "
                   "FROM Failures GROUP BY signature HAVING runs >= ? ORDER BY runs DESC LIMIT 20", (min_runs,))
    return [dict(r) for r in rows]


def rule_precision(cfg: Config, store: Store) -> list[dict[str, Any]]:
    """Triage file -> per-rule false-positive rate. A rule above 40% FP with >= 5 decisions is reported as noisy."""
    p = cfg.data_path("triage.json")
    if not p.exists():
        return []
    try:
        data = json.loads(p.read_text(encoding="utf-8"))
    except Exception:
        return []
    stats: dict[str, Counter] = defaultdict(Counter)
    for fp, d in data.items():
        rid = d.get("rule_id") or ""
        if rid:
            stats[rid][d.get("status", "")] += 1
    noisy = []
    for rid, c in stats.items():
        total = sum(c.values())
        fp_rate = c["false_positive"] / total if total else 0
        if total >= 5 and fp_rate >= 0.4:
            noisy.append({"rule": rid, "decisions": total, "false_positive_rate": round(fp_rate, 2),
                          "advice": "lower the severity or add a guard to this rule; most reports were judged false"})
    store.kset("rule_stats", {r: dict(c) for r, c in stats.items()})
    return noisy


def scenario_corpus(cfg: Config) -> str:
    """Concatenated source of every scenario/test: used to see which FSM events a test ever sends."""
    corpus = ""
    sim_dir = cfg.root / cfg.get("testing.sim.dir", "sim")
    if sim_dir.is_dir():
        for p in list(sim_dir.glob("*.c")) + list(sim_dir.glob("*.inc")):
            corpus += p.read_text(encoding="utf-8", errors="replace")
    for suite in cfg.get("testing.suites", []):
        d = cfg.qa_dir / suite
        if d.is_dir():
            for p in d.rglob("*.py"):
                if "generated" in p.parts:
                    continue                           # generated model tests name every event; they do not exercise firmware
                corpus += p.read_text(encoding="utf-8", errors="replace")
    return corpus


def event_coverage(fsm_models: list[Any], corpus: str) -> tuple[int, int, list[tuple[str, str]]]:
    total = covered = 0
    missing: list[tuple[str, str]] = []
    for m in fsm_models:
        for ev, prods in m.producers.items():
            if not prods:
                continue
            total += 1
            if re.search(rf"\b{re.escape(ev)}\b", corpus):
                covered += 1
            else:
                missing.append((m.name, ev))
    return covered, total, missing


def coverage_gaps(assessments: list[Any], specs: list[TestSpec], results: dict[str, str], fsm_models: list[Any], cfg: Config) -> list[dict[str, Any]]:
    gaps: list[dict[str, Any]] = []
    for a in assessments:
        dyn = [t for t in a.tests if t["kind"] not in ("static", "model")]
        passing = [t for t in dyn if t["status"] in ("passed", "xfailed")]
        if not passing:
            gaps.append({"kind": "risk-untested", "ref": a.risk.id, "text": f"{a.risk.id} {a.risk.name}: no passing dynamic test",
                         "action": "implement: " + "; ".join(p["id"] for p in a.proposed_status if not p["implemented"])[:200]})
        for g in a.fault_gaps:
            gaps.append({"kind": "fault-not-injectable", "ref": g["fault"], "text": f"{g['fault']} {g['name']}: {g['note']}", "action": "extend the simulator"})
    _, _, missing = event_coverage(fsm_models, scenario_corpus(cfg))
    for fsm_name, ev in missing:
        gaps.append({"kind": "event-never-exercised", "ref": ev, "text": f"[{fsm_name}] {ev} is produced by the firmware but no test sends it",
                     "action": f"add a scenario that injects {ev} via fw_key()"})
    return gaps


def learn(cfg: Config, store: Store, run_id: int, *, assessments: list[Any], specs: list[TestSpec], results: dict[str, str], fsm_models: list[Any]) -> LearnReport:
    rep = LearnReport()
    rep.classified, counts = classify_bugs(store)
    rep.category_counts = dict(counts)
    rep.hotspots = hotspots(store)
    rep.recurring_failures = recurring_failures(store)
    rep.noisy_rules = rule_precision(cfg, store)
    rep.gaps = coverage_gaps(assessments, specs, results, fsm_models, cfg)
    store.kset("hotspots", rep.hotspots)
    store.kset("categories", rep.category_counts)
    store.kset("recurring_failures", rep.recurring_failures)
    store.kset("coverage_gaps", rep.gaps)
    store.kset("last_learned_run", run_id)
    return rep
