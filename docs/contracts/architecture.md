# SentinelSender architecture

One C++ service on a Raspberry Pi owns one machine connection. The CLI and other clients use the service's versioned JSON API over a Unix socket. Machine commands currently use GRBL 1.1 over USB serial.

```mermaid
flowchart LR
    Clients["CLI and local clients"] <-->|"JSON over Unix socket"| Service["Machine service"]
    Service <-->|"Events and actions"| Job["Job engine"]
    Service <-->|"Evidence and actions"| Recovery["Recovery workflow"]
    Service <-->|"Staging and records"| Journal["Journal worker"]
    Service <-->|"Commands and observations"| Session["Controller session"]
    Session <-->|"USB serial"| Controller["GRBL controller"]
    UPS["NUT UPS monitor"] -->|"Power readings"| Service
```

## Where do I change…?

| Behavior | Start here |
| --- | --- |
| CLI arguments, display, request fields or event format | [Clients and command interface](#clients-and-command-interface) |
| Homing, jogging, work zero, Z probe, controller settings or motion admission | [Machine service](#machine-service) |
| TOML settings, machine profiles or travel bounds | [Machine configuration](#machine-configuration) |
| G-code parsing, line mapping or replay feed | [Program and replay](#program-and-replay) |
| Streaming, managed entry and finish, hold, resume, completion or checkpoint timing | [Job execution](#job-execution) |
| Reply pairing, receive window, realtime controls or reconnect | [Controller connection](#controller-connection) |
| Staged files, checkpoint format or journal write failures | [Staging and journal](#staging-and-journal) |
| Recovery approvals, clearance, spindle or rewind | [Checkpoint recovery](#checkpoint-recovery) |
| UPS readings, thresholds or power interruption | [Power monitoring](#power-monitoring) |

## Clients and command interface

The CLI builds requests and renders JSON, text or progress. The service validates requests and publishes operation results, status and events. Use `cli::run` for operator-facing behavior, the command table in `include/sentinel/core/commands.hpp` for arguments and capabilities, and `parse_request` for wire validation. [CLI](../../cli/cli.cpp) · [Command table](../../include/sentinel/core/commands.hpp) · [Request parser](../../service/command_protocol.cpp) · [API contract](commands.md)

## Machine service

`serve` wires together configuration, the Unix socket, the controller transport and `MachineService`. The service serializes machine decisions, checks readiness, and routes requests to manual commands, job execution or recovery. Start at `MachineService::perform` for command admission, `on_event` for controller observations, and `manual` or `jog` for generated motion and its confirmation. [Service startup](../../service/serve.cpp) · [Dispatch and status](../../service/machine_service.cpp) · [Manual commands](../../service/manual_commands.cpp) · [G54 XY setup](../../service/work_xy.cpp) · [Z probe](../../service/probe.cpp) · [Settings writes](../../service/settings_write.cpp)

## Machine configuration

`load_job_settings` and `load_machine_profile` read and validate the TOML files. The service uses the profile and live controller evidence when deciding whether generated motion is allowed. [Configuration loader](../../io/job_config.cpp) · [Reference machine profiles](../../fixtures/machines/) · [Configuration contract](journal.md#configuration)

## Program and replay

`parse_program` validates sendable G-code and keeps its original source line numbers. `check_program_travel` evaluates those blocks with the starting coordinate evidence and verified machine envelope. `prepare_replay` uses the saved modal state and completed prefix to prepare the replay suffix, including reduced feed when soft resume is selected. [Program parser](../../core/program.cpp) · [Travel check](../../core/preflight.cpp) · [Replay preparation](../../core/replay.cpp)

## Job execution

`MachineService::run` stages the program, gathers starting evidence, and checks travel on a worker. `start_program` hands the checked program to `Job` after confirming the evidence again. The controller session checks that confirmation at the first write. The job engine decides which lines to offer, tracks transmitted, accepted and confirmed-completed progress, and emits actions for the service to carry out. Start at `Job::advance` for streaming and checkpoint timing, `Job::on_status` for hold and completion evidence, and `MachineService::on_job_action` for the handoff to the session or journal. [Job engine](../../machine/job.cpp) · [Service job commands](../../service/job_commands.cpp) · [Job state invariants](../invariants/state_machine.md)

For a managed run, [managed motion](../../service/managed_run.cpp) uses the
[shared clearance planner](../../core/recovery.cpp) and checks both entry and
return before movement. It records the plan and verifies the positioned
start before the normal streaming handoff. After the program drains, the job
waits for the service to confirm the managed finish before it publishes a
terminal record.

### A run from request to completion

```mermaid
sequenceDiagram
    participant Client
    participant Service
    participant Journal as Journal worker
    participant Travel as Travel check worker
    participant Job as Job engine
    participant Session as Controller session
    Client->>Service: Submit run
    Service->>Journal: Stage and validate program
    Journal-->>Service: Prepared job
    Service->>Session: Read modes and request fresh Idle position and offset
    Session-->>Service: Controller evidence
    Service->>Travel: Check staged blocks against the installed envelope
    Travel-->>Service: Travel result
    Service->>Session: Confirm starting evidence again
    opt Managed run
        Service->>Journal: Publish entry and finish plan
        Service->>Session: Position and verify managed entry
        Service->>Travel: Check travel from the confirmed entry
        Service->>Session: Reconfirm starting evidence
    end
    Service->>Job: Start program
    loop Stream one acknowledged block at a time
        Job-->>Service: Offer program lines
        Service->>Session: Submit line with starting evidence on first dispatch
        Session-->>Service: Ordered acknowledgments
        Service->>Job: Deliver line results
    end
    Job-->>Service: Request status after final acknowledgment
    Service->>Session: Request status
    Session-->>Service: Fresh correlated Idle in the current epoch
    Service->>Job: Deliver Idle evidence
    opt Managed run
        Job-->>Service: Program drained
        Service->>Session: Retract and verify raised return to work X0 Y0
        Service-->>Job: Confirm managed finish
    end
    Job-->>Service: Emit terminal record
    Service->>Journal: Publish terminal record
    Journal-->>Service: Publication succeeds
    Client->>Service: Query operation
    Service-->>Client: Completed
```

## Controller connection

`ControllerSession` owns one asynchronous `ByteStream`. It frames replies, detects the dialect, pairs responses with lines, accounts for the receive window, and prioritizes realtime controls. A reset or disconnect invalidates the connection epoch and leaves unresolved motion uncertain. The service reads settings and uses evidence from the current epoch. Start in `ControllerSession` for streaming or reconnect mechanics and in `MachineService::on_link` for the service response. USB serial implements the byte-stream boundary. A future TCP transport can implement the same interface. [Session](../../machine/controller_session.cpp) · [Protocol parser](../../machine/controller_protocol.cpp) · [Reconnect handling](../../service/machine_service.cpp) · [ByteStream](../../include/sentinel/machine/byte_stream.hpp) · [USB transport](../../io/usb_serial.cpp) · [Controller contract](controller.md)

## Staging and journal

`Journal::prepare` stages and hashes the original program. `Journal::append` publishes checkpoint and terminal records, and `inspect` verifies records and staged bytes for readers such as recovery. `JournalWorker` runs filesystem work away from controller I/O. The CNC Platform can read the versioned journal. [Journal](../../io/journal.cpp) · [Journal worker](../../io/journal_worker.cpp) · [Journal contract](journal.md)

## Checkpoint recovery

`RecoveryWorkflow` sequences setup confirmation, positioning, spindle authorization and replay. It uses a verified journal checkpoint, the machine profile and fresh controller evidence. The service executes its actions and hands the prepared replay to the job engine. Start at `RecoveryWorkflow::approve` for prerequisites or `plan_clearance` for the generated path. [Recovery workflow](../../service/recovery_workflow.cpp) · [Service recovery commands](../../service/recovery_commands.cpp) · [Clearance planning](../../core/recovery.cpp) · [Recovery contract](recovery.md)

## Power monitoring

The optional NUT monitor supplies UPS readings. The power policy evaluates those readings and monitor health. When the policy blocks motion, `MachineService::on_power_sample` coordinates the response with the job engine and recovery workflow. [NUT monitor](../../io/nut_monitor.cpp) · [Power policy](../../machine/power_policy.cpp) · [Service power handling](../../service/power.cpp) · [Power contract](power.md)

## Ownership and concurrency

- The machine service serializes decisions for one machine. The controller session owns controller reads and writes. Clients, recovery and power handling submit work through the service.
- The job engine and recovery workflow emit actions. The service applies them, and the controller session enforces wire order and buffer limits.
- Journal writes, travel analysis, and NUT polling run outside the controller I/O path. Client display and event polling also stay outside that path.
- Run IDs tie operations and journals together. Controller epochs distinguish current evidence from observations made before a reset or disconnect.

See the [system invariants](../invariants/README.md) for behavioral guarantees and [build and verify](../cpp-build.md#verify-a-change) for test evidence.
