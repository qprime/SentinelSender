from __future__ import annotations

from dataclasses import dataclass, field

from sentinel.executor.grbl import GrblConnection
from sentinel.executor.state_machine import ExecutorState, StateMachine
from sentinel.parser.gcode import GCodeLine
from sentinel.parser.modal_state import ModalState


@dataclass
class SendProgress:
    total_lines: int = 0
    lines_sent: int = 0
    lines_acknowledged: int = 0
    current_modal_state: ModalState = field(default_factory=ModalState)
    acknowledged_buffer: list[str] = field(default_factory=list)
    buffer_size: int = 100

    def record_ack(self, line: str) -> None:
        self.lines_acknowledged += 1
        self.acknowledged_buffer.append(line)
        if len(self.acknowledged_buffer) > self.buffer_size:
            self.acknowledged_buffer.pop(0)


class Sender:
    def __init__(self, connection: GrblConnection, state_machine: StateMachine, buffer_size: int = 100) -> None:
        self._conn = connection
        self._sm = state_machine
        self._progress = SendProgress(buffer_size=buffer_size)
        self._lines: list[GCodeLine] = []
        self._wire_to_file: list[int] = []
        self._sendable_count: int = 0

    @property
    def progress(self) -> SendProgress:
        return self._progress

    def prepare(self, lines: list[GCodeLine]) -> None:
        self._lines = lines
        self._wire_to_file = []
        self._sendable_count = sum(1 for line in lines if not line.is_comment)
        self._progress.total_lines = len(lines)
        self._progress.lines_sent = 0
        self._progress.lines_acknowledged = 0
        self._sm.transition(ExecutorState.RUNNING)

    def send_next(self) -> GCodeLine | None:
        if not self._sm.can_send:
            return None
        if self._progress.lines_sent >= self._progress.total_lines:
            return None

        line = self._lines[self._progress.lines_sent]
        if line.is_comment:
            self._progress.lines_sent += 1
            return line

        encoded = (line.raw.strip() + "\n").encode("ascii")
        if len(encoded) > self._conn.buffer_available:
            return None

        self._wire_to_file.append(self._progress.lines_sent)
        self._conn.send_line(line.raw)
        self._progress.lines_sent += 1
        return line

    def process_response(self) -> str:
        response = self._conn.read_response()
        if response.startswith("ok"):
            wire_idx = self._progress.lines_acknowledged
            if wire_idx < len(self._wire_to_file):
                file_idx = self._wire_to_file[wire_idx]
                acknowledged_line = self._lines[file_idx]
                from sentinel.parser.gcode import update_modal_state

                self._progress.current_modal_state = update_modal_state(
                    self._progress.current_modal_state, acknowledged_line
                )
                self._progress.record_ack(acknowledged_line.raw)
        return response

    @property
    def last_acknowledged_file_line(self) -> int:
        wire_idx = self._progress.lines_acknowledged - 1
        if wire_idx < 0 or wire_idx >= len(self._wire_to_file):
            return 0
        return self._wire_to_file[wire_idx]

    @property
    def sendable_count(self) -> int:
        return self._sendable_count

    @property
    def is_complete(self) -> bool:
        return self._progress.lines_acknowledged >= self._sendable_count
