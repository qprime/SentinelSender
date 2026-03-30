from __future__ import annotations

import dataclasses
import io
import sys
from unittest.mock import patch

import pytest

from sentinel.display import (
    CheckpointEvent,
    CompleteEvent,
    Display,
    NullDisplay,
    PositionEvent,
    PowerEvent,
    ProgressEvent,
)
from sentinel.tui import TerminalDisplay


class TestDisplayEvents:
    def test_progress_event_frozen(self) -> None:
        event = ProgressEvent(
            lines_sent=10, total_lines=100, lines_acked=5, feed_rate=1000.0, spindle_speed=18000.0, spindle_state="M3"
        )
        with pytest.raises(dataclasses.FrozenInstanceError):
            event.lines_sent = 20  # type: ignore[misc]

    def test_position_event_frozen(self) -> None:
        event = PositionEvent(
            state="Run", work_x=1.0, work_y=2.0, work_z=3.0, machine_x=1.5, machine_y=2.5, machine_z=3.5
        )
        with pytest.raises(dataclasses.FrozenInstanceError):
            event.state = "Idle"  # type: ignore[misc]

    def test_checkpoint_event_frozen(self) -> None:
        event = CheckpointEvent(path="/tmp/ckpt.json", line_number=42, event="checkpoint")
        with pytest.raises(dataclasses.FrozenInstanceError):
            event.path = "/other"  # type: ignore[misc]

    def test_complete_event_frozen(self) -> None:
        event = CompleteEvent(
            job_id="abc", lines_sent=10, lines_acked=10, completed=True, final_state="stopped", error=None
        )
        with pytest.raises(dataclasses.FrozenInstanceError):
            event.completed = False  # type: ignore[misc]

    def test_null_display_satisfies_protocol(self) -> None:
        display: Display = NullDisplay()
        display.on_progress(ProgressEvent(0, 0, 0, 0.0, 0.0, "M5"))
        display.on_position(PositionEvent("Idle", None, None, None, None, None, None))
        display.on_checkpoint(CheckpointEvent("p", 0, "e"))
        display.on_power(PowerEvent("normal"))
        display.on_operation("test")
        display.on_complete(CompleteEvent("id", 0, 0, True, "stopped", None))
        display.close()


class TestTerminalDisplay:
    def _make_progress(self, sent: int = 50, total: int = 100, acked: int = 40) -> ProgressEvent:
        return ProgressEvent(
            lines_sent=sent,
            total_lines=total,
            lines_acked=acked,
            feed_rate=2500.0,
            spindle_speed=18000.0,
            spindle_state="M3",
        )

    def test_on_progress_updates_state(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = False
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display.on_progress(self._make_progress())
        assert "40/100" in buf.getvalue()

    def test_on_position_updates_position(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        event = PositionEvent(
            state="Run", work_x=10.0, work_y=20.0, work_z=-5.0, machine_x=10.5, machine_y=20.5, machine_z=-4.5
        )
        display.on_position(event)
        assert display._position is not None
        assert display._position.state == "Run"

    def test_on_position_mpos_fallback(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = False
        display.on_progress(self._make_progress())
        event = PositionEvent(
            state="Run", work_x=None, work_y=None, work_z=None, machine_x=10.0, machine_y=20.0, machine_z=-5.0
        )
        display._position = event
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display._render_tty()

    def test_on_checkpoint_records_latest(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display.on_checkpoint(
            CheckpointEvent(path="/tmp/journals/abc/checkpoint_001.json", line_number=42, event="checkpoint")
        )
        assert display._checkpoint_path == "checkpoint_001.json"
        assert display._checkpoint_line == 42

    def test_on_operation_stores_label(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display.on_operation("profile_outline")
        assert display._operation == "profile_outline"

    def test_on_power_updates_state(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display.on_power(PowerEvent(state="warning"))
        assert display._power_state == "WARNING"

    def test_on_complete_stores_result(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        event = CompleteEvent(
            job_id="abc", lines_sent=100, lines_acked=100, completed=True, final_state="stopped", error=None
        )
        display.on_complete(event)
        assert display._complete is not None
        assert display._complete.completed is True

    def test_close_restores_terminal(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = True
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display.close()
        output = buf.getvalue()
        assert "\033[?25h" in output

    def test_close_after_error(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = True
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display.close()

    def test_render_contains_progress(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = True
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display.on_progress(self._make_progress())
        output = buf.getvalue()
        assert "40/100" in output
        assert "40%" in output

    def test_render_progress_reaches_100(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = True
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display.on_progress(self._make_progress(sent=100, total=100, acked=100))
        assert "100%" in buf.getvalue()

    def test_render_contains_position(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = True
        display._progress = self._make_progress()
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display.on_position(
                PositionEvent(
                    state="Run",
                    work_x=245.3,
                    work_y=120.0,
                    work_z=-6.35,
                    machine_x=None,
                    machine_y=None,
                    machine_z=None,
                )
            )
        output = buf.getvalue()
        assert "245.300" in output
        assert "120.000" in output

    def test_render_contains_operation(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = True
        display._operation = "profile_outline"
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display.on_progress(self._make_progress())
        assert "(profile_outline)" in buf.getvalue()

    def test_render_contains_checkpoint(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = True
        display._progress = self._make_progress()
        display.on_checkpoint(CheckpointEvent(path="/tmp/ckpt_001.json", line_number=50, event="checkpoint"))
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display.on_progress(self._make_progress())
        assert "ckpt_001.json" in buf.getvalue()

    def test_render_isatty_false_fallback(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = False
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display.on_progress(self._make_progress())
        output = buf.getvalue()
        assert "40/100" in output
        assert "\033[" not in output

    def test_eta_zero_acked(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = True
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display.on_progress(self._make_progress(sent=5, total=100, acked=0))
        assert "--:--" in buf.getvalue()

    def test_on_operation_ignores_non_labels(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display.on_operation("profile_outline")
        assert display._operation == "profile_outline"
        display.on_operation("pocket_3")
        assert display._operation == "pocket_3"

    def test_plain_render_throttled(self) -> None:
        display = TerminalDisplay(filename="test.nc")
        display._is_tty = False
        buf = io.StringIO()
        with patch.object(sys, "stdout", buf):
            display.on_progress(self._make_progress(acked=10))
            display.on_progress(self._make_progress(acked=20))
            display.on_progress(self._make_progress(acked=30))
        lines = [line for line in buf.getvalue().strip().split("\n") if line]
        assert len(lines) == 1
