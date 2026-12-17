"""Configuration: qa/ecook3qa.json, with paths resolved against the qa/ directory."""
from __future__ import annotations

import json
import os
from dataclasses import dataclass
from pathlib import Path

QA_DIR = Path(__file__).resolve().parent.parent


@dataclass
class Config:
    raw: dict
    qa_dir: Path
    fw_root: Path
    data_dir: Path
    generated_dir: Path

    @property
    def db_path(self) -> Path:
        return self.data_dir / "qa.sqlite"

    @property
    def runs_dir(self) -> Path:
        return self.data_dir / "runs"

    @property
    def reports_dir(self) -> Path:
        return self.data_dir / "reports"

    @property
    def build_dir(self) -> Path:
        return self.data_dir / "build"

    def sim(self, key, default=None):
        return self.raw.get("sim", {}).get(key, default)


def load_config(path: str | os.PathLike | None = None, fw_root: str | None = None) -> Config:
    p = Path(path) if path else QA_DIR / "ecook3qa.json"
    raw = json.loads(p.read_text())
    base = p.parent
    root = Path(fw_root) if fw_root else (base / raw.get("firmware_root", "..")).resolve()
    data = Path(os.environ.get("ECOOK3QA_DATA", base / raw.get("data_dir", "data"))).resolve()
    gen = (base / raw.get("generated_dir", "generated")).resolve()
    for d in (data, data / "runs", data / "reports", data / "build", gen):
        d.mkdir(parents=True, exist_ok=True)
    return Config(raw=raw, qa_dir=base, fw_root=root, data_dir=data, generated_dir=gen)
