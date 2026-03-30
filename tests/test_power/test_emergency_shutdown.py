from __future__ import annotations

import asyncio
import json
from pathlib import Path
from unittest.mock import MagicMock, patch

from sentinel.config import Config, JournalConfig, PowerConfig, SafetyConfig
from sentinel.executor.grbl import GrblConnection
from sentinel.executor.sender import Sender
from sentinel.executor.state_machine import ExecutorState
from sentinel.executor.streaming import StreamingJob
from sentinel.parser.gcode import parse_file
from sentinel.power.monitor import PowerState

FIXTURES_DIR = Path(__file__).parent.parent.parent / "fixtures"
SAMPLE_NC = FIXTURES_DIR / "sample.nc"


def _make_config(tmp_path: Path) -> Config:
    return Config(
        journal=JournalConfig(
            directory=tmp_path / "journals",
            checkpoint_interval=1000,
            max_checkpoints=10,
            buffer_size=100,
        ),
        power=PowerConfig(monitor_type="none"),
        safety=SafetyConfig(safe_z_height=15.0),
    )


class TestEmergencyShutdownSequence:
    async def test_shutdown_wiring_from_power_change(self, tmp_path: Path) -> None:
        config = _make_config(tmp_path)
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)

        banner = [b"", b"Grbl 1.1h\r\n"]
        ok = b"ok\r\n"

        response_queue: list[bytes] = list(banner)

        def readline() -> bytes:
            if response_queue:
                return response_queue.pop(0)
            return ok

        def write(data: bytes) -> int:
            return len(data)

        port.readline.side_effect = readline
        port.write.side_effect = write

        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        with patch.object(job, "_emergency_shutdown") as mock_shutdown:
            shutdown_called = asyncio.Event()

            async def fake_shutdown() -> None:
                shutdown_called.set()

            mock_shutdown.side_effect = fake_shutdown

            async def trigger_critical() -> None:
                await asyncio.sleep(0.1)
                job._on_power_change(PowerState.CRITICAL)
                await shutdown_called.wait()
                job._pause_event.set()

            task = asyncio.create_task(trigger_critical())
            await job.run()
            await task

            mock_shutdown.assert_called_once()

    async def test_shutdown_executes_full_pw2_sequence(self, tmp_path: Path) -> None:
        config = _make_config(tmp_path)
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)

        hold_status = b"<Hold:0|MPos:10.000,20.000,-5.000|WPos:5.000,15.000,-5.000>\r\n"
        run_status = b"<Run|MPos:10.000,20.000,5.000|WPos:5.000,15.000,5.000>\r\n"
        idle_status = b"<Idle|MPos:10.000,20.000,15.000|WPos:5.000,15.000,15.000>\r\n"

        phase = {"value": "hold_wait"}
        response_queue: list[bytes] = []

        def readline() -> bytes:
            if response_queue:
                return response_queue.pop(0)
            return b"ok\r\n"

        def write(data: bytes) -> int:
            if data == b"?":
                if phase["value"] == "hold_wait":
                    response_queue.append(hold_status)
                elif phase["value"] == "resume_wait":
                    response_queue.append(run_status)
                    phase["value"] = "retract_wait"
                elif phase["value"] in ("retract_wait", "done"):
                    response_queue.append(idle_status)
            elif data == b"~":
                phase["value"] = "resume_wait"
            return len(data)

        port.readline.side_effect = readline
        port.write.side_effect = write

        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        lines = parse_file(SAMPLE_NC)
        job._job_id = job._journal.start_job(
            file_path=str(SAMPLE_NC),
            file_hash="sha256:test",
            total_lines=len(lines),
        )
        job._sender = Sender(conn, job._sm, buffer_size=100)
        job._sender.prepare(lines)
        job._send_loop_done.set()

        with patch("sys.exit") as mock_exit:
            await job._emergency_shutdown()

        writes = [c.args[0] for c in port.write.call_args_list]

        assert b"!" in writes
        assert b"?" in writes
        assert b"~" in writes

        feed_hold_idx = writes.index(b"!")
        resume_idx = writes.index(b"~")
        assert feed_hold_idx < resume_idx

        retract_writes = [w for w in writes if w.startswith(b"G0 Z")]
        assert len(retract_writes) == 1
        assert b"G0 Z15.0\n" in retract_writes

        m5_writes = [w for w in writes if w.startswith(b"M5")]
        assert len(m5_writes) == 1

        retract_idx = writes.index(retract_writes[0])
        m5_idx = writes.index(m5_writes[0])
        assert resume_idx < retract_idx < m5_idx

        assert job._sm.state == ExecutorState.PAUSED

        job_dir = config.journal.directory / job._job_id
        latest = job_dir / "checkpoint_latest.json"
        data = json.loads(latest.resolve().read_text())
        assert data["event"] == "power_critical"
        assert data["work_position"] is not None

        mock_exit.assert_called_once_with(1)

    async def test_shutdown_skips_retract_on_alarm(self, tmp_path: Path) -> None:
        config = _make_config(tmp_path)
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)

        hold_status = b"<Hold:0|MPos:10.000,20.000,-5.000|WPos:5.000,15.000,-5.000>\r\n"
        alarm_status = b"<Alarm|MPos:10.000,20.000,-5.000|WPos:5.000,15.000,-5.000>\r\n"

        phase = {"value": "hold_wait"}
        response_queue: list[bytes] = []

        def readline() -> bytes:
            if response_queue:
                return response_queue.pop(0)
            return b"ok\r\n"

        def write(data: bytes) -> int:
            if data == b"?":
                if phase["value"] == "hold_wait":
                    response_queue.append(hold_status)
                else:
                    response_queue.append(alarm_status)
            elif data == b"~":
                phase["value"] = "alarm"
            elif data.startswith(b"G0 Z"):
                response_queue.append(b"error:9\r\n")
            return len(data)

        port.readline.side_effect = readline
        port.write.side_effect = write

        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        lines = parse_file(SAMPLE_NC)
        job._job_id = job._journal.start_job(
            file_path=str(SAMPLE_NC),
            file_hash="sha256:test",
            total_lines=len(lines),
        )
        job._sender = Sender(conn, job._sm, buffer_size=100)
        job._sender.prepare(lines)
        job._send_loop_done.set()

        with patch("sys.exit") as mock_exit:
            await job._emergency_shutdown()

        m5_writes = [c.args[0] for c in port.write.call_args_list if c.args[0].startswith(b"M5")]
        assert len(m5_writes) == 1

        mock_exit.assert_called_once_with(1)

    async def test_on_power_change_critical_triggers_shutdown(self) -> None:
        config = _make_config(Path("/tmp/test"))
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)

        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )
        job._loop = asyncio.get_running_loop()
        job._sm._state = ExecutorState.RUNNING

        shutdown_called = asyncio.Event()

        async def fake_shutdown() -> None:
            shutdown_called.set()

        with patch.object(job, "_emergency_shutdown", side_effect=fake_shutdown):
            job._on_power_change(PowerState.CRITICAL)
            await asyncio.sleep(0.05)
            assert shutdown_called.is_set()

    async def test_on_power_change_warning_does_not_trigger_shutdown(
        self,
    ) -> None:
        config = _make_config(Path("/tmp/test"))
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)

        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )
        job._loop = asyncio.get_running_loop()

        with patch.object(job, "_emergency_shutdown") as mock:
            job._on_power_change(PowerState.WARNING)
            await asyncio.sleep(0.05)
            mock.assert_not_called()


class TestHoldWaitTimeout:
    async def test_pause_completes_when_hold0_never_reported(self, tmp_path: Path) -> None:
        config = _make_config(tmp_path)
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)

        hold1_status = b"<Hold:1|MPos:10.000,20.000,-5.000|WPos:5.000,15.000,-5.000>\r\n"
        response_queue: list[bytes] = []

        def readline() -> bytes:
            if response_queue:
                return response_queue.pop(0)
            return b"ok\r\n"

        def write(data: bytes) -> int:
            if data == b"?":
                response_queue.append(hold1_status)
            return len(data)

        port.readline.side_effect = readline
        port.write.side_effect = write

        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        lines = parse_file(SAMPLE_NC)
        job._job_id = job._journal.start_job(
            file_path=str(SAMPLE_NC),
            file_hash="sha256:test",
            total_lines=len(lines),
        )
        job._sender = Sender(conn, job._sm, buffer_size=100)
        job._sender.prepare(lines)

        await job._do_pause()

        assert job._sm.state == ExecutorState.PAUSED
        job_dir = config.journal.directory / job._job_id
        latest = job_dir / "checkpoint_latest.json"
        assert latest.exists()

    async def test_emergency_shutdown_completes_on_timeout(self, tmp_path: Path) -> None:
        config = _make_config(tmp_path)
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)

        hold1_status = b"<Hold:1|MPos:10.000,20.000,-5.000|WPos:5.000,15.000,-5.000>\r\n"
        idle_status = b"<Idle|MPos:10.000,20.000,15.000|WPos:5.000,15.000,15.000>\r\n"

        phase = {"value": "hold_wait"}
        response_queue: list[bytes] = []

        def readline() -> bytes:
            if response_queue:
                return response_queue.pop(0)
            return b"ok\r\n"

        def write(data: bytes) -> int:
            if data == b"?":
                if phase["value"] == "hold_wait":
                    response_queue.append(hold1_status)
                else:
                    response_queue.append(idle_status)
            elif data == b"~":
                phase["value"] = "post_resume"
            return len(data)

        port.readline.side_effect = readline
        port.write.side_effect = write

        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        lines = parse_file(SAMPLE_NC)
        job._job_id = job._journal.start_job(
            file_path=str(SAMPLE_NC),
            file_hash="sha256:test",
            total_lines=len(lines),
        )
        job._sender = Sender(conn, job._sm, buffer_size=100)
        job._sender.prepare(lines)
        job._send_loop_done.set()

        with patch("sys.exit"):
            await job._emergency_shutdown()

        assert job._sm.state == ExecutorState.PAUSED
        job_dir = config.journal.directory / job._job_id
        latest = job_dir / "checkpoint_latest.json"
        data = json.loads(latest.resolve().read_text())
        assert data["event"] == "power_critical"


class TestPW5PowerEventJournal:
    async def test_warning_writes_checkpoint_when_running(self, tmp_path: Path) -> None:
        config = _make_config(tmp_path)
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)

        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        lines = parse_file(SAMPLE_NC)
        job._job_id = job._journal.start_job(
            file_path=str(SAMPLE_NC),
            file_hash="sha256:test",
            total_lines=len(lines),
        )
        job._sender = Sender(conn, job._sm, buffer_size=100)
        job._sender.prepare(lines)
        job._loop = asyncio.get_running_loop()

        with patch.object(job, "_emergency_shutdown"):
            job._on_power_change(PowerState.WARNING)

        job_dir = config.journal.directory / job._job_id
        latest = job_dir / "checkpoint_latest.json"
        data = json.loads(latest.resolve().read_text())
        assert data["event"] == "power_warning"

    async def test_restored_writes_checkpoint_when_running(self, tmp_path: Path) -> None:
        config = _make_config(tmp_path)
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)

        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        lines = parse_file(SAMPLE_NC)
        job._job_id = job._journal.start_job(
            file_path=str(SAMPLE_NC),
            file_hash="sha256:test",
            total_lines=len(lines),
        )
        job._sender = Sender(conn, job._sm, buffer_size=100)
        job._sender.prepare(lines)
        job._loop = asyncio.get_running_loop()

        job._on_power_change(PowerState.RESTORED)

        job_dir = config.journal.directory / job._job_id
        latest = job_dir / "checkpoint_latest.json"
        data = json.loads(latest.resolve().read_text())
        assert data["event"] == "power_restored"

    def test_warning_skipped_when_no_sender(self, tmp_path: Path) -> None:
        config = _make_config(tmp_path)
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)

        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )

        job._on_power_change(PowerState.WARNING)


class TestPowerMonitorConfig:
    def test_default_config_creates_base_monitor(self, tmp_path: Path) -> None:
        config = _make_config(tmp_path)
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)
        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )
        from sentinel.power.monitor import PowerMonitor

        monitor = job._create_power_monitor()
        assert type(monitor) is PowerMonitor

    def test_nut_config_creates_nut_monitor(self, tmp_path: Path) -> None:
        config = Config(
            journal=JournalConfig(directory=tmp_path / "journals"),
            power=PowerConfig(monitor_type="nut", nut_ups_name="myups"),
        )
        port = MagicMock()
        port.in_waiting = 0
        conn = GrblConnection(port)
        job = StreamingJob(
            connection=conn,
            gcode_path=SAMPLE_NC,
            config=config,
            journal_dir=config.journal.directory,
        )
        from sentinel.power.nut import NutPowerMonitor

        monitor = job._create_power_monitor()
        assert isinstance(monitor, NutPowerMonitor)
