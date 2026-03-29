from __future__ import annotations


REALTIME_CHARS = frozenset({0x3F, 0x21, 0x7E, 0x18})

CAPACITY = 128


class RxBuffer:
    def __init__(self) -> None:
        self._data = bytearray()
        self._used = 0

    @property
    def available(self) -> int:
        return CAPACITY - self._used

    def feed(self, data: bytes) -> None:
        if self._used + len(data) > CAPACITY:
            raise BufferError(f"RX buffer overflow: {self._used} + {len(data)} > {CAPACITY}")
        self._data.extend(data)
        self._used += len(data)

    def has_line(self) -> bool:
        return b"\n" in self._data

    def dequeue_line(self) -> str:
        idx = self._data.index(b"\n"[0])
        line_bytes = bytes(self._data[: idx + 1])
        del self._data[: idx + 1]
        self._used -= len(line_bytes)
        return line_bytes.decode("ascii")

    def clear(self) -> None:
        self._data.clear()
        self._used = 0

    @staticmethod
    def extract_realtime(data: bytes) -> tuple[bytes, list[int]]:
        realtime: list[int] = []
        remaining = bytearray()
        for b in data:
            if b in REALTIME_CHARS:
                realtime.append(b)
            else:
                remaining.append(b)
        return bytes(remaining), realtime
