from __future__ import annotations

import asyncio
from collections.abc import AsyncGenerator
from pathlib import Path

import pytest

from grblsim.server import SimulatorServer
from sentinel.executor.grbl import GrblConnection, MachineStatus
from sentinel.executor.state_machine import StateMachine
from sentinel.executor.sender import Sender
from sentinel.executor.transport import TcpSerialAdapter
from sentinel.parser.gcode import parse_file


async def _start_server(report_mode: int = 2) -> tuple[SimulatorServer, int]:
    server = SimulatorServer(host="127.0.0.1", port=0, report_mode=report_mode)
    await server.start()
    assert server._server is not None
    port: int = server._server.sockets[0].getsockname()[1]
    return server, port


@pytest.fixture
async def simulator_port() -> AsyncGenerator[int]:
    server, port = await _start_server(report_mode=2)
    yield port
    await server.stop()


@pytest.fixture
async def grbl(simulator_port: int) -> AsyncGenerator[GrblConnection]:
    adapter = TcpSerialAdapter("127.0.0.1", simulator_port)
    conn = GrblConnection(adapter)
    yield conn
    await asyncio.to_thread(adapter.close)


async def _connect(grbl: GrblConnection) -> str:
    return await asyncio.to_thread(grbl.connect)


async def _send_and_read(grbl: GrblConnection, line: str) -> str:
    await asyncio.to_thread(grbl.send_line, line)
    return await asyncio.to_thread(grbl.read_response)


async def _query(grbl: GrblConnection) -> MachineStatus | None:
    return await asyncio.to_thread(grbl.query_status)


class TestConnectionLifecycle:
    async def test_connect_receives_banner(self, grbl: GrblConnection) -> None:
        response = await _connect(grbl)
        assert "Grbl" in response

    async def test_send_line_receives_ok(self, grbl: GrblConnection) -> None:
        await _connect(grbl)
        response = await _send_and_read(grbl, "G0 X10")
        assert response == "ok"

    async def test_query_status_returns_position(self, grbl: GrblConnection) -> None:
        await _connect(grbl)
        await _send_and_read(grbl, "G0 X10 Y20 Z-5")
        status = await _query(grbl)
        assert status is not None
        assert status.machine_position is not None
        assert status.machine_position.x == 10.0
        assert status.machine_position.y == 20.0
        assert status.machine_position.z == -5.0


class TestFeedHoldResume:
    async def test_feed_hold_and_resume(self, grbl: GrblConnection) -> None:
        await _connect(grbl)
        await _send_and_read(grbl, "G0 X10")
        await asyncio.to_thread(grbl.feed_hold)
        await asyncio.sleep(0.05)
        status = await _query(grbl)
        assert status is not None
        assert status.state == "Hold"

        await asyncio.to_thread(grbl.resume)
        await asyncio.sleep(0.05)
        status = await _query(grbl)
        assert status is not None


class TestStreamGcode:
    async def test_stream_simple_commands(self, grbl: GrblConnection) -> None:
        await _connect(grbl)
        commands = [
            "G21",
            "G90",
            "G0 X10 Y10",
            "G1 Z-3 F500",
            "G0 Z5",
            "G0 X0 Y0",
        ]
        for cmd in commands:
            response = await _send_and_read(grbl, cmd)
            assert response == "ok", f"Failed on {cmd}: {response}"

    async def test_stream_sample_nc(self, grbl: GrblConnection) -> None:
        await _connect(grbl)
        sample_path = Path(__file__).parent.parent.parent / "fixtures" / "sample.nc"
        ok_count = 0
        with open(sample_path) as f:
            for raw_line in f:
                line = raw_line.strip()
                if not line:
                    continue
                response = await _send_and_read(grbl, line)
                assert response.startswith("ok") or response.startswith("error"), (
                    f"Unexpected response for '{line}': {response}"
                )
                if response == "ok":
                    ok_count += 1
        assert ok_count > 0


class TestSoftReset:
    async def test_soft_reset_re_emits_banner(self, grbl: GrblConnection) -> None:
        await _connect(grbl)
        await _send_and_read(grbl, "G0 X10")
        await asyncio.to_thread(grbl.soft_reset)
        await asyncio.sleep(0.05)
        response = await asyncio.to_thread(grbl.read_response)
        assert "Grbl" in response


class TestReportModeVariants:
    async def test_mpos_only(self) -> None:
        server, port = await _start_server(report_mode=0)
        try:
            adapter = TcpSerialAdapter("127.0.0.1", port)
            try:
                conn = GrblConnection(adapter)
                await asyncio.to_thread(conn.connect)
                await asyncio.to_thread(conn.send_line, "G0 X10 Y20")
                await asyncio.to_thread(conn.read_response)
                status = await asyncio.to_thread(conn.query_status)
                assert status is not None
                assert status.machine_position is not None
                assert status.machine_position.x == 10.0
                assert status.work_position is None
            finally:
                await asyncio.to_thread(adapter.close)
        finally:
            await server.stop()

    async def test_wpos_only(self) -> None:
        server, port = await _start_server(report_mode=1)
        try:
            adapter = TcpSerialAdapter("127.0.0.1", port)
            try:
                conn = GrblConnection(adapter)
                await asyncio.to_thread(conn.connect)
                await asyncio.to_thread(conn.send_line, "G0 X10 Y20")
                await asyncio.to_thread(conn.read_response)
                status = await asyncio.to_thread(conn.query_status)
                assert status is not None
                assert status.work_position is not None
                assert status.work_position.x == 10.0
                assert status.machine_position is None
            finally:
                await asyncio.to_thread(adapter.close)
        finally:
            await server.stop()

    async def test_both_positions(self) -> None:
        server, port = await _start_server(report_mode=2)
        try:
            adapter = TcpSerialAdapter("127.0.0.1", port)
            try:
                conn = GrblConnection(adapter)
                await asyncio.to_thread(conn.connect)
                await asyncio.to_thread(conn.send_line, "G0 X10 Y20")
                await asyncio.to_thread(conn.read_response)
                status = await asyncio.to_thread(conn.query_status)
                assert status is not None
                assert status.machine_position is not None
                assert status.work_position is not None
                assert status.machine_position.x == 10.0
                assert status.work_position.x == 10.0
            finally:
                await asyncio.to_thread(adapter.close)
        finally:
            await server.stop()


class TestSenderIntegration:
    async def test_sender_streams_sample_nc(self) -> None:
        server, port = await _start_server(report_mode=2)
        try:
            adapter = TcpSerialAdapter("127.0.0.1", port)
            try:
                conn = GrblConnection(adapter)
                sm = StateMachine()

                await asyncio.to_thread(conn.connect)

                sample_path = Path(__file__).parent.parent.parent / "fixtures" / "sample.nc"
                lines = parse_file(sample_path)
                sender = Sender(conn, sm)

                def _run_sender() -> None:
                    sender.prepare(lines)
                    while not sender.is_complete:
                        sent = sender.send_next()
                        if sent is not None and not sent.is_comment:
                            sender.process_response()

                await asyncio.to_thread(_run_sender)

                assert sender.is_complete
                assert sender.progress.lines_acknowledged > 0
                assert sender.progress.current_modal_state.spindle_state == "M5"
            finally:
                await asyncio.to_thread(adapter.close)
        finally:
            await server.stop()

    async def test_sender_modal_state_tracks_through_stream(self) -> None:
        server, port = await _start_server(report_mode=2)
        try:
            adapter = TcpSerialAdapter("127.0.0.1", port)
            try:
                conn = GrblConnection(adapter)
                sm = StateMachine()

                await asyncio.to_thread(conn.connect)

                sample_path = Path(__file__).parent.parent.parent / "fixtures" / "sample.nc"
                lines = parse_file(sample_path)
                sender = Sender(conn, sm)

                def _run_sender() -> None:
                    sender.prepare(lines)
                    while not sender.is_complete:
                        sent = sender.send_next()
                        if sent is not None and not sent.is_comment:
                            sender.process_response()

                await asyncio.to_thread(_run_sender)

                modal = sender.progress.current_modal_state
                assert modal.units == "G21"
                assert modal.distance_mode == "G90"
                assert modal.coordinate_system == "G54"
                assert modal.spindle_state == "M5"
            finally:
                await asyncio.to_thread(adapter.close)
        finally:
            await server.stop()


class TestConnectionRejection:
    async def test_second_connection_rejected(self) -> None:
        server, port = await _start_server(report_mode=2)
        try:
            adapter1 = TcpSerialAdapter("127.0.0.1", port)
            try:
                conn1 = GrblConnection(adapter1)
                await asyncio.to_thread(conn1.connect)

                adapter2 = TcpSerialAdapter("127.0.0.1", port)
                try:
                    line = await asyncio.to_thread(adapter2.readline)
                    assert b"error" in line.lower()
                finally:
                    await asyncio.to_thread(adapter2.close)

                response = await _send_and_read(conn1, "G0 X10")
                assert response == "ok"
            finally:
                await asyncio.to_thread(adapter1.close)
        finally:
            await server.stop()
