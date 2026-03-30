from __future__ import annotations

import argparse
import asyncio
import sys
from dataclasses import replace
from pathlib import Path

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


def _cmd_run(args: argparse.Namespace) -> None:
    config = load_config()
    if args.machine:
        from sentinel.machine.profile import load_profile

        profile = load_profile(args.machine)
        config = replace(config, connection=ConnectionConfig(port=profile.port, baud=profile.baud))

    connection = _build_connection(config, args.port, args.baud)
    gcode_path = Path(args.gcode_file)

    if args.quiet:
        job = StreamingJob(
            connection=connection,
            gcode_path=gcode_path,
            config=config,
            journal_dir=config.journal.directory,
        )
    else:
        from sentinel.tui import TerminalDisplay

        job = StreamingJob(
            connection=connection,
            gcode_path=gcode_path,
            config=config,
            journal_dir=config.journal.directory,
            display=TerminalDisplay(filename=gcode_path.name),
        )

    result = asyncio.run(job.run())

    if args.quiet:
        print(f"Job {result.job_id}")
        print(f"  Lines sent: {result.lines_sent}")
        print(f"  Lines acknowledged: {result.lines_acknowledged}")
        print(f"  Completed: {result.completed}")
        print(f"  Final state: {result.final_state.value}")
        if result.error:
            print(f"  Error: {result.error}")


def _cmd_pause(args: argparse.Namespace) -> None:
    print("Pause not yet implemented")


def _cmd_resume(args: argparse.Namespace) -> None:
    print("Resume not yet implemented")


def _cmd_checkpoints(args: argparse.Namespace) -> None:
    print("Checkpoints not yet implemented")


def _cmd_recover(args: argparse.Namespace) -> None:
    print(f"Recovery not yet implemented: {args.checkpoint_id}")


def _cmd_status(args: argparse.Namespace) -> None:
    print("Status not yet implemented")


def _existing_file(value: str) -> str:
    if not Path(value).exists():
        raise argparse.ArgumentTypeError(f"file not found: {value}")
    return value


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="sentinel-send", description="Reliable G-code sender with checkpoint/resume")

    sub = parser.add_subparsers(dest="command")

    run_p = sub.add_parser("run", help="Stream a G-code file to the controller")
    run_p.add_argument("gcode_file", type=_existing_file, help="Path to G-code file")
    run_p.add_argument("--port", default=None, help="Serial port or tcp:host:port")
    run_p.add_argument("--baud", default=None, type=int, help="Baud rate")
    run_p.add_argument("--machine", default=None, help="Machine profile ID")
    run_p.add_argument("--quiet", "-q", action="store_true", help="Suppress live display")
    run_p.set_defaults(func=_cmd_run)

    pause_p = sub.add_parser("pause", help="Pause the current job")
    pause_p.set_defaults(func=_cmd_pause)

    resume_p = sub.add_parser("resume", help="Resume a paused job")
    resume_p.set_defaults(func=_cmd_resume)

    checkpoints_p = sub.add_parser("checkpoints", help="List checkpoints")
    checkpoints_p.set_defaults(func=_cmd_checkpoints)

    recover_p = sub.add_parser("recover", help="Recover from a checkpoint")
    recover_p.add_argument("checkpoint_id", type=str, help="Checkpoint ID to recover from")
    recover_p.add_argument("--rewind", default=0, type=int, help="Lines to rewind before checkpoint")
    recover_p.set_defaults(func=_cmd_recover)

    status_p = sub.add_parser("status", help="Show current status")
    status_p.set_defaults(func=_cmd_status)

    return parser


def main(argv: list[str] | None = None) -> None:
    parser = _build_parser()
    args = parser.parse_args(argv)

    if not hasattr(args, "func"):
        parser.print_help()
        sys.exit(1)

    args.func(args)


if __name__ == "__main__":
    main()
