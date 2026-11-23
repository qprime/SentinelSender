# SentinelSender

SentinelSender is a C++20 machine service and CLI for running G-code and recovering interrupted jobs on a CNC. GRBL 1.1 over USB serial supports machine commands, streaming, checkpoints, and recovery. The target is one Raspberry Pi service per machine.

The C++ implementation is on `main`. Supervised Genmitsu validation, installation, and rollback are tracked in [#22](https://github.com/qprime/SentinelSender/issues/22). To run from a checkout, see [build and test](docs/cpp-build.md) and the [service and command guide](docs/contracts/commands.md).

## The Problem

A breaker trips or the mains power flickers halfway through a long cut. The spindle stops, the controller may reset, and the operator is left to determine what ran, where the tool stopped, and how to continue without damaging the workpiece.

SentinelSender is designed to preserve the information needed to make that decision and provide a controlled path back into the job.

## System Overview

~~~text
                         CLI / local IPC clients
                                 |
                            Local commands
                                 |
                         SentinelSender service
                                 |
               +-----------------+-----------------+
               |                 |                 |
         Job execution     Execution journal   Power monitoring
               |                 |                 |
         GRBL session       Checkpoints      UPS / power events
               |
             USB serial
               |
        GRBL 1.1 CNC
~~~

A persistent service owns the controller connection and coordinates machine commands, job execution, power events, and recovery. Machine state is observed and reported through one consistent interface. The service accepts G-code supported by the controller. Checkpoint recovery has a narrower supported subset. See the [recovery contract](docs/contracts/recovery.md).

## Capabilities

### Machine Connection and Control

- Operate GRBL 1.1 controllers over USB serial. Detect grblHAL for capability reporting.
- Identify controller capabilities and report connection, readiness, machine state, and alarms.
- Provide commands for homing, unlocking, jogging and jog cancellation, setting work zero, status queries, and job control.
- Support feed hold, resume, stop, and abort with explicit results.
- Maintain one owner of controller communication so commands, status responses, and job acknowledgments remain coordinated.

### G-code Job Execution

- Load and execute G-code programs using machine-specific profiles.
- Stream commands within controller buffer limits and handle acknowledgments, errors, alarms, and real-time controls.
- Track file progress, commands accepted by the controller, and confirmed machine completion as distinct states.
- Report job identity, progress, current status, and completion or interruption outcomes.
- Show progress on stderr during a waiting CLI `run` and expose structured snapshots and events through local IPC.

### Durable Journaling and Checkpoints

- Maintain a job journal and periodically publish durable checkpoints.
- Record source-file identity, execution progress, positions, coordinate offsets, modal state, and recovery-relevant controller state.
- Preserve enough context to distinguish commands sent to the controller from motion known to have completed.
- Publish recovery records atomically and retain recent checkpoints for inspection and recovery.
- Expose journal information to other CNC Platform components.

### Power Monitoring and Controlled Interruption

- Monitor mains and UPS state through Network UPS Tools (NUT).
- Report input loss, mains restoration, battery thresholds, and monitor faults when NUT is configured.
- Record power transitions alongside the active job.
- Gate new motion on detected input loss and attempt a bounded hold for an active run.
- Preserve the last eligible checkpoint and record the hold outcome. The Pi-only response ends without a generated retract, park, or spindle command for a streamed job.
- Deploy with NUT monitoring disabled until UPS hardware is selected and commissioned. See the [power contract](docs/contracts/power.md).

### Checkpoint Recovery

Use `checkpoints` to inspect durable records. Use `recover-plan` to verify the staged program and select the newest eligible checkpoint or rewind to an earlier one. Recovery starts at the next sendable line and can apply reduced feed over the configured re-entry distance.

At the machine, re-home and manually restore the original XYZ work zero. Confirm the setup with `recover-setup` and review the clearance path. `recover` raises Z and moves to the checkpoint XY at clearance with the spindle off. `recover-spindle` separately authorizes spindle preparation, the controlled approach, and replay. A still-held job in the same controller session can use `resume`. See the [operator workflow](docs/contracts/recovery.md).

### Commands, Status, and Integration

The CLI and other local clients can discover commands, read structured results, and poll status and events. Run IDs can associate observations with machining jobs. The CNC Platform reads versioned job and checkpoint files. See the [command interface](docs/contracts/commands.md) and [journal format](docs/contracts/journal.md).

## Typical Workflow

1. Start the service with the settings and the machine profile, then check controller status.
2. Establish the work setup. For recoverable checkpoints, home and verify XYZ work zero before running.
3. Run a program. Use status or events to follow progress and the journal to inspect completed boundaries.
4. After an interruption, resume a verified live hold or assess a saved checkpoint for recovery. Start a new run when replaying the full job is preferable.

## Controllers and Machines

Machine commands and recovery use GRBL 1.1 over USB serial. grblHAL is discoverable. AltMill motion and Ethernet transport remain future work.

| Machine | Controller | Firmware |
|---|---|---|
| Sienci AltMill 4×4 | SLB-EXT | grblHAL |
| Genmitsu 4040-PRO | Stock Genmitsu controller | GRBL 1.1f on the lab unit |

The [machine fixtures](fixtures/machines/) record reference connection and travel details. Verify the installed machine's signed envelope and clearance before enabling generated jog or recovery motion.

## Configuration

Use a Sender settings TOML file to select the journal location, checkpoint cadence, and machine profile. The profile carries the serial connection and any verified motion bounds. The setup guide links the optional recovery and UPS tables. See [configuration](docs/contracts/journal.md#configuration).

## Safety Model

SentinelSender distinguishes what has been sent, what the controller has acknowledged, and what the machine is known to have completed. Controller resets, alarms, and lost position confidence invalidate assumptions about continued motion.

Recovery is operator-guided. Motion requiring an uncertain position, coordinate system, or controller state is blocked until the setup is verified. Spindle restart requires explicit authorization. The objective is to preserve the workpiece and provide an understandable, repeatable route back to machining after an interruption.

## Genmitsu lab notes

These observations are from supervised tests on the lab Genmitsu with the spindle removed. Use them as a baseline for the [Pi hardware acceptance tests](https://github.com/qprime/SentinelSender/issues/22).

- **Connection.** The Pi is `cncpi` on Tailscale. Use the USB serial path `/dev/serial/by-id/usb-1a86_USB_Serial-if00-port0` at **115200 baud, 8N1**. The CH340 adapter enumerated as `/dev/ttyUSB0`. The controller reported `Grbl 1.1f` and build `GD32 V2.1.20220827`. Status reports included four position values (X, Y, Z, A).
- **Axis directions.** The operator watched **−Y move toward the front** and **+Z move up, away from the bed**. +Y therefore moves toward the back, and −Z moves toward the bed. Both 20 mm jogs ran at 120 mm/min. The circle exercised both X signs, with the physical direction of +X still to be confirmed.
- **Travel and position.** The controller was configured for 400 mm of Y travel and 80 mm of Z travel, with hard limits enabled and soft limits disabled. It reported Z machine position as zero after the operator physically moved Z midway. For remote jogs, report the controller's before and after positions and final state. Physical clearance, homing, and actual axis motion need independent evidence. See the [command contract](docs/contracts/commands.md#execution-evidence).
- **Arc acknowledgement.** A 20 mm diameter XY circle at a programmed 500 mm/min returned to its start. The first arc was already moving when the test harness hit a two-second acknowledgement timeout. Real-time status still worked and reported a full planner. After a verified feed hold, the test resumed the same arc and completed the circle. Session tests cover delayed acknowledgments and realtime controls. Ambiguous motion lines require reconciliation before further motion. See the [controller contract](docs/contracts/controller.md).
- **Power and E-stop.** With CNC main power off, USB power kept the controller responsive and it reported `Idle`. Earlier, an E-stop message appeared even though later polls said `Idle`; the successful jog followed an operator power cycle and fresh status checks. Treat serial connectivity, controller state, and drive power as separate signals. The input-loss workflow during a run has been exercised in simulation. See the [power contract](docs/contracts/power.md).
