from __future__ import annotations

import json
import os
import uuid
from dataclasses import asdict, dataclass, field
from datetime import UTC, datetime
from pathlib import Path

from sentinel.executor.grbl import Position
from sentinel.parser.modal_state import ModalState


@dataclass(frozen=True)
class Checkpoint:
    timestamp: str
    job_id: str
    line_number: int
    machine_position: dict[str, float] | None
    work_position: dict[str, float] | None
    modal_state: dict[str, object]
    buffer_state: list[str]
    event: str


@dataclass
class JobMetadata:
    job_id: str = field(default_factory=lambda: str(uuid.uuid4()))
    file_path: str = ""
    file_hash: str = ""
    total_lines: int = 0
    started_at: str = ""
    status: str = "idle"
    last_checkpoint: str = ""


def _pos_dict(pos: Position | None) -> dict[str, float] | None:
    if pos is None:
        return None
    return {"x": pos.x, "y": pos.y, "z": pos.z}


class JournalWriter:
    def __init__(self, journal_dir: Path, max_checkpoints: int = 10) -> None:
        self._journal_dir = journal_dir
        self._max_checkpoints = max_checkpoints
        self._checkpoint_count = 0
        self._metadata: JobMetadata | None = None

    def start_job(self, file_path: str, file_hash: str, total_lines: int) -> str:
        metadata = JobMetadata(
            file_path=file_path,
            file_hash=file_hash,
            total_lines=total_lines,
            started_at=datetime.now(UTC).isoformat(),
            status="running",
        )
        self._metadata = metadata

        job_dir = self._journal_dir / metadata.job_id
        job_dir.mkdir(parents=True, exist_ok=True)
        self._write_atomic(job_dir / "job.json", metadata.__dict__)
        return metadata.job_id

    def write_checkpoint(
        self,
        job_id: str,
        line_number: int,
        machine_position: Position | None,
        work_position: Position | None,
        modal_state: ModalState,
        buffer_state: list[str],
        event: str = "checkpoint",
    ) -> Path:
        self._checkpoint_count += 1
        checkpoint = Checkpoint(
            timestamp=datetime.now(UTC).isoformat(),
            job_id=job_id,
            line_number=line_number,
            machine_position=_pos_dict(machine_position),
            work_position=_pos_dict(work_position),
            modal_state=asdict(modal_state),
            buffer_state=buffer_state,
            event=event,
        )

        job_dir = self._journal_dir / job_id
        filename = f"checkpoint_{self._checkpoint_count:03d}.json"
        filepath = job_dir / filename
        self._write_atomic(filepath, asdict(checkpoint))

        latest = job_dir / "checkpoint_latest.json"
        if latest.is_symlink() or latest.exists():
            latest.unlink()
        latest.symlink_to(filename)

        self._rotate_checkpoints(job_dir)

        if self._metadata and self._metadata.job_id == job_id:
            self._metadata.last_checkpoint = filename
            self._metadata.status = "paused" if event == "pause" else "running"
            self._write_atomic(job_dir / "job.json", self._metadata.__dict__)

        return filepath

    def complete_job(self, job_id: str) -> None:
        if self._metadata and self._metadata.job_id == job_id:
            self._metadata.status = "completed"
            job_dir = self._journal_dir / job_id
            self._write_atomic(job_dir / "job.json", self._metadata.__dict__)

    def _rotate_checkpoints(self, job_dir: Path) -> None:
        checkpoints = sorted(job_dir.glob("checkpoint_*.json"))
        checkpoints = [c for c in checkpoints if c.name != "checkpoint_latest.json"]
        while len(checkpoints) > self._max_checkpoints:
            checkpoints.pop(0).unlink()

    @staticmethod
    def _write_atomic(path: Path, data: dict[str, object]) -> None:
        tmp = path.with_suffix(".tmp")
        with open(tmp, "w") as f:
            json.dump(data, f, indent=2)
            f.flush()
            os.fsync(f.fileno())
        tmp.rename(path)
