from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path

from sentinel.executor.grbl import Position
from sentinel.parser.modal_state import ModalState


@dataclass(frozen=True)
class LoadedCheckpoint:
    job_id: str
    line_number: int
    machine_position: Position | None
    work_position: Position | None
    modal_state: ModalState
    buffer_state: list[str]
    event: str
    timestamp: str


def _load_position(raw: dict[str, float] | None) -> Position | None:
    if raw is None:
        return None
    return Position(x=raw["x"], y=raw["y"], z=raw["z"])


def load_checkpoint(path: Path) -> LoadedCheckpoint:
    with open(path) as f:
        data = json.load(f)

    modal = data["modal_state"]

    return LoadedCheckpoint(
        job_id=data["job_id"],
        line_number=data["line_number"],
        machine_position=_load_position(data["machine_position"]),
        work_position=_load_position(data["work_position"]),
        modal_state=ModalState(
            motion_mode=modal.get("motion_mode", "G0"),
            coordinate_system=modal.get("coordinate_system", "G54"),
            units=modal.get("units", "G21"),
            distance_mode=modal.get("distance_mode", "G90"),
            plane=modal.get("plane", "G17"),
            feed_rate=modal.get("feed_rate", 0.0),
            spindle_speed=modal.get("spindle_speed", 0.0),
            spindle_state=modal.get("spindle_state", "M5"),
        ),
        buffer_state=data.get("buffer_state", []),
        event=data.get("event", "checkpoint"),
        timestamp=data.get("timestamp", ""),
    )


def find_latest_checkpoint(journal_dir: Path, job_id: str) -> Path | None:
    job_dir = journal_dir / job_id
    latest = job_dir / "checkpoint_latest.json"
    if latest.exists():
        return latest.resolve()
    return None


def list_checkpoints(journal_dir: Path, job_id: str) -> list[Path]:
    job_dir = journal_dir / job_id
    if not job_dir.exists():
        return []
    checkpoints = sorted(job_dir.glob("checkpoint_*.json"))
    return [c for c in checkpoints if c.name != "checkpoint_latest.json"]
