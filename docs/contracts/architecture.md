# C++ architecture proposal

Architecture for [#15](https://github.com/qprime/SentinelSender/issues/15). The owner approved the unit breakdown. Detailed behavior and acceptance cases are in the [execution contracts](execution.md).

The first release runs one machine in one Pi service, with a thin CLI. These units define ownership inside those programs. Use ordinary C++ functions and types for internal calls and keep interchangeable interfaces at the boundaries that need them, such as the controller connection.

## Units and dependencies

| Unit | Responsibility | Public interface | Direct inputs and dependencies |
| --- | --- | --- | --- |
| Controller session | Own one controller connection, parse replies, pair line responses, and manage connection epochs and realtime priority. | Open/close, discover capabilities, submit a line or realtime control, request an observation, and emit controller events. | An asynchronous byte stream and controller dialect rules. |
| Machine configuration | Load and validate Sender settings, machine profile, limits, motion prerequisites, and power and recovery settings. | Load a validated settings snapshot with field-level errors. | TOML and platform-provided paths. |
| Program | Stage and identify program bytes, preserve physical line numbers, and analyze modal state and supported motion. | Open a staged program, look up the next sendable line, and reconstruct context or path geometry at a boundary. | Files, SHA-256, and the defined G-code subset. |
| Job engine | Track a run, sent and accepted lines, completed boundaries, and terminal outcomes. | Start a staged program, consume events and operator intents, and produce a run snapshot and requested actions. | Program, validated settings, and typed controller observations. |
| Journal | Publish durable job and checkpoint records and recover the newest valid records after restart. Publish the CNC Platform read interface. | Publish a snapshot or event, list and load records, and return a durability result. | Filesystem and versioned record data from the service. |
| Power monitor and policy | Read NUT, track UPS and monitor health, and propose an interruption based on verified machine state. | Emit UPS observations and evaluate the interruption steps available for a typed machine snapshot. | NUT, power settings, and controller and drive-power observations. |
| Recovery planner | Assess a checkpoint, choose a rewind target, reconstruct state, and propose a verifiable recovery and soft-resume plan. | Assess a staged program and checkpoint, return a plan with blockers or reasons, and calculate the reduced-feed segment. | Program, journal records, settings, and current machine observations. |
| Machine service | Arbitrate machine commands and execute job, power, and approved recovery actions in order. Own the local endpoint and publish results and events. | Discover capabilities and commands, submit and query requests, read snapshots, and subscribe to events. | All units above, local IPC, and Pi installation settings. |
| CLI and display | Translate operator inputs into service requests and present results or progress. | Local command-line arguments, exit status, JSON results, and human output. | The versioned service interface, shared with Sentinel Live. |

Shared record types carry run IDs, operation IDs, controller epochs, positions, progress, and results between units. The service is the composition root. Program, job, power policy, and recovery logic work on explicit inputs so their decisions can be tested without a controller or UPS.

## Controller connection

The controller session takes an asynchronous byte stream with open, read, write, cancel, and close operations. The USB implementation owns the device path, baud rate, and serial settings. A later TCP implementation can own the network endpoint for a Raspberry Pi connected to the AltMill by Ethernet. Machine configuration selects one endpoint per session. [Sienci controller manual](https://resources.sienci.com/view/slb-manual/)

The session owns protocol framing across arbitrary read boundaries, dialect detection, pending lines, realtime ordering, and controller observations. A dropped link ends the epoch and is handled as uncertain execution for unresolved motion. A new connection requires fresh controller evidence before motion. The service and clients use the same session interface for either transport.

[#17](https://github.com/qprime/SentinelSender/issues/17) delivers the USB implementation first. Its frame and session tests use a controllable byte stream, including split reads and disconnection. Add and validate the TCP implementation when the AltMill is available.

## Ownership and concurrency

- The service serializes machine decisions. The controller session is the only unit that reads from and writes to the controller. Clients, power handling, and recovery all go through those two owners.
- The job engine proposes stream actions. The power policy and recovery planner propose bounded steps. The service rechecks the relevant state before dispatch, and the session enforces protocol order and byte limits.
- Completion and checkpoint decisions use observations from the current controller epoch. Journal writes and NUT polling run outside the controller I/O path with bounded queues or deadlines. An interrupted durable write or timed-out NUT query must leave the controller responsive.
- Sentinel Live uses the same capability and command interface as the CLI. Sentinel Sensor consumes stable run IDs and events. CNC Platform reads durable records. Client or display lag stays outside the motion path.

## Decisions for review

1. Agree on the [initial recovery scope](execution.md#recovery-rewind-and-soft-resume) when #21 starts. Verified checkpoint targets and whole-block reduced-feed re-entry are simpler first-release options. The current contract also describes verified source-line targets and exact feed restoration. Agree on either scope change before implementation.
2. Read new journals with the actual CNC Platform reader before freezing the schema. Use one on-disk format. If the reader requires a transition, decide whether to update it with Sender or produce a compatibility projection.

After owner review, [#23](https://github.com/qprime/SentinelSender/issues/23) uses the approved boundaries as policy context. [#16](https://github.com/qprime/SentinelSender/issues/16) then scaffolds the agreed units. Each component issue begins by agreeing on its implementation scope with the owner.
