# SentinelSender

## Implementation status and C++ migration

The feature descriptions below define the intended product, including UPS/power
handling, checkpoint recovery, rewind, and soft resume. Those requirements remain
in scope for the C++ conversion.

The current implementation is an early Python prototype: job streaming, journaling,
power-monitor plumbing, recovery-planning helpers, and terminal display exist.
The pause/resume/status/checkpoints/recover CLI commands are still placeholders;
rewind and soft-resume execution are not wired. No sensor-acquisition subsystem
is part of this sender.

See the [C++ migration plan](docs/cpp-migration.md) and
[approved issue specifications](docs/cpp-migration-issue-drafts.md). The migration is
tracked by [parent issue #14](https://github.com/qprime/SentinelSender/issues/14)
and stage issues #15–#22; no C++ runtime has been implemented. Existing Python
installation examples below remain the prototype workflow.

Repository work goes directly to `main`; branches and PRs require an explicit
owner request.

Reliable G-code sender with checkpoint/resume for CNC power flicker recovery.

## The Problem

A shop vacuum trips a breaker mid-cut. The UPS beeps twice, the spindle coasts to a stop, and your 90-minute surfacing job is dead at line 4,200 of 12,000. You can re-home, re-probe, and restart from the top — wasting an hour of cut time and burning a fresh endmill into already-machined stock. Or you can eyeball the G-code, guess where it stopped, and pray the Z offset is close enough.

Neither option is good. SentinelSender eliminates both.

## What It Does

SentinelSender is a standalone CLI that streams G-code to GRBL and grblHAL controllers over serial or TCP. While streaming, it maintains a write-ahead journal — atomic checkpoints capturing machine position, work coordinates, modal state, and file progress. When power drops, it executes a safe shutdown sequence (feed hold, checkpoint, retract Z, spindle off) and exits cleanly. On recovery, it verifies machine position against the checkpoint, restores modal state, and resumes the job from where it left off.

Three async loops run concurrently:

- **Send loop** — streams G-code lines respecting GRBL's 128-byte RX buffer, writes checkpoints at configurable intervals
- **Status loop** — polls machine position every 250ms
- **Power loop** — monitors UPS state via NUT, triggers emergency shutdown when battery runtime drops below threshold

```
G-code file --> Parser --> Executor --> Serial/TCP --> GRBL controller
                            |              |                ^
                      Journal Writer   Power Monitor        |
                            |                         grblsim (dev)
                      Recovery Manager
```

## Key Properties

**Checkpoint integrity.** Checkpoints are written atomically (tmp -> fsync -> rename). Every checkpoint captures the full picture: file line number, MPos, WPos, modal state (units, distance mode, plane, coordinate system, feed rate, spindle), and a buffer of recently acknowledged lines. The `checkpoint_latest` symlink always points to a valid checkpoint.

**Position-verified recovery.** On resume, SentinelSender queries the controller's current position and compares it to the checkpoint using 3D Euclidean distance. If drift exceeds tolerance (default 0.1mm), it blocks the resume and requires operator intervention — it will not silently cut in the wrong place.

**Safe shutdown sequence.** On power critical: feed hold first, then checkpoint, then rapid to safe Z, then spindle off. This order is an invariant, not a suggestion. The machine is always left in a state the operator can recover from.

**Fail-open power monitoring.** If the UPS daemon is unreachable or the monitor throws an exception, the system assumes power is normal. It will never halt a job because of a monitoring glitch.

**Modal state restoration.** Recovery replays the exact modal context — G21, G90, G54, feed rate, spindle speed and direction — before any motion command. The controller sees the same state it had before the interruption.

## Supported Controllers

| Machine | Controller | Firmware |
|---------|------------|----------|
| Sienci AltMill | SLB-EXT | grblHAL |
| Genmitsu 4040-Pro | Stock 8-bit | GRBL 1.1 |
| Genmitsu 4040-Pro MAX | 32-bit | GRBL 1.1 |

Targets GRBL 1.1 protocol baseline. Detects grblHAL extensions via `$I` and enables them when available.

## Install

```bash
# Clone and install in development mode
git clone <repo-url> && cd sender
python -m venv .venv && source .venv/bin/activate
pip install -e ".[dev]"

# With UPS monitoring support
pip install -e ".[dev,nut]"
```

Requires Python 3.11+. Runtime dependency: `pyserial`. Optional: `nut2` for NUT UPS monitoring.

## Usage

```bash
# Stream a G-code file
sentinel-send run job.nc --port /dev/ttyUSB0

# Use TCP (e.g., with grblsim)
sentinel-send run job.nc --port tcp:localhost:5007

# Specify machine profile and baud rate
sentinel-send run job.nc --machine genmitsu-4040 --baud 115200

# Recover from a checkpoint
sentinel-send recover <checkpoint-id>

# Check status
sentinel-send status
```

## Configuration

SentinelSender reads `~/.sentinel/config.toml` for connection, journal, power monitoring, recovery, and safety settings. Machine profiles live in `~/.sentinel/machines/*.toml`.

Key defaults:

| Setting | Default |
|---------|---------|
| Baud rate | 115200 |
| Checkpoint interval | Every 50 lines |
| Max checkpoints retained | 10 |
| Position tolerance | 0.1mm |
| UPS critical threshold | 60 seconds |
| Safe Z height | 10mm |

## Development

```bash
source .venv/bin/activate

# Run all tests
python -m pytest tests/ -x

# Sentinel tests only (skip simulator)
pytest -m "not simulator"

# Simulator tests only
pytest -m simulator

# Type checking
mypy src/

# Linting
ruff check src/
```

### grblsim

A co-located GRBL 1.1 protocol simulator for development and testing. Speaks the same byte-stream protocol as a real controller over TCP. Zero external dependencies (stdlib asyncio only).

```bash
# Run the simulator
grblsim run --host localhost --port 5007

# Stream against the simulator
sentinel-send run fixtures/sample.nc --port tcp:localhost:5007
```

grblsim shares no code with sentinel — communication is TCP byte-stream only. This boundary is enforced by `tests/test_cross_imports.py`.

## Project Structure

```
src/
  sentinel/
    cli.py              # argparse CLI entry point
    config.py           # frozen config dataclasses, TOML loader
    executor/           # state machine, GRBL connection, sender, streaming
    journal/            # checkpoint writer/reader, atomic file ops
    parser/             # G-code line parser, modal state tracking
    power/              # power monitor base, NUT UPS implementation
    recovery/           # recovery assessment, soft resume planning
    machine/            # machine profile loader
  grblsim/
    cli.py              # simulator CLI
    server.py           # async TCP server
    controller.py       # GRBL state machine
    interpreter.py      # G-code command parser
    position.py         # simulated motion tracking
    buffer.py           # RX buffer simulation
    response.py         # ok/error/status formatting
    realtime.py         # feed hold, resume, reset dispatch
tests/
  test_executor/        # state machine, sender, streaming, GRBL protocol
  test_journal/         # checkpoint write/read, rotation, symlinks
  test_recovery/        # drift detection, modal restoration, resume planning
  test_power/           # power state transitions, emergency shutdown
  test_parser/          # G-code parsing, modal state
  test_simulator/       # grblsim integration (marked @pytest.mark.simulator)
docs/
  invariants/           # mandatory subsystem invariant specifications
fixtures/
  machines/             # machine profile TOML files
  sample.nc             # test G-code file
```

## Invariants

SentinelSender is built around 37 numbered invariants across 7 documents. These are not guidelines — they describe what the code **must** do. Violating an invariant is a bug.

| Prefix | Subsystem | Count |
|--------|-----------|-------|
| GA | Global axioms (frozen data, mm units, atomic writes, operator safety) | 5 |
| SE | Serial protocol (buffer accounting, ack pairing, real-time commands) | 7 |
| JN | Checkpoint integrity (atomic writes, modal capture, symlink validity) | 8 |
| SM | State machine (valid transitions, send gating, drain on stop) | 6 |
| RC | Recovery safety (position verify, drift block, safe Z first, modal restore) | 8 |
| CO | Coordinates (MPos/WPos distinction, Euclidean drift, work-space comparisons) | 5 |
| PW | Power monitoring (fail-open, shutdown order, adaptive polling) | 6 |

See [docs/invariants/](docs/invariants/) for the full specifications.
