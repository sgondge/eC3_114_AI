"""Report writer: HTML + Markdown + JSON for every run, plus `latest.*` copies."""
from __future__ import annotations

import json
import shutil
from pathlib import Path
from typing import Any

from ..config import Config
from .html import to_html
from .markdown import to_markdown


def write_reports(cfg: Config, payload: dict[str, Any], formats: tuple[str, ...] = ("html", "md", "json")) -> dict[str, Path]:
    d = cfg.reports_dir
    d.mkdir(parents=True, exist_ok=True)
    base = f"run_{payload['meta']['run_id']:04d}"
    out: dict[str, Path] = {}
    renderers = {"html": lambda: to_html(payload), "md": lambda: to_markdown(payload),
                 "json": lambda: json.dumps(payload, indent=1, default=str)}
    for fmt in formats:
        p = d / f"{base}.{fmt}"
        p.write_text(renderers[fmt](), encoding="utf-8", newline="\n")
        shutil.copyfile(p, d / f"latest.{fmt}")
        out[fmt] = p
    return out
