"""Quality gates generated from the first analysis (the adoption baseline) and from the risk catalogue.

  baseline gate : no *new* HIGH/CRITICAL finding or FSM issue compared with the accepted baseline; flash headroom must not shrink
  risk gates    : one static gate per risk, `xfail(strict)` while the catalogue shows defect evidence (marked `gate:` so it never counts as
                  behavioural test coverage of the risk)
"""
from __future__ import annotations

import json

from ..analysis.run import AnalysisResult
from ..config import Config
from ..risks import assess_risks
from .common import HEADER, pyrepr, write_if_changed


def baseline_payload(res: AnalysisResult) -> dict:
    return {
        "findings": sorted(f.fingerprint for f in res.findings),
        "fsm_issues": sorted(i.fingerprint for i in res.fsm_issues),
        "flash_free": {m.name: m.value for m in res.metrics if m.name.endswith("free_bytes") and m.name.startswith("flash.")},
    }


def generate_gates(cfg: Config, res: AnalysisResult, *, update_baseline: bool = False) -> dict[str, int]:
    bp = cfg.generated_dir / "baseline.json"
    created = False
    if update_baseline or not bp.exists():
        bp.parent.mkdir(parents=True, exist_ok=True)
        bp.write_text(json.dumps(baseline_payload(res), indent=1), encoding="utf-8", newline="\n")
        created = True
    growth = int(cfg.get("testing.max_flash_growth_bytes", 256))
    out = [HEADER.format(what="Quality gates (baseline regression + risk gates)", gen="generate.gates"),
           "import json\nfrom pathlib import Path\n\nimport pytest\n\nfrom fwqa import testkit\nfrom fwqa.risks import assess_risks\n\n"
           "BASE = json.loads((Path(__file__).parent / 'baseline.json').read_text(encoding='utf-8'))\n\n\n",
           '@pytest.mark.kind("static")\n@pytest.mark.covers("gate:baseline")\n'
           'def test_no_new_high_severity_findings():\n    """No HIGH/CRITICAL static finding that is not in the adoption baseline"""\n'
           '    new = [f for f in testkit.analysis().findings if f.severity in ("HIGH", "CRITICAL") and f.fingerprint not in set(BASE["findings"])]\n'
           '    assert not new, "new findings: " + "; ".join(f"{f.rule_id} {f.file}:{f.line} {f.title}" for f in new[:8])\n\n\n',
           '@pytest.mark.kind("static")\n@pytest.mark.covers("gate:baseline", "fsm:all")\n'
           'def test_no_new_high_severity_fsm_issues():\n    """No HIGH/CRITICAL state-machine issue that is not in the adoption baseline"""\n'
           '    new = [i for i in testkit.analysis().fsm_issues if i.severity in ("HIGH", "CRITICAL") and i.fingerprint not in set(BASE["fsm_issues"])]\n'
           '    assert not new, "new FSM issues: " + "; ".join(f"[{i.fsm}] {i.code} {i.title}" for i in new[:8])\n\n\n',
           '@pytest.mark.kind("static")\n@pytest.mark.covers("gate:budget")\n'
           f'def test_flash_headroom_does_not_shrink():\n    """Free flash of every region may shrink by at most {growth} bytes against the baseline (firmware is size-constrained)"""\n'
           '    now = {m.name: m.value for m in testkit.analysis().metrics if m.name.endswith("free_bytes") and m.name.startswith("flash.")}\n'
           f'    bad = {{k: (BASE["flash_free"][k], v) for k, v in now.items() if k in BASE["flash_free"] and v < BASE["flash_free"][k] - {growth}}}\n'
           '    assert not bad, f"flash headroom shrank (baseline, now): {bad}"\n\n\n']
    # risk gates ------------------------------------------------------------------------------------------------------
    ss = res.sets.get("AP")
    assess = assess_risks(ss, res.findings, res.fsm_issues, [], {})
    for a in assess:
        hi = [e for e in a.evidence if e.severity in ("HIGH", "CRITICAL")]
        mark = ""
        if hi:
            mark = f"@pytest.mark.xfail(strict=True, reason={pyrepr(f'{a.risk.id}: {len(hi)} HIGH+ evidence item(s), e.g. ' + hi[0].text[:120])})\n"
        rid = a.risk.id.replace("-", "_").lower()
        out.append(f'{mark}@pytest.mark.kind("static")\n@pytest.mark.covers("gate:{a.risk.id}")\n'
                   f'def test_{rid}_has_no_high_severity_evidence():\n    """{a.risk.id} {a.risk.name}: no HIGH/CRITICAL static evidence"""\n'
                   f'    a = next(x for x in testkit.risk_assessments() if x.risk.id == {a.risk.id!r})\n'
                   f'    hi = [e for e in a.evidence if e.severity in ("HIGH", "CRITICAL")]\n'
                   f'    assert not hi, "; ".join(f"{{e.severity}} {{e.text}} {{e.file}}:{{e.line}}" for e in hi[:6])\n\n\n')
    changed = write_if_changed(cfg.generated_dir / "test_quality_gates.py", "".join(out))
    return {"gates": 3 + len(assess), "baseline_created": int(created), "written": int(changed)}
