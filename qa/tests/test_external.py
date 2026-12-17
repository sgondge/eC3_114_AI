"""cppcheck integration: a real cppcheck error in a fixture must come back as a Finding (so 'zero findings' on the firmware is meaningful)."""
import pytest

pytestmark = pytest.mark.kind("unit")


def test_cppcheck_findings_are_imported(project):
    from fwqa.analysis.engine import AnalysisEngine
    cfg = project({"a.c": "int main(void) { int a[2]; a[5] = 1; return 0; }\n"})
    if not cfg.find_tool("cppcheck"):
        pytest.skip("cppcheck not installed")
    fs = AnalysisEngine(cfg).run_external()
    assert fs, "cppcheck reported nothing for an out-of-bounds write"
    assert all(f.source == "cppcheck" for f in fs if f.source != "clang-tidy")
    hit = next(f for f in fs if "bounds" in (f.title + f.description).lower() or "arrayIndexOutOfBounds" in f.rule_id)
    assert hit.file.endswith("a.c") and hit.line == 1 and hit.severity in {"MEDIUM", "HIGH", "CRITICAL", "LOW"} and hit.fingerprint
