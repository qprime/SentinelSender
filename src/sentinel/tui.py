from __future__ import annotations

import sys
import time

from sentinel.display import (
    CheckpointEvent,
    CompleteEvent,
    PositionEvent,
    PowerEvent,
    ProgressEvent,
)

HIDE_CURSOR = "\033[?25l"
SHOW_CURSOR = "\033[?25h"
MOVE_UP = "\033[{}A"
CLEAR_LINE = "\033[2K"

DISPLAY_LINES = 10
PLAIN_RENDER_INTERVAL = 5.0


class TerminalDisplay:
    def __init__(self, filename: str = "") -> None:
        self._filename = filename
        self._is_tty = sys.stdout.isatty()
        self._start_time = time.monotonic()
        self._lines_written = 0
        self._last_plain_render: float = 0.0

        self._progress: ProgressEvent | None = None
        self._position: PositionEvent | None = None
        self._operation: str | None = None
        self._checkpoint_path: str | None = None
        self._checkpoint_line: int = 0
        self._checkpoint_time: float = 0.0
        self._power_state: str = "NORMAL"
        self._complete: CompleteEvent | None = None

    def on_progress(self, event: ProgressEvent) -> None:
        self._progress = event
        self._render()

    def on_position(self, event: PositionEvent) -> None:
        self._position = event
        self._render()

    def on_checkpoint(self, event: CheckpointEvent) -> None:
        self._checkpoint_path = event.path.rsplit("/", 1)[-1] if "/" in event.path else event.path
        self._checkpoint_line = event.line_number
        self._checkpoint_time = time.monotonic()

    def on_power(self, event: PowerEvent) -> None:
        self._power_state = event.state.upper()

    def on_operation(self, label: str) -> None:
        self._operation = label

    def on_complete(self, event: CompleteEvent) -> None:
        self._complete = event

    def close(self) -> None:
        if not self._is_tty:
            return
        if self._complete:
            self._render_final()
        sys.stdout.write(SHOW_CURSOR)
        sys.stdout.write("\n")
        sys.stdout.flush()

    def _render(self) -> None:
        if not self._is_tty:
            self._render_plain()
            return
        self._render_tty()

    def _render_plain(self) -> None:
        if not self._progress:
            return
        now = time.monotonic()
        if now - self._last_plain_render < PLAIN_RENDER_INTERVAL:
            return
        self._last_plain_render = now
        p = self._progress
        pct = (p.lines_acked * 100 // p.total_lines) if p.total_lines > 0 else 0
        sys.stdout.write(f"Progress: {p.lines_acked}/{p.total_lines} ({pct}%)\n")
        sys.stdout.flush()

    def _render_tty(self) -> None:
        if self._lines_written > 0:
            sys.stdout.write(MOVE_UP.format(self._lines_written))

        sys.stdout.write(HIDE_CURSOR)

        lines: list[str] = []

        lines.append(f"sentinel-send \u2500 {self._filename}")
        lines.append("\u2501" * 50)

        p = self._progress
        if p and p.total_lines > 0:
            pct = p.lines_acked * 100 // p.total_lines
            bar_width = 25
            filled = p.lines_acked * bar_width // p.total_lines
            bar = "\u2588" * filled + "\u2591" * (bar_width - filled)
            lines.append(f" Progress   {bar}  {p.lines_acked}/{p.total_lines}  {pct}%")
        else:
            lines.append(" Progress   waiting...")

        op_label = f"({self._operation})" if self._operation else "\u2014"
        lines.append(f" Operation  {op_label}")

        pos = self._position
        if pos:
            use_wpos = pos.work_x is not None
            x = pos.work_x if use_wpos else pos.machine_x
            y = pos.work_y if use_wpos else pos.machine_y
            z = pos.work_z if use_wpos else pos.machine_z
            x_str = f"{x:.3f}" if x is not None else "?"
            y_str = f"{y:.3f}" if y is not None else "?"
            z_str = f"{z:.3f}" if z is not None else "?"
            state_tag = f"[{pos.state}]"
            mpos_tag = "" if use_wpos else " [MPos]"
            lines.append(f" Position   X: {x_str}  Y: {y_str}  Z: {z_str}   {state_tag}{mpos_tag}")
        else:
            lines.append(" Position   \u2014")

        if p:
            lines.append(f" Feed       F{p.feed_rate:g}  S{p.spindle_speed:g}  {p.spindle_state}")
        else:
            lines.append(" Feed       \u2014")

        elapsed = time.monotonic() - self._start_time
        elapsed_str = _format_duration(elapsed)
        eta_str = "--:--"
        if p and p.lines_acked > 0 and p.total_lines > 0:
            remaining = p.total_lines - p.lines_acked
            eta_seconds = elapsed * remaining / p.lines_acked
            eta_str = _format_duration(eta_seconds)
        lines.append(f" Elapsed    {elapsed_str}  ETA {eta_str}")

        lines.append("")

        if self._checkpoint_path:
            ago = time.monotonic() - self._checkpoint_time
            lines.append(f" Journal    {self._checkpoint_path} @ line {self._checkpoint_line}   {ago:.0f}s ago")
        else:
            lines.append(" Journal    \u2014")

        power_indicator = "\u25cf"
        lines.append(f" Power      {power_indicator} {self._power_state}")

        lines.append("\u2501" * 50)

        for line in lines:
            sys.stdout.write(CLEAR_LINE + line + "\n")

        self._lines_written = len(lines)
        sys.stdout.flush()

    def _render_final(self) -> None:
        assert self._complete is not None
        c = self._complete
        elapsed = time.monotonic() - self._start_time

        if self._lines_written > 0:
            sys.stdout.write(MOVE_UP.format(self._lines_written))
            for _ in range(self._lines_written):
                sys.stdout.write(CLEAR_LINE + "\n")
            sys.stdout.write(MOVE_UP.format(self._lines_written))

        status = "COMPLETED" if c.completed else "STOPPED"
        if c.error:
            status = f"ERROR: {c.error}"

        sys.stdout.write(CLEAR_LINE + f"sentinel-send \u2500 {self._filename}\n")
        sys.stdout.write(CLEAR_LINE + f"  Status: {status}\n")
        sys.stdout.write(CLEAR_LINE + f"  Lines: {c.lines_acked}/{c.lines_sent} acknowledged\n")
        sys.stdout.write(CLEAR_LINE + f"  Time: {_format_duration(elapsed)}\n")
        sys.stdout.flush()
        self._lines_written = 4


def _format_duration(seconds: float) -> str:
    m, s = divmod(int(seconds), 60)
    if m >= 60:
        h, m = divmod(m, 60)
        return f"{h}:{m:02d}:{s:02d}"
    return f"{m}:{s:02d}"
