# SentinelSender

Reliable G-code execution, machine control, and interruption recovery for CNC machines using GRBL or grblHAL.

The [C++20 migration](docs/cpp-migration.md) is underway. See [Build and test](docs/cpp-build.md) for the current scaffold. This README describes the target service and records prior controller observations.

SentinelSender runs alongside a CNC controller and manages the job from start to finish. It streams G-code, monitors the machine and its power supply, records recoverable execution state, and guides the operator through resuming interrupted work. A local command interface and Sentinel Live provide control and visibility without competing for the controller connection.

## The Problem

A breaker trips or the mains power flickers halfway through a long cut. The spindle stops, the controller may reset, and the operator is left to determine what ran, where the tool stopped, and how to continue without damaging the workpiece.

SentinelSender is designed to preserve the information needed to make that decision and provide a controlled path back into the job.

## System Overview

~~~text
                         CLI / Sentinel Live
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
        GRBL / grblHAL CNC
~~~

A persistent service owns the controller connection and coordinates machine commands, job execution, power events, and recovery. Machine state is observed and reported through one consistent interface. The service runs locally on a Raspberry Pi and accepts G-code produced by any compatible CAM workflow.

## Capabilities

### Machine Connection and Control

- Connect to GRBL and grblHAL controllers over USB serial.
- Identify controller capabilities and report connection, readiness, machine state, and alarms.
- Provide commands for homing, unlocking, jogging and jog cancellation, setting work zero, status queries, and job control.
- Support feed hold, resume, stop, and abort with explicit results.
- Maintain one owner of controller communication so commands, status responses, and job acknowledgments remain coordinated.

### G-code Job Execution

- Load and execute G-code programs using machine-specific profiles.
- Stream commands within controller buffer limits and handle acknowledgments, errors, alarms, and real-time controls.
- Track file progress, commands accepted by the controller, and confirmed machine completion as distinct states.
- Report job identity, progress, current status, and completion or interruption outcomes.
- Provide a live terminal display and structured events for other interfaces.

### Durable Journaling and Checkpoints

- Maintain a job journal and periodically publish durable checkpoints.
- Record source-file identity, execution progress, positions, coordinate offsets, modal state, and recovery-relevant controller state.
- Preserve enough context to distinguish commands sent to the controller from motion known to have completed.
- Publish recovery records atomically and retain recent checkpoints for inspection and recovery.
- Expose journal information to other CNC Platform components.

### Power Monitoring and Controlled Interruption

- Monitor mains and UPS state through Network UPS Tools (NUT).
- Detect transfer to battery power, restoration of mains, low remaining runtime, and monitoring faults.
- Record power transitions alongside the active job.
- Initiate a controlled interruption when available power becomes critical.
- Confirm machine and controller state before attempting supported retraction or parking actions; handle spindle shutdown and preserve the interruption outcome.
- Leave interrupted jobs awaiting an explicit operator decision.

### Checkpoint Recovery

SentinelSender uses the same recovery workflow after a power interruption, operator stop, physical E-stop, controller alarm, or reset:

1. **Assess the interruption.** Inspect the journal, verify the G-code file, and determine which controller state and execution progress can be trusted.
2. **Reestablish coordinates.** Rehome if machine position is uncertain. Restore or verify work offsets before positioning the tool.
3. **Verify Z.** Use trustworthy saved references when available. A permanently mounted Z tool setter can provide an additional measurement, but Z probing is optional, including after a power interruption. Require operator verification when Z cannot otherwise be established reliably.
4. **Select a recovery point.** Use the latest eligible checkpoint or pick an earlier one to replay more of the program. The operator can also restart the job from the beginning.
5. **Reposition.** With the machine setup verified, raise Z to a safe clearance height, traverse directly to the checkpoint's XY position, and approach the previously machined Z position under controlled motion.
6. **Resume cutting.** Restore modal context, obtain operator authorization for spindle startup and warm-up, replay the selected completed toolpath, and continue into the unfinished portion of the job.

Recovery produces an inspectable plan for operator approval before executing machine movement. The selected point, verification steps, and execution outcome are recorded.

### Rewind and Soft Resume

- Rewind to an earlier verified checkpoint and restore its recorded modal state, including units, offsets, distance mode, spindle settings, and feed rate.
- Replay from the next sendable line and follow the original toolpath.
- Optionally run at reduced feed for at least the configured re-entry distance, then restore the programmed feed at a cutting-block boundary.

### Commands, Status, and Integration

- Offer a local command-line interface for machine operations, job control, status, and recovery.
- Provide structured command results, machine capabilities, job identifiers, and event updates to Sentinel Live.
- Publish run context that Sentinel Sensor can use to associate sensor readings with a particular job.
- Maintain durable job records consumable by the CNC Platform.

## Typical Workflow

1. **Connect.** SentinelSender establishes the controller session and reports machine readiness.
2. **Prepare.** The operator selects a machine profile, establishes the work setup, and chooses a G-code program.
3. **Run.** SentinelSender streams the job while reporting progress, monitoring power, and writing checkpoints.
4. **Interrupt if necessary.** A hold, controller fault, or critical power event produces a recorded outcome and stops normal job execution.
5. **Assess recovery.** The operator reviews file integrity, machine position, work offsets, and the proposed resume or rewind point.
6. **Continue.** After required setup checks and approval, SentinelSender restores the necessary state and resumes the cut, optionally using soft resume.

## Controllers and Machines

SentinelSender uses the GRBL 1.1 protocol as its baseline and discovers available grblHAL extensions.

| Machine | Controller | Firmware |
|---|---|---|
| Sienci AltMill 4×4 | SLB-EXT | grblHAL |
| Genmitsu 4040-PRO | Stock Genmitsu controller | GRBL 1.1f on the lab unit |

Machine profiles define connection details, working limits, and controller-specific operating behavior. The [machine fixtures](fixtures/machines/) capture reference details for the AltMill and Genmitsu.

## Configuration

SentinelSender uses system settings and machine profiles to configure:

- USB serial connection details and controller capabilities.
- Machine dimensions, working coordinates, and safe movement limits.
- Job streaming, status reporting, and checkpoint intervals.
- Journal retention and storage locations.
- UPS monitoring, power thresholds, and interruption behavior.
- Position-verification tolerances, recovery setup, spindle warm-up, rewind, and soft-resume parameters.

## Safety Model

SentinelSender distinguishes what has been sent, what the controller has acknowledged, and what the machine is known to have completed. Controller resets, alarms, and lost position confidence invalidate assumptions about continued motion.

Recovery is operator-guided. Motion requiring an uncertain position, coordinate system, or controller state is blocked until the setup is verified. Spindle restart requires explicit authorization. The objective is to preserve the workpiece and provide an understandable, repeatable route back to machining after an interruption.

## Genmitsu lab notes

These observations are from supervised tests on the lab Genmitsu with the spindle removed. Use them as a baseline for the [Pi hardware acceptance tests](https://github.com/qprime/SentinelSender/issues/22).

- **Connection.** The Pi is `cncpi` on Tailscale. Use the USB serial path `/dev/serial/by-id/usb-1a86_USB_Serial-if00-port0` at **115200 baud, 8N1**. The CH340 adapter enumerated as `/dev/ttyUSB0`. The controller reported `Grbl 1.1f` and build `GD32 V2.1.20220827`. Status reports included four position values (X, Y, Z, A).
- **Axis directions.** The operator watched **−Y move toward the front** and **+Z move up, away from the bed**. +Y therefore moves toward the back, and −Z moves toward the bed. Both 20 mm jogs ran at 120 mm/min. The circle exercised both X signs, with the physical direction of +X still to be confirmed.
- **Travel and position.** The controller was configured for 400 mm of Y travel and 80 mm of Z travel, with hard limits enabled and soft limits disabled. It reported Z machine position as zero after the operator physically moved Z midway. For remote jogs, report the controller's before and after positions and final state. Physical clearance, homing, and actual axis motion need independent evidence. See the [machine command contract work](https://github.com/qprime/SentinelSender/issues/19).
- **Arc acknowledgement.** A 20 mm diameter XY circle at a programmed 500 mm/min returned to its start. The first arc was already moving when the test harness hit a two-second acknowledgement timeout. Real-time status still worked and reported a full planner. After a verified feed hold, the test resumed the same arc and completed the circle. Cover this case in the [GRBL session tests](https://github.com/qprime/SentinelSender/issues/17) and avoid replaying a motion line after an ambiguous timeout.
- **Power and E-stop.** With CNC main power off, USB power kept the controller responsive and it reported `Idle`. Earlier, an E-stop message appeared even though later polls said `Idle`; the successful jog followed an operator power cycle and fresh status checks. Treat serial connectivity, controller state, and drive power as separate signals. Loss of drive power during a running job remains untested. See the [power event work](https://github.com/qprime/SentinelSender/issues/20).
