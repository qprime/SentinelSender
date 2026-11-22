from __future__ import annotations

import asyncio
import json
from contextlib import suppress
from pathlib import Path
from typing import TYPE_CHECKING
from unittest.mock import Mock

from sentinel.config import Config, JournalConfig
from sentinel.executor.grbl import GrblConnection, MachineStatus, Position
from sentinel.executor.state_machine import ExecutorState
from sentinel.executor.streaming import StreamingJob, file_sha256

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


def _connection(state: str = "Idle") -> Mock:
    connection = Mock(spec=GrblConnection)
    connection.buffer_available = GrblConnection.RX_BUFFER_SIZE
    connection.read_response.return_value = "ok"
    connection.query_status.return_value = MachineStatus(
        state=state,
        machine_position=Position(10.0, 20.0, -5.0),
        work_position=Position(8.0, 17.0, -4.0),
    )
    return connection


async def _run_job(
    tmp_path: Path,
    checkpoint_interval: int = 50,
) -> tuple[StreamingJob, JobResult]:
    conn = _connection()
    config = _make_config(tmp_path, checkpoint_interval=checkpoint_interval)
    job = StreamingJob(
        connection=conn,
        gcode_path=SAMPLE_NC,
        config=config,
        journal_dir=config.journal.directory,
    )
    result = await job.run()

    return job, result


class TestStreamingJobBasic:
    async def test_streams_sample_nc_to_completion(self, tmp_path: Path) -> None:
        _, result = await _run_job(tmp_path)
        assert result.completed is True
        assert result.lines_acknowledged == 20

    async def test_journal_created_on_run(self, tmp_path: Path) -> None:
        _, result = await _run_job(tmp_path)
        job_dir = tmp_path / "journals" / result.job_id
        job_json = job_dir / "job.json"
        assert job_json.exists()
        data = json.loads(job_json.read_text())
        assert data["status"] == "completed"
        assert str(SAMPLE_NC) in data["file_path"]

    async def test_checkpoints_written_at_interval(self, tmp_path: Path) -> None:
        _, result = await _run_job(tmp_path, checkpoint_interval=5)
        job_dir = tmp_path / "journals" / result.job_id
        checkpoints = sorted(job_dir.glob("checkpoint_*.json"))
        checkpoints = [c for c in checkpoints if c.name != "checkpoint_latest.json"]
        assert len(checkpoints) >= 3

    async def test_file_hash_recorded(self, tmp_path: Path) -> None:
        _, result = await _run_job(tmp_path)
        job_dir = tmp_path / "journals" / result.job_id
        data = json.loads((job_dir / "job.json").read_text())
        expected_hash = file_sha256(SAMPLE_NC)
        assert data["file_hash"] == expected_hash


class TestStreamingJobPause:
    async def test_pause_stops_job(self, tmp_path: Path) -> None:
        conn = _connection("Hold:0")
        config = _make_config(tmp_path, checkpoint_interval=1000)
        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        job._pause_event.set()
        result = await job.run()


        assert result.completed is False
        assert result.final_state == ExecutorState.PAUSED

    async def test_pause_writes_checkpoint(self, tmp_path: Path) -> None:
        conn = _connection("Hold:0")
        config = _make_config(tmp_path, checkpoint_interval=1000)
        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        job._pause_event.set()
        result = await job.run()


        job_dir = tmp_path / "journals" / result.job_id
        latest = job_dir / "checkpoint_latest.json"
        assert latest.is_symlink()
        data = json.loads(latest.resolve().read_text())
        assert data["event"] == "pause"


class TestStreamingJobStatus:
    async def test_status_loop_updates_position(self, tmp_path: Path) -> None:
        config = _make_config(tmp_path)
        connection = _connection()
        position_reported = asyncio.Event()
        display = Mock()
        display.on_position.side_effect = lambda _: position_reported.set()
        job = StreamingJob(
            connection=connection,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
            display=display,
        )

        status_task = asyncio.create_task(job._status_loop())
        try:
            await asyncio.wait_for(position_reported.wait(), timeout=2)
            assert job.last_status == connection.query_status.return_value
        finally:
            status_task.cancel()
            with suppress(asyncio.CancelledError):
                await status_task

    async def test_checkpoint_contains_position(self, tmp_path: Path) -> None:
        _, result = await _run_job(tmp_path, checkpoint_interval=5)
        job_dir = tmp_path / "journals" / result.job_id
        latest = job_dir / "checkpoint_latest.json"
        assert latest.is_symlink()
        data = json.loads(latest.resolve().read_text())
        assert "machine_position" in data
        assert "work_position" in data


class TestStreamingJobCompletion:
    async def test_normal_completion_result(self, tmp_path: Path) -> None:
        _, result = await _run_job(tmp_path)
        assert result.completed is True
        assert result.final_state == ExecutorState.STOPPED
        assert result.error is None

    async def test_job_metadata_status_completed(self, tmp_path: Path) -> None:
        _, result = await _run_job(tmp_path)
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
    tmp_path: Path,
    checkpoint_interval: int = 50,
    gcode_path: Path = SAMPLE_NC,
) -> tuple[StreamingJob, JobResult, _RecordingDisplay]:
    conn = _connection()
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

    return job, result, display


class TestStreamingJobDisplay:
    async def test_events_emitted_during_streaming(self, tmp_path: Path) -> None:
        _, result, display = await _run_job_with_display(tmp_path, checkpoint_interval=5)
        assert result.completed is True
        assert len(display.progress_events) > 0
        assert display.complete_event is not None
        assert display.closed is True

    async def test_progress_total_is_sendable_count(self, tmp_path: Path) -> None:
        from sentinel.display import ProgressEvent

        _, result, display = await _run_job_with_display(tmp_path)
        progress_events = [e for e in display.progress_events if isinstance(e, ProgressEvent)]
        assert len(progress_events) > 0
        for event in progress_events:
            assert event.total_lines == 20

    async def test_complete_event_final_state_is_string(self, tmp_path: Path) -> None:
        from sentinel.display import CompleteEvent

        _, _, display = await _run_job_with_display(tmp_path)
        assert isinstance(display.complete_event, CompleteEvent)
        assert isinstance(display.complete_event.final_state, str)
        assert display.complete_event.final_state == "stopped"

    async def test_display_close_called_on_success(self, tmp_path: Path) -> None:
        _, _, display = await _run_job_with_display(tmp_path)
        assert display.closed is True

    async def test_default_display_is_null_display(self, tmp_path: Path) -> None:
        from sentinel.display import NullDisplay

        conn = _connection()
        config = _make_config(tmp_path)
        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )
        assert isinstance(job._display, NullDisplay)


    async def test_checkpoint_events_emitted(self, tmp_path: Path) -> None:
        _, result, display = await _run_job_with_display(tmp_path, checkpoint_interval=5)
        assert result.completed is True
        assert len(display.checkpoint_events) > 0

    async def test_checkpoint_event_on_pause(self, tmp_path: Path) -> None:
        conn = _connection("Hold:0")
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


        assert result.final_state == ExecutorState.PAUSED
        from sentinel.display import CheckpointEvent

        pause_checkpoints = [
            e for e in display.checkpoint_events if isinstance(e, CheckpointEvent) and e.event == "pause"
        ]
        assert len(pause_checkpoints) >= 1

    async def test_operation_labels_emitted(self, tmp_path: Path) -> None:
        with_labels = FIXTURES_DIR / "with_labels.nc"
        _, result, display = await _run_job_with_display(tmp_path, gcode_path=with_labels)
        assert result.completed is True
        assert "profile_outline" in display.operation_labels
        assert "pocket_3" in display.operation_labels

    async def test_natural_language_comments_not_emitted(self, tmp_path: Path) -> None:
        with_labels = FIXTURES_DIR / "with_labels.nc"
        _, result, display = await _run_job_with_display(tmp_path, gcode_path=with_labels)
        assert result.completed is True
        for label in display.operation_labels:
            assert " " not in label

    def test_cli_accepts_quiet_flag(self, sample_gcode: Path) -> None:
        from sentinel.cli import _build_parser

        parser = _build_parser()
        args = parser.parse_args(["run", "--quiet", str(sample_gcode)])
        assert args.quiet is True
