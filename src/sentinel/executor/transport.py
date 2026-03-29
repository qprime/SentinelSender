from __future__ import annotations

import select
import socket
from typing import IO


class TcpSerialAdapter:
    def __init__(self, host: str, port: int) -> None:
        self._socket = socket.create_connection((host, port))
        self._socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self._rfile: IO[bytes] = self._socket.makefile("rb")

    def write(self, data: bytes) -> int:
        self._socket.sendall(data)
        return len(data)

    def readline(self) -> bytes:
        return self._rfile.readline()

    def read(self, size: int = 1) -> bytes:
        return self._rfile.read(size)

    @property
    def in_waiting(self) -> int:
        readable, _, _ = select.select([self._socket], [], [], 0)
        if not readable:
            return 0
        data = self._socket.recv(4096, socket.MSG_PEEK)
        return len(data)

    def close(self) -> None:
        self._rfile.close()
        self._socket.close()

    def flush(self) -> None:
        pass
