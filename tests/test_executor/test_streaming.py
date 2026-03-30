from __future__ import annotations

import asyncio
import json
from pathlib import Path
from typing import TYPE_CHECKING

from sentinel.config import Config, JournalConfig
from sentinel.executor.grbl import GrblConnection
from sentinel.executor.state_machine import ExecutorState
from sentinel.executor.streaming import StreamingJob, file_sha256
from sentinel.executor.transport import TcpSerialAdapter

if TYPE_CHECKING:
    from sentinel.executor.streaming import JobResult

FIXTURES_DIR = Path(__file__).parent.parent.parent / "fixtures"
SAMPLE_NC = FIXTURES_DIR / "sample.nc"


def _make_config(tmp_path: Path, checkpoint_interval: int = 50) -> Config:
    return Config(
        journal=JournalConfig(
            directory=tmp_path / "journals",
            checkpoint_interval=checkpoint_interval,
            max_checkpoints=10,
            buffer_size=100,
        ),
    )


async def _run_job(
    simulator_port: int,
    tmp_path: Path,
    checkpoint_interval: int = 50,
) -> tuple[StreamingJob, JobResult]:
    adapter = TcpSerialAdapter("127.0.0.1", simulator_port)
    conn = GrblConnection(adapter)
    config = _make_config(tmp_path, checkpoint_interval=checkpoint_interval)
    job = StreamingJob(
        connection=conn,
        gcode_path=SAMPLE_NC,
        config=config,
        journal_dir=config.journal.directory,
    )
    result = await job.run()
    await asyncio.to_thread(adapter.close)
    return job, result


class TestStreamingJobBasic:
    async def test_streams_sample_nc_to_completion(self, simulator_port: int, tmp_path: Path) -> None:
        _, result = await _run_job(simulator_port, tmp_path)
        assert result.completed is True
        assert result.lines_acknowledged == 20

    async def test_journal_created_on_run(self, simulator_port: int, tmp_path: Path) -> None:
        _, result = await _run_job(simulator_port, tmp_path)
        job_dir = tmp_path / "journals" / result.job_id
        job_json = job_dir / "job.json"
        assert job_json.exists()
        data = json.loads(job_json.read_text())
        assert data["status"] == "completed"
        assert str(SAMPLE_NC) in data["file_path"]

    async def test_checkpoints_written_at_interval(self, simulator_port: int, tmp_path: Path) -> None:
        _, result = await _run_job(simulator_port, tmp_path, checkpoint_interval=5)
        job_dir = tmp_path / "journals" / result.job_id
        checkpoints = sorted(job_dir.glob("checkpoint_*.json"))
        checkpoints = [c for c in checkpoints if c.name != "checkpoint_latest.json"]
        assert len(checkpoints) >= 3

    async def test_file_hash_recorded(self, simulator_port: int, tmp_path: Path) -> None:
        _, result = await _run_job(simulator_port, tmp_path)
        job_dir = tmp_path / "journals" / result.job_id
        data = json.loads((job_dir / "job.json").read_text())
        expected_hash = file_sha256(SAMPLE_NC)
        assert data["file_hash"] == expected_hash


class TestStreamingJobPause:
    async def test_pause_stops_job(self, simulator_port: int, tmp_path: Path) -> None:
        adapter = TcpSerialAdapter("127.0.0.1", simulator_port)
        conn = GrblConnection(adapter)
        config = _make_config(tmp_path, checkpoint_interval=1000)
        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        job._pause_event.set()
        result = await job.run()
        await asyncio.to_thread(adapter.close)

        assert result.completed is False
        assert result.final_state == ExecutorState.PAUSED

    async def test_pause_writes_checkpoint(self, simulator_port: int, tmp_path: Path) -> None:
        adapter = TcpSerialAdapter("127.0.0.1", simulator_port)
        conn = GrblConnection(adapter)
        config = _make_config(tmp_path, checkpoint_interval=1000)
        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        job._pause_event.set()
        result = await job.run()
        await asyncio.to_thread(adapter.close)

        job_dir = tmp_path / "journals" / result.job_id
        latest = job_dir / "checkpoint_latest.json"
        assert latest.is_symlink()
        data = json.loads(latest.resolve().read_text())
        assert data["event"] == "pause"


class TestStreamingJobStatus:
    async def test_status_loop_updates_position(self, simulator_port: int, tmp_path: Path) -> None:
        job, result = await _run_job(simulator_port, tmp_path)
        assert result.completed is True
        assert job.last_status is not None

    async def test_checkpoint_contains_position(self, simulator_port: int, tmp_path: Path) -> None:
        _, result = await _run_job(simulator_port, tmp_path, checkpoint_interval=5)
        job_dir = tmp_path / "journals" / result.job_id
        latest = job_dir / "checkpoint_latest.json"
        assert latest.is_symlink()
        data = json.loads(latest.resolve().read_text())
        assert "machine_position" in data
        assert "work_position" in data


class TestStreamingJobCompletion:
    async def test_normal_completion_result(self, simulator_port: int, tmp_path: Path) -> None:
        _, result = await _run_job(simulator_port, tmp_path)
        assert result.completed is True
        assert result.final_state == ExecutorState.STOPPED
        assert result.error is None

    async def test_job_metadata_status_completed(self, simulator_port: int, tmp_path: Path) -> None:
        _, result = await _run_job(simulator_port, tmp_path)
        job_dir = tmp_path / "journals" / result.job_id
        data = json.loads((job_dir / "job.json").read_text())
        assert data["status"] == "completed"
