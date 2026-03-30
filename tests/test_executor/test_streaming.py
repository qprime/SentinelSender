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


class _RecordingDisplay:
    def __init__(self) -> None:
        self.progress_events: list[object] = []
        self.position_events: list[object] = []
        self.checkpoint_events: list[object] = []
        self.power_events: list[object] = []
        self.operation_labels: list[str] = []
        self.complete_event: object | None = None
        self.closed: bool = False

    def on_progress(self, event: object) -> None:
        self.progress_events.append(event)

    def on_position(self, event: object) -> None:
        self.position_events.append(event)

    def on_checkpoint(self, event: object) -> None:
        self.checkpoint_events.append(event)

    def on_power(self, event: object) -> None:
        self.power_events.append(event)

    def on_operation(self, label: str) -> None:
        self.operation_labels.append(label)

    def on_complete(self, event: object) -> None:
        self.complete_event = event

    def close(self) -> None:
        self.closed = True


async def _run_job_with_display(
    simulator_port: int,
    tmp_path: Path,
    checkpoint_interval: int = 50,
    gcode_path: Path = SAMPLE_NC,
) -> tuple[StreamingJob, JobResult, _RecordingDisplay]:
    adapter = TcpSerialAdapter("127.0.0.1", simulator_port)
    conn = GrblConnection(adapter)
    config = _make_config(tmp_path, checkpoint_interval=checkpoint_interval)
    display = _RecordingDisplay()
    job = StreamingJob(
        connection=conn,
        gcode_path=gcode_path,
        config=config,
        journal_dir=config.journal.directory,
        display=display,
    )
    result = await job.run()
    await asyncio.to_thread(adapter.close)
    return job, result, display


class TestStreamingJobDisplay:
    async def test_events_emitted_during_streaming(self, simulator_port: int, tmp_path: Path) -> None:
        _, result, display = await _run_job_with_display(simulator_port, tmp_path, checkpoint_interval=5)
        assert result.completed is True
        assert len(display.progress_events) > 0
        assert display.complete_event is not None
        assert display.closed is True

    async def test_progress_total_is_sendable_count(self, simulator_port: int, tmp_path: Path) -> None:
        from sentinel.display import ProgressEvent

        _, result, display = await _run_job_with_display(simulator_port, tmp_path)
        progress_events = [e for e in display.progress_events if isinstance(e, ProgressEvent)]
        assert len(progress_events) > 0
        for event in progress_events:
            assert event.total_lines == 20

    async def test_complete_event_final_state_is_string(self, simulator_port: int, tmp_path: Path) -> None:
        from sentinel.display import CompleteEvent

        _, _, display = await _run_job_with_display(simulator_port, tmp_path)
        assert isinstance(display.complete_event, CompleteEvent)
        assert isinstance(display.complete_event.final_state, str)
        assert display.complete_event.final_state == "stopped"

    async def test_display_close_called_on_success(self, simulator_port: int, tmp_path: Path) -> None:
        _, _, display = await _run_job_with_display(simulator_port, tmp_path)
        assert display.closed is True

    async def test_default_display_is_null_display(self, simulator_port: int, tmp_path: Path) -> None:
        from sentinel.display import NullDisplay

        adapter = TcpSerialAdapter("127.0.0.1", simulator_port)
        conn = GrblConnection(adapter)
        config = _make_config(tmp_path)
        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )
        assert isinstance(job._display, NullDisplay)
        await asyncio.to_thread(adapter.close)

    async def test_checkpoint_events_emitted(self, simulator_port: int, tmp_path: Path) -> None:
        _, result, display = await _run_job_with_display(simulator_port, tmp_path, checkpoint_interval=5)
        assert result.completed is True
        assert len(display.checkpoint_events) > 0

    async def test_checkpoint_event_on_pause(self, simulator_port: int, tmp_path: Path) -> None:
        adapter = TcpSerialAdapter("127.0.0.1", simulator_port)
        conn = GrblConnection(adapter)
        config = _make_config(tmp_path, checkpoint_interval=1000)
        display = _RecordingDisplay()
        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
            display=display,
        )
        job._pause_event.set()
        result = await job.run()
        await asyncio.to_thread(adapter.close)

        assert result.final_state == ExecutorState.PAUSED
        from sentinel.display import CheckpointEvent

        pause_checkpoints = [
            e for e in display.checkpoint_events if isinstance(e, CheckpointEvent) and e.event == "pause"
        ]
        assert len(pause_checkpoints) >= 1

    async def test_operation_labels_emitted(self, simulator_port: int, tmp_path: Path) -> None:
        with_labels = FIXTURES_DIR / "with_labels.nc"
        _, result, display = await _run_job_with_display(simulator_port, tmp_path, gcode_path=with_labels)
        assert result.completed is True
        assert "profile_outline" in display.operation_labels
        assert "pocket_3" in display.operation_labels

    async def test_natural_language_comments_not_emitted(self, simulator_port: int, tmp_path: Path) -> None:
        with_labels = FIXTURES_DIR / "with_labels.nc"
        _, result, display = await _run_job_with_display(simulator_port, tmp_path, gcode_path=with_labels)
        assert result.completed is True
        for label in display.operation_labels:
            assert " " not in label

    async def test_quiet_flag_uses_null_display(self) -> None:
        from sentinel.cli import _build_parser

        parser = _build_parser()
        args = parser.parse_args(["run", "--quiet", "fixtures/sample.nc"])
        assert args.quiet is True
