# C++ architecture

Architecture for [#15](https://github.com/qprime/SentinelSender/issues/15). The owner approved the unit breakdown. Detailed behavior and acceptance cases are in the [execution contracts](execution.md).

The service owns one machine and exposes a local interface used by a thin CLI. Raspberry Pi is the deployment target. These units define ownership inside those programs. Use ordinary C++ functions and types for internal calls and keep interchangeable interfaces at the boundaries that need them, such as the controller connection.

## Units and dependencies

| Unit | Responsibility | Public interface | Direct inputs and dependencies |
| --- | --- | --- | --- |
| Controller session | Own one controller connection, parse replies, pair line responses, and manage connection epochs and realtime priority. | Open/close, discover capabilities, submit a line or realtime control, request an observation, and emit controller events. | An asynchronous byte stream and controller dialect rules. |
| Machine configuration | Load and validate Sender settings, machine profile, limits, motion prerequisites, and power and recovery settings. | Load a validated TOML configuration with actionable errors. | TOML and platform-provided paths. |
| Program and replay | Parse sendable lines, preserve physical source lines, track supported modal state, and compute replay feed changes. | Parse program bytes, apply modal state, and prepare the replay suffix. | Standard library and the defined G-code subset. |
| Job engine | Track a run, sent and accepted lines, completed boundaries, and terminal outcomes. | Start a staged program, consume events and operator intents, and produce a run snapshot and requested actions. | Program, validated settings, and typed controller observations. |
| Journal and staging | Stage and hash original program bytes, publish durable run and checkpoint records, and inspect recovery candidates. | Prepare a run, write a numbered record or power event, and verify a candidate against staged bytes. | Filesystem, SHA-256, versioned records, and the parser. |
| Power monitor and policy | Read NUT and track UPS input, battery thresholds, and monitor health. | Emit UPS readings and evaluate power transitions and motion gating. | NUT and validated power settings. |
| Recovery | Assess a staged program and checkpoint via the journal worker, calculate clearance and replay changes, and sequence approved controller actions in the service. | Plan, confirm setup, reposition, and authorize spindle preparation and replay. | Program, durable records, verified profile, and fresh controller evidence. |
| Machine service | Arbitrate machine commands and execute job, power, and approved recovery actions in order. Own the local endpoint and publish results and events. | Discover capabilities and commands, submit and query requests, read snapshots, and poll sequenced events. | All units above, local IPC, and Pi installation settings. |
| CLI and display | Translate operator inputs into service requests and present results or progress. | Local command-line arguments, exit status, JSON results, and human output. | The versioned service interface, shared with Sentinel Live. |

Shared record types carry run IDs, operation IDs, controller epochs, positions, progress, and results between units. The service is the composition root. Program, job, power policy, and recovery logic work on explicit inputs so their decisions can be tested without a controller or UPS.

## Controller connection

The controller session takes an asynchronous byte stream with open, read, write, cancel, and close operations. The USB implementation owns the device path, baud rate, and serial settings. A later TCP implementation can own the network endpoint for a Raspberry Pi connected to the AltMill by Ethernet. Machine configuration selects one endpoint per session. [Sienci controller manual](https://resources.sienci.com/view/slb-manual/)

The session owns protocol framing across arbitrary read boundaries, dialect detection, pending lines, realtime ordering, and controller observations. A dropped link ends the epoch and is handled as uncertain execution for unresolved motion. A new connection requires fresh controller evidence before motion. The service keeps transport details within the session. Clients use the local command interface.

USB serial is implemented. The frame and session tests use a controllable byte stream, including split reads and disconnection. TCP and AltMill motion remain future work. See [#17](https://github.com/qprime/SentinelSender/issues/17).

## Ownership and concurrency

- The service serializes machine decisions. The controller session is the only unit that reads from and writes to the controller. Clients, power handling, and recovery all go through those two owners.
- The job engine emits stream actions. The service drives power interruption and each approved recovery step, rechecking live state before dispatch. The session enforces protocol order and byte limits.
- Completion and checkpoint decisions use observations from the current controller epoch. Journal writes and NUT polling run outside the controller I/O path with bounded queues or deadlines. An interrupted durable write or timed-out NUT query must leave the controller responsive.
- The versioned local command interface is available to Sentinel Live and other clients. Journal files are available to the CNC Platform. Run IDs and events provide context for consumers such as Sentinel Sensor. Client or display lag stays outside the motion path.

## Related contracts

- [Commands and local IPC](commands.md) covers service lifecycle, requests, and outcomes.
- [Job preparation and journals](journal.md) documents staged files, progress, and the CNC Platform read interface.
- [Power monitoring](power.md) and [checkpoint recovery](recovery.md) describe the operator and failure paths.
