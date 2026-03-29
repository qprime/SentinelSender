from __future__ import annotations

import asyncio
import logging
import sys

from grblsim.buffer import RxBuffer
from grblsim.controller import BANNER, GrblController
from grblsim.interpreter import interpret
from grblsim.realtime import dispatch

logger = logging.getLogger("grblsim")

_WAKE_BYTES = frozenset({0x0D, 0x0A})


class SimulatorServer:
    def __init__(
        self,
        host: str = "localhost",
        port: int = 5007,
        report_mode: int = 2,
        response_delay_ms: int = 0,
        verbose: bool = False,
        envelope: tuple[float, float, float, float, float, float] | None = None,
    ) -> None:
        self._host = host
        self._port = port
        self._report_mode = report_mode
        self._response_delay_ms = response_delay_ms
        self._verbose = verbose
        self._envelope = envelope
        self._active_connection: asyncio.StreamWriter | None = None
        self._server: asyncio.Server | None = None

    async def start(self) -> None:
        self._server = await asyncio.start_server(
            self._handle_connection,
            self._host,
            self._port,
        )
        addrs = ", ".join(str(s.getsockname()) for s in self._server.sockets)
        logger.info("grblsim listening on %s", addrs)

    async def serve_forever(self) -> None:
        if self._server is None:
            await self.start()
        assert self._server is not None
        async with self._server:
            await self._server.serve_forever()

    async def stop(self) -> None:
        if self._server is not None:
            self._server.close()
            await self._server.wait_closed()

    async def _handle_connection(
        self,
        reader: asyncio.StreamReader,
        writer: asyncio.StreamWriter,
    ) -> None:
        peer = writer.get_extra_info("peername")

        if self._active_connection is not None:
            writer.write(b"error: only one connection allowed\r\n")
            await writer.drain()
            writer.close()
            await writer.wait_closed()
            logger.warning("rejected connection from %s (already connected)", peer)
            return

        self._active_connection = writer
        logger.info("connection from %s", peer)

        controller = GrblController(report_mode=self._report_mode)
        if self._envelope is not None:
            controller.position.set_envelope(*self._envelope)
        rx_buffer = RxBuffer()
        waking = True

        banner = f"{BANNER}\r\n"
        writer.write(banner.encode("ascii"))
        await writer.drain()
        if self._verbose:
            self._log_bytes("TX", banner.encode("ascii"))

        try:
            await self._read_loop(reader, writer, controller, rx_buffer, waking)
        except (asyncio.CancelledError, ConnectionError, OSError):
            pass
        finally:
            self._active_connection = None
            logger.info("disconnected %s", peer)
            writer.close()
            await writer.wait_closed()

    async def _read_loop(
        self,
        reader: asyncio.StreamReader,
        writer: asyncio.StreamWriter,
        controller: GrblController,
        rx_buffer: RxBuffer,
        waking: bool,
    ) -> None:
        while True:
            raw = await reader.read(4096)
            if not raw:
                break

            if self._verbose:
                self._log_bytes("RX", raw)

            remaining, realtime_codes = RxBuffer.extract_realtime(raw)

            for code in realtime_codes:
                dispatch(controller, code)

            if waking:
                remaining, waking = self._consume_wake_bytes(remaining)

            if remaining:
                rx_buffer.feed(remaining)

            while rx_buffer.has_line():
                line = rx_buffer.dequeue_line().rstrip("\n")
                if not line:
                    controller.execute(interpret(""))
                else:
                    parsed = interpret(line)
                    if self._response_delay_ms > 0:
                        await asyncio.sleep(self._response_delay_ms / 1000.0)
                    controller.execute(parsed)

            await self._drain_responses(writer, controller)

    @staticmethod
    def _consume_wake_bytes(data: bytes) -> tuple[bytes, bool]:
        idx = 0
        while idx < len(data) and data[idx] in _WAKE_BYTES:
            idx += 1
        if idx == len(data):
            return b"", True
        return data[idx:], False

    async def _drain_responses(
        self,
        writer: asyncio.StreamWriter,
        controller: GrblController,
    ) -> None:
        for resp in controller.response_queue.drain():
            line = resp.payload + "\r\n"
            if self._verbose:
                self._log_bytes("TX", line.encode("ascii"))
            writer.write(line.encode("ascii"))
        await writer.drain()

    @staticmethod
    def _log_bytes(direction: str, data: bytes) -> None:
        display = data.decode("ascii", errors="replace").replace("\r", "\\r").replace("\n", "\\n")
        print(f"  {direction}: {display}", file=sys.stderr)
