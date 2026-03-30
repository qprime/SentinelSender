from __future__ import annotations

import asyncio
from dataclasses import replace
from pathlib import Path

import click

from sentinel.config import Config, ConnectionConfig, load_config
from sentinel.executor.grbl import GrblConnection
from sentinel.executor.streaming import StreamingJob
from sentinel.executor.transport import TcpSerialAdapter


def _build_connection(config: Config, port: str | None, baud: int | None) -> GrblConnection:
    actual_port = port or config.connection.port
    actual_baud = baud if baud is not None else config.connection.baud
    if actual_port.startswith("tcp:"):
        host, _, port_str = actual_port[4:].partition(":")
        adapter = TcpSerialAdapter(host, int(port_str))
        return GrblConnection(adapter)
    import serial

    ser = serial.Serial(actual_port, actual_baud, timeout=5)
    return GrblConnection(ser)


@click.group()
def main() -> None:
    pass


@main.command()
@click.argument("gcode_file", type=click.Path(exists=True))
@click.option("--port", default=None, help="Serial port or tcp:host:port")
@click.option("--baud", default=None, type=int, help="Baud rate")
@click.option("--machine", default=None, help="Machine profile ID")
def run(gcode_file: str, port: str | None, baud: int | None, machine: str | None) -> None:
    config = load_config()
    if machine:
        from sentinel.machine.profile import load_profile

        profile = load_profile(machine)
        config = replace(config, connection=ConnectionConfig(port=profile.port, baud=profile.baud))

    connection = _build_connection(config, port, baud)
    job = StreamingJob(
        connection=connection,
        gcode_path=Path(gcode_file),
        config=config,
        journal_dir=config.journal.directory,
    )

    result = asyncio.run(job.run())

    click.echo(f"Job {result.job_id}")
    click.echo(f"  Lines sent: {result.lines_sent}")
    click.echo(f"  Lines acknowledged: {result.lines_acknowledged}")
    click.echo(f"  Completed: {result.completed}")
    click.echo(f"  Final state: {result.final_state.value}")
    if result.error:
        click.echo(f"  Error: {result.error}")


@main.command()
def pause() -> None:
    click.echo("Pause not yet implemented")


@main.command()
def resume() -> None:
    click.echo("Resume not yet implemented")


@main.command()
def checkpoints() -> None:
    click.echo("Checkpoints not yet implemented")


@main.command()
@click.argument("checkpoint_id")
@click.option("--rewind", default=0, help="Lines to rewind before checkpoint")
def recover(checkpoint_id: str, rewind: int) -> None:
    click.echo(f"Recovery not yet implemented: {checkpoint_id}")


@main.command()
def status() -> None:
    click.echo("Status not yet implemented")


if __name__ == "__main__":
    main()
