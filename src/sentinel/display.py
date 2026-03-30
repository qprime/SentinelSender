from __future__ import annotations

from dataclasses import dataclass
from typing import Protocol


@dataclass(frozen=True)
class ProgressEvent:
    lines_sent: int
    total_lines: int
    lines_acked: int
    feed_rate: float
    spindle_speed: float
    spindle_state: str


@dataclass(frozen=True)
class PositionEvent:
    state: str
    work_x: float | None
    work_y: float | None
    work_z: float | None
    machine_x: float | None
    machine_y: float | None
    machine_z: float | None


@dataclass(frozen=True)
class CheckpointEvent:
    path: str
    line_number: int
    event: str


@dataclass(frozen=True)
class PowerEvent:
    state: str


@dataclass(frozen=True)
class CompleteEvent:
    job_id: str
    lines_sent: int
    lines_acked: int
    completed: bool
    final_state: str
    error: str | None


class Display(Protocol):
    def on_progress(self, event: ProgressEvent) -> None: ...
    def on_position(self, event: PositionEvent) -> None: ...
    def on_checkpoint(self, event: CheckpointEvent) -> None: ...
    def on_power(self, event: PowerEvent) -> None: ...
    def on_operation(self, label: str) -> None: ...
    def on_complete(self, event: CompleteEvent) -> None: ...
    def close(self) -> None: ...


class NullDisplay:
    def on_progress(self, event: ProgressEvent) -> None:
        pass

    def on_position(self, event: PositionEvent) -> None:
        pass

    def on_checkpoint(self, event: CheckpointEvent) -> None:
        pass

    def on_power(self, event: PowerEvent) -> None:
        pass

    def on_operation(self, label: str) -> None:
        pass

    def on_complete(self, event: CompleteEvent) -> None:
        pass

    def close(self) -> None:
        pass
