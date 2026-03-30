from __future__ import annotations

import json
from pathlib import Path

from sentinel.executor.grbl import Position
from sentinel.journal.writer import JournalWriter
from sentinel.parser.modal_state import ModalState


class TestJournalWriter:
    def test_start_job(self, tmp_path: Path) -> None:
        writer = JournalWriter(tmp_path)
        job_id = writer.start_job("/path/to/file.nc", "sha256:abc", 1000)
        job_dir = tmp_path / job_id
        assert job_dir.exists()
        meta = json.loads((job_dir / "job.json").read_text())
        assert meta["file_path"] == "/path/to/file.nc"
        assert meta["total_lines"] == 1000
        assert meta["status"] == "running"

    def test_write_checkpoint(self, tmp_path: Path) -> None:
        writer = JournalWriter(tmp_path)
        job_id = writer.start_job("/path/to/file.nc", "sha256:abc", 1000)

        path = writer.write_checkpoint(
            job_id=job_id,
            line_number=50,
            machine_position=Position(100.0, 200.0, -3.0),
            work_position=Position(50.0, 100.0, -3.0),
            modal_state=ModalState(motion_mode="G1", feed_rate=2500),
            buffer_state=["G1 X50 F2500"],
            event="checkpoint",
        )
        assert path.exists()
        data = json.loads(path.read_text())
        assert data["line_number"] == 50
        assert data["work_position"]["x"] == 50.0

    def test_latest_symlink(self, tmp_path: Path) -> None:
        writer = JournalWriter(tmp_path)
        job_id = writer.start_job("/path/to/file.nc", "sha256:abc", 1000)
        pos = Position(0, 0, 0)
        state = ModalState()

        writer.write_checkpoint(job_id, 50, pos, pos, state, [], "checkpoint")
        writer.write_checkpoint(job_id, 100, pos, pos, state, [], "checkpoint")

        latest = tmp_path / job_id / "checkpoint_latest.json"
        assert latest.is_symlink()
        data = json.loads(latest.read_text())
        assert data["line_number"] == 100

    def test_rotation(self, tmp_path: Path) -> None:
        writer = JournalWriter(tmp_path, max_checkpoints=3)
        job_id = writer.start_job("/path/to/file.nc", "sha256:abc", 1000)
        pos = Position(0, 0, 0)
        state = ModalState()

        for i in range(5):
            writer.write_checkpoint(job_id, i * 50, pos, pos, state, [], "checkpoint")

        job_dir = tmp_path / job_id
        checkpoints = sorted(f for f in job_dir.glob("checkpoint_*.json") if f.name != "checkpoint_latest.json")
        assert len(checkpoints) == 3

    def test_checkpoint_with_none_position(self, tmp_path: Path) -> None:
        writer = JournalWriter(tmp_path)
        job_id = writer.start_job("/path/to/file.nc", "sha256:abc", 1000)

        path = writer.write_checkpoint(
            job_id=job_id,
            line_number=10,
            machine_position=None,
            work_position=None,
            modal_state=ModalState(),
            buffer_state=[],
            event="checkpoint",
        )
        data = json.loads(path.read_text())
        assert data["machine_position"] is None
        assert data["work_position"] is None
