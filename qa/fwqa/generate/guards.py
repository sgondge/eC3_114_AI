"""Regression guards for every tracked bug.

  open bug   -> `xfail(strict=True)` test asserting the defect fingerprint is gone. It is expected to fail now. The day the bug
                is fixed the test XPASSes, strict mode turns that into a failure: "bug fixed, promote me".
  fixed bug  -> the same test without xfail: a hard regression test. If the defect ever returns the build fails (and the bug is reopened).
wontfix / false-positive bugs get no test.
"""
from __future__ import annotations

from pathlib import Path

from ..config import Config
from ..db import Store
from .common import HEADER, pyrepr, write_if_changed


def generate_guards(cfg: Config, store: Store) -> dict[str, int]:
    bugs = [b for b in store.bugs() if b["status"] in ("open", "fixed") and b["origin"] in ("finding", "fsm", "risk")]
    out = [HEADER.format(what="Regression guards generated from the bug database", gen="generate.guards"),
           "import pytest\n\nfrom fwqa import testkit\n\n"]
    n_open = n_fixed = 0
    for b in bugs:
        name = f"test_bug_{b['bug_id']:04d}"
        title = f"BUG-{b['bug_id']} [{b['severity']}] {b['title']}"
        loc = f"{b['file']}:{b['line']}" if b["line"] else (b["file"] or "")
        src_tag = f', "src:{b["file"]}"' if b["file"] and not str(b["file"]).startswith("map:") else ""
        out.append(f'@pytest.mark.covers("bug:{b["bug_id"]}"{src_tag})\n@pytest.mark.kind("regression")\n')
        if b["status"] == "open":
            n_open += 1
            reason = f"open bug #{b['bug_id']}: {b['title']} ({loc})"[:240]
            out.append(f"@pytest.mark.xfail(strict=True, reason={pyrepr(reason)})\n")
        else:
            n_fixed += 1
        out.append(f'def {name}():\n    """{title.replace(chr(34), chr(39))}"""\n'
                   f'    assert {pyrepr(b["fingerprint"])} not in testkit.fingerprints(), (\n'
                   f'        {pyrepr("defect is present: " + (b["title"] or "") + " at " + loc + ". " + (b["recommendation"] or ""))})\n\n\n')
    changed = write_if_changed(cfg.generated_dir / "test_bug_guards.py", "".join(out))
    return {"open": n_open, "fixed": n_fixed, "written": int(changed)}
