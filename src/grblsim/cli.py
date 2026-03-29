import argparse
import sys


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="grblsim",
        description="GRBL protocol simulator for development and testing",
    )
    subparsers = parser.add_subparsers(dest="command")

    run_parser = subparsers.add_parser("run", help="Start the simulator")
    run_parser.add_argument("--host", default="localhost", help="Bind address")
    run_parser.add_argument("--port", type=int, default=5007, help="TCP port")
    run_parser.add_argument("--machine", default="generic", help="Machine profile")
    run_parser.add_argument("--verbose", action="store_true", help="Verbose output")

    return parser


def main(argv: list[str] | None = None) -> None:
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.command is None:
        parser.print_help()
        sys.exit(1)

    if args.command == "run":
        print("grblsim: not yet implemented.")
        sys.exit(0)


if __name__ == "__main__":
    main()
