from __future__ import annotations

from collections.abc import AsyncGenerator
from pathlib import Path

import pytest

from grblsim.server import SimulatorServer
from sentinel.executor.grbl import GrblConnection
from sentinel.executor.transport import TcpSerialAdapter

FIXTURES_DIR = Path(__file__).parent.parent / "fixtures"


@pytest.fixture
def fixtures_dir() -> Path:
    return FIXTURES_DIR


@pytest.fixture
def sample_gcode(fixtures_dir: Path) -> Path:
    return fixtures_dir / "sample.nc"


async def start_simulator(report_mode: int = 2) -> tuple[SimulatorServer, int]:
    server = SimulatorServer(host="127.0.0.1", port=0, report_mode=report_mode)
    await server.start()
    assert server._server is not None
    port: int = server._server.sockets[0].getsockname()[1]
    return server, port


@pytest.fixture
async def simulator_port() -> AsyncGenerator[int]:
    server, port = await start_simulator(report_mode=2)
    yield port
    await server.stop()


@pytest.fixture
async def grbl(simulator_port: int) -> AsyncGenerator[GrblConnection]:
    import asyncio

    adapter = TcpSerialAdapter("127.0.0.1", simulator_port)
    conn = GrblConnection(adapter)
    yield conn
    await asyncio.to_thread(adapter.close)
