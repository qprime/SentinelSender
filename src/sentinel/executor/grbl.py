from __future__ import annotations

import re
from dataclasses import dataclass
from typing import Protocol, runtime_checkable

STATE_PATTERN = re.compile(r"<(\w+(?::\d+)?)\|")
MPOS_PATTERN = re.compile(r"MPos:(-?\d+\.\d+),(-?\d+\.\d+),(-?\d+\.\d+)")
WPOS_PATTERN = re.compile(r"WPos:(-?\d+\.\d+),(-?\d+\.\d+),(-?\d+\.\d+)")
WCO_PATTERN = re.compile(r"WCO:(-?\d+\.\d+),(-?\d+\.\d+),(-?\d+\.\d+)")


@dataclass(frozen=True)
class Position:
    x: float
    y: float
    z: float

    def distance_to(self, other: Position) -> float:
        return float(((self.x - other.x) ** 2 + (self.y - other.y) ** 2 + (self.z - other.z) ** 2) ** 0.5)


@dataclass(frozen=True)
class MachineStatus:
    state: str
    machine_position: Position | None = None
    work_position: Position | None = None


@runtime_checkable
class SerialPort(Protocol):
    def write(self, data: bytes) -> int: ...
    def readline(self) -> bytes: ...
    def read(self, size: int = 1) -> bytes: ...
    @property
    def in_waiting(self) -> int: ...
    def close(self) -> None: ...
    def flush(self) -> None: ...


class GrblConnection:
    RX_BUFFER_SIZE = 128

    REALTIME_FEED_HOLD = b"!"
    REALTIME_RESUME = b"~"
    REALTIME_STATUS = b"?"
    REALTIME_RESET = b"\x18"

    def __init__(self, port: SerialPort) -> None:
        self._port = port
        self._buffer_used = 0
        self._pending_lines: list[str] = []
        self._last_wco: Position | None = None

    def connect(self) -> str:
        self._port.write(b"\r\n\r\n")
        response = self._read_until_idle()
        return response

    def send_line(self, line: str) -> None:
        encoded = (line.strip() + "\n").encode("ascii")
        if self._buffer_used + len(encoded) > self.RX_BUFFER_SIZE:
            raise BufferError(
                f"Would exceed GRBL RX buffer: {self._buffer_used} + {len(encoded)} > {self.RX_BUFFER_SIZE}"
            )
        self._port.write(encoded)
        self._buffer_used += len(encoded)
        self._pending_lines.append(line.strip())

    def read_response(self) -> str:
        response = self._port.readline().decode("ascii").strip()
        if (response.startswith("ok") or response.startswith("error")) and self._pending_lines:
            sent = self._pending_lines.pop(0)
            self._buffer_used -= len((sent + "\n").encode("ascii"))
        return response

    def query_status(self) -> MachineStatus | None:
        self._port.write(self.REALTIME_STATUS)
        response = self._port.readline().decode("ascii").strip()
        return self._parse_status(response)

    def feed_hold(self) -> None:
        self._port.write(self.REALTIME_FEED_HOLD)

    def resume(self) -> None:
        self._port.write(self.REALTIME_RESUME)

    def soft_reset(self) -> None:
        self._port.write(self.REALTIME_RESET)
        self._buffer_used = 0
        self._pending_lines.clear()

    @property
    def buffer_available(self) -> int:
        return self.RX_BUFFER_SIZE - self._buffer_used

    @property
    def pending_count(self) -> int:
        return len(self._pending_lines)

    def close(self) -> None:
        self._port.close()

    def _read_until_idle(self) -> str:
        lines: list[str] = []
        while True:
            line = self._port.readline().decode("ascii").strip()
            lines.append(line)
            if "Grbl" in line or not line:
                break
        return "\n".join(lines)

    def _parse_status(self, response: str) -> MachineStatus | None:
        state_match = STATE_PATTERN.search(response)
        if not state_match:
            return None

        mpos_match = MPOS_PATTERN.search(response)
        wpos_match = WPOS_PATTERN.search(response)

        if mpos_match is None and wpos_match is None:
            return None

        wco_match = WCO_PATTERN.search(response)
        if wco_match:
            self._last_wco = Position(
                float(wco_match.group(1)),
                float(wco_match.group(2)),
                float(wco_match.group(3)),
            )

        mpos = (
            Position(float(mpos_match.group(1)), float(mpos_match.group(2)), float(mpos_match.group(3)))
            if mpos_match
            else None
        )
        wpos = (
            Position(float(wpos_match.group(1)), float(wpos_match.group(2)), float(wpos_match.group(3)))
            if wpos_match
            else None
        )

        if wpos is None and mpos is not None and self._last_wco is not None:
            wpos = Position(
                mpos.x - self._last_wco.x,
                mpos.y - self._last_wco.y,
                mpos.z - self._last_wco.z,
            )

        return MachineStatus(
            state=state_match.group(1),
            machine_position=mpos,
            work_position=wpos,
        )
