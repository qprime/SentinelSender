from __future__ import annotations

import asyncio
import contextlib
import hashlib
import logging
import signal
import threading
from dataclasses import dataclass
from pathlib import Path

from sentinel.config import Config
from sentinel.executor.grbl import GrblConnection, MachineStatus
from sentinel.executor.sender import Sender
from sentinel.executor.state_machine import ExecutorState, StateMachine
from sentinel.journal.writer import JournalWriter
from sentinel.parser.gcode import parse_file
from sentinel.power.monitor import PowerMonitor, PowerState

logger = logging.getLogger(__name__)


def file_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(8192), b""):
            h.update(chunk)
    return f"sha256:{h.hexdigest()}"


@dataclass(frozen=True)
class JobResult:
    job_id: str
    lines_sent: int
    lines_acknowledged: int
    completed: bool
    final_state: ExecutorState
    error: str | None


class StreamingJob:
    def __init__(
        self,
        connection: GrblConnection,
        gcode_path: Path,
        config: Config,
        journal_dir: Path,
    ) -> None:
        self._conn = connection
        self._gcode_path = gcode_path
        self._config = config
        self._journal_dir = journal_dir

        self._sm = StateMachine()
        self._sender: Sender | None = None
        self._journal = JournalWriter(journal_dir, max_checkpoints=config.journal.max_checkpoints)
        self._job_id: str = ""

        self._serial_lock = threading.Lock()
        self._pause_event = threading.Event()
        self._shutdown_event = threading.Event()
        self._send_loop_done = threading.Event()
        self._loop: asyncio.AbstractEventLoop | None = None
        self._last_status: MachineStatus | None = None
        self._error: str | None = None

    @property
    def last_status(self) -> MachineStatus | None:
        return self._last_status

    async def run(self) -> JobResult:
        lines = parse_file(self._gcode_path)
        file_hash = file_sha256(self._gcode_path)

        self._job_id = self._journal.start_job(
            file_path=str(self._gcode_path),
            file_hash=file_hash,
            total_lines=len(lines),
        )

        self._sender = Sender(
            self._conn,
            self._sm,
            buffer_size=self._config.journal.buffer_size,
        )

        await asyncio.to_thread(self._conn.connect)

        self._sender.prepare(lines)

        status_task = asyncio.create_task(self._status_loop())
        power_task = asyncio.create_task(self._power_loop())

        self._loop = asyncio.get_running_loop()
        loop = self._loop
        original_sigint = signal.getsignal(signal.SIGINT)
        sigint_count = 0

        def _sigint_handler(sig: int, frame: object) -> None:
            nonlocal sigint_count
            sigint_count += 1
            if sigint_count == 1:
                loop.call_soon_threadsafe(asyncio.ensure_future, self.pause())
            else:
                loop.call_soon_threadsafe(loop.stop)

        try:
            signal.signal(signal.SIGINT, _sigint_handler)
            await asyncio.to_thread(self._send_loop)
        except Exception as exc:
            self._error = str(exc)
        finally:
            signal.signal(signal.SIGINT, original_sigint)
            status_task.cancel()
            power_task.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await status_task
            with contextlib.suppress(asyncio.CancelledError):
                await power_task

        completed = self._sender.is_complete
        if completed:
            self._sm.transition(ExecutorState.STOPPING)
            self._sm.transition(ExecutorState.STOPPED)
            self._journal.complete_job(self._job_id)
        elif self._pause_event.is_set() and self._sm.is_running:
            await self._do_pause()

        return JobResult(
            job_id=self._job_id,
            lines_sent=self._sender.progress.lines_sent,
            lines_acknowledged=self._sender.progress.lines_acknowledged,
            completed=completed,
            final_state=self._sm.state,
            error=self._error,
        )

    async def pause(self) -> None:
        if not self._sm.is_running:
            return
        self._pause_event.set()
        await self._do_pause()

    async def _do_pause(self) -> None:
        if not self._sm.is_running:
            return

        with self._serial_lock:
            self._conn.feed_hold()

        hold_status = None
        for _ in range(40):
            await asyncio.sleep(0.05)
            status = await asyncio.to_thread(self._query_status_locked)
            if status and status.state in ("Hold:0", "Idle"):
                hold_status = status
                break

        if hold_status:
            self._last_status = hold_status

        self._sm.transition(ExecutorState.PAUSED)
        self._write_checkpoint("pause")

    def _send_loop(self) -> None:
        assert self._sender is not None
        checkpoint_interval = self._config.journal.checkpoint_interval
        acks_since_checkpoint = 0

        try:
            while not self._sender.is_complete:
                if self._pause_event.wait(timeout=0) or self._shutdown_event.is_set():
                    return

                with self._serial_lock:
                    sent = self._sender.send_next()
                    if sent is not None and not sent.is_comment:
                        response = self._sender.process_response()
                        if response.startswith("error"):
                            self._error = response
                            return
                        acks_since_checkpoint += 1

                if acks_since_checkpoint >= checkpoint_interval:
                    self._write_checkpoint("checkpoint")
                    acks_since_checkpoint = 0
        finally:
            self._send_loop_done.set()

    async def _status_loop(self) -> None:
        while True:
            status = await asyncio.to_thread(self._query_status_locked)
            if status:
                self._last_status = status
            await asyncio.sleep(0.25)

    def _query_status_locked(self) -> MachineStatus | None:
        with self._serial_lock:
            return self._conn.query_status()

    def _create_power_monitor(self) -> PowerMonitor:
        threshold = self._config.power.critical_threshold_seconds
        if self._config.power.monitor_type == "nut":
            from sentinel.power.nut import NutPowerMonitor

            return NutPowerMonitor(
                ups_name=self._config.power.nut_ups_name,
                on_state_change=self._on_power_change,
                critical_threshold_seconds=threshold,
            )
        return PowerMonitor(
            on_state_change=self._on_power_change,
            critical_threshold_seconds=threshold,
        )

    async def _power_loop(self) -> None:
        monitor = self._create_power_monitor()
        await monitor.poll()

    def _on_power_change(self, state: PowerState) -> None:
        logger.info("Power state: %s", state.value)
        if state == PowerState.CRITICAL:
            logger.warning("Power CRITICAL — initiating emergency shutdown")
            if self._loop:
                self._loop.call_soon_threadsafe(
                    asyncio.ensure_future,
                    self._emergency_shutdown(),
                )
        elif state == PowerState.WARNING:
            logger.warning("Power WARNING")
            self._journal_power_event("power_warning")
        elif state == PowerState.RESTORED:
            logger.info("Power RESTORED")
            self._journal_power_event("power_restored")

    def _journal_power_event(self, event: str) -> None:
        if self._sender and self._sm.is_running:
            self._write_checkpoint(event)

    async def _emergency_shutdown(self) -> None:
        if not self._sm.is_running:
            return

        self._shutdown_event.set()
        self._conn.feed_hold()

        hold_status = None
        for _ in range(40):
            await asyncio.sleep(0.05)
            status = await asyncio.to_thread(self._query_status_locked)
            if status and status.state in ("Hold:0", "Idle"):
                hold_status = status
                break

        if hold_status:
            self._last_status = hold_status

        self._sm.transition(ExecutorState.PAUSED)
        self._write_checkpoint("power_critical")

        await asyncio.to_thread(self._send_loop_done.wait, 2.0)

        safe_z = self._config.safety.safe_z_height
        try:
            self._conn.resume()
            await self._wait_for_state("Idle", "Run")

            with self._serial_lock:
                self._conn.send_line(f"G0 Z{safe_z}")
                self._conn.read_response()
            await self._wait_for_state("Idle")
        except Exception:
            logger.warning("Safe Z retract failed — skipping")

        try:
            with self._serial_lock:
                self._conn.send_line("M5")
                self._conn.read_response()
        except Exception:
            logger.warning("Spindle off failed")

        logger.info("Emergency shutdown complete — exiting")
        import sys

        sys.exit(1)

    async def _wait_for_state(self, *targets: str) -> None:
        for _ in range(80):
            await asyncio.sleep(0.05)
            status = await asyncio.to_thread(self._query_status_locked)
            if status and status.state in targets:
                return

    def _write_checkpoint(self, event: str) -> None:
        assert self._sender is not None
        progress = self._sender.progress

        status = self._last_status
        mpos = status.machine_position if status else None
        wpos = status.work_position if status else None

        file_line = self._sender.last_acknowledged_file_line

        self._journal.write_checkpoint(
            job_id=self._job_id,
            line_number=file_line,
            machine_position=mpos,
            work_position=wpos,
            modal_state=progress.current_modal_state,
            buffer_state=list(progress.acknowledged_buffer),
            event=event,
        )
