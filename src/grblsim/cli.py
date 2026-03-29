from __future__ import annotations

import argparse
import asyncio
import logging
import sys
import tomllib
from pathlib import Path

from grblsim.server import SimulatorServer

REPORT_MODE_MAP = {"mpos": 0, "wpos": 1, "both": 2}


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="grblsim",
        description="GRBL protocol simulator for development and testing",
    )
    subparsers = parser.add_subparsers(dest="command")

    run_parser = subparsers.add_parser("run", help="Start the simulator")
    run_parser.add_argument("--host", default="localhost", help="Bind address")
    run_parser.add_argument("--port", type=int, default=5007, help="TCP port")
    run_parser.add_argument("--machine", default=None, help="Machine profile")
    run_parser.add_argument(
        "--report-mode",
        default="both",
        choices=["mpos", "wpos", "both"],
        help="Status report position mode",
    )
    run_parser.add_argument(
        "--response-delay-ms",
        type=int,
        default=0,
        help="Delay before each ok/error response (ms)",
    )
    run_parser.add_argument("--verbose", action="store_true", help="Verbose output")

    return parser


def _load_envelope(machine: str) -> tuple[float, float, float, float, float, float] | None:
    fixtures_dir = Path(__file__).resolve().parent.parent.parent / "fixtures" / "machines"
    profile_path = fixtures_dir / f"{machine}.toml"
    if not profile_path.exists():
        print(f"grblsim: machine profile not found: {profile_path}", file=sys.stderr)
        sys.exit(1)

    with open(profile_path, "rb") as f:
        profile = tomllib.load(f)

    envelope = profile.get("envelope")
    if envelope is None:
        return None
    return (
        float(envelope["x_min"]),
        float(envelope["x_max"]),
        float(envelope["y_min"]),
        float(envelope["y_max"]),
        float(envelope["z_min"]),
        float(envelope["z_max"]),
    )


def main(argv: list[str] | None = None) -> None:
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.command is None:
        parser.print_help()
        sys.exit(1)

    if args.command == "run":
        logging.basicConfig(
            level=logging.DEBUG if args.verbose else logging.INFO,
            format="%(levelname)s: %(message)s",
            stream=sys.stderr,
        )

        report_mode = REPORT_MODE_MAP[args.report_mode]
        envelope = _load_envelope(args.machine) if args.machine is not None else None

        server = SimulatorServer(
            host=args.host,
            port=args.port,
            report_mode=report_mode,
            response_delay_ms=args.response_delay_ms,
            verbose=args.verbose,
            envelope=envelope,
        )

        asyncio.run(server.serve_forever())


if __name__ == "__main__":
    main()
