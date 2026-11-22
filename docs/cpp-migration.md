# SentinelSender C++ migration

Track implementation in [#14](https://github.com/qprime/SentinelSender/issues/14). SentinelSender is being reimplemented in C++20. The repository cleanup is the first step.

## Product

Implement a C++20 machine service and CLI for the Raspberry Pi with:

- GRBL/grblHAL communication over USB serial, with capability reporting.
- Job execution, machine commands, status, progress, alarms, and structured results.
- Validated configuration, machine profiles, and durable execution journals.
- C++ NUT/UPS monitoring and controlled power-event interruption.
- C++ checkpoint recovery with file/position verification, operator approval,
  supported retract/repositioning, spindle authorization, and warm-up.
- C++ rewind to a verified checkpoint with its recorded state restored.
- C++ reduced-feed soft resume and restoration of programmed feed.
- Run identifiers and events for Sentinel Live and Sentinel Sensor.

The deployed Sender service and CLI use C++. The policy compiler is a development tool.

## Architecture

```text
CLI / Sentinel Live
        |
   local IPC
        |
C++ machine service
        |
commands / jobs / journal / power / recovery
        |
single-owner GRBL session
        |
USB serial controller
```

One asynchronous session owns controller reads and writes. Its decoder routes
acknowledgments, status, alarms, and connection events. Storage and UPS queries
run outside the controller I/O executor with bounded work and deadlines.
The CLI and passive displays consume stable results and events. The first C++
release uses USB serial. The [controller connection design](contracts/architecture.md#controller-connection) keeps device I/O behind an asynchronous byte stream so a later TCP connection to the AltMill can use the same session logic.

Sender publishes run context for Sensor's data association. Sensor owns sensor
adapters, acquisition, and forwarding.

Review the [C++ architecture proposal](contracts/architecture.md) with the project owner before scaffolding. It defines the units, their responsibilities, public interfaces, and dependencies. Agree on each component’s scope as it comes up for implementation.

## Policy compiler adoption

[#23](https://github.com/qprime/SentinelSender/issues/23) establishes the managed
[cpp-policy-compiler workflow](https://github.com/qprime/cpp-policy-compiler/blob/50c974060401916ad8a3dacc658496fb2295f453/docs/adopting.md)
before the C++ build scaffold. Sender uses the neutral adapter and C++20 / GCC /
application profile. The source revision and corpus are pinned. `polc` runs in
development and CI.

From a clean checkout with Git and Python 3.12 or later, install the pinned tool
into an isolated environment under the ignored `build/` directory.

```sh
python3 -m venv build/polc-venv
build/polc-venv/bin/python -m pip install \
  'polc @ git+https://github.com/qprime/cpp-policy-compiler.git@50c974060401916ad8a3dacc658496fb2295f453'
build/polc-venv/bin/polc project build --root .
build/polc-venv/bin/polc project check --root .
```

The authored layer and invariant context lives under `.polc/`. Use `project
build` after a context change to regenerate both projections. `project check`
verifies the output without writing files. #16 adds that check to CI. The
generated directories include the policy compiler's reference exemplars. Sender
build targets and tests use the project source and test directories.

For an upgrade, install the candidate package in a separate environment and
run its `polc project diff --root .` to review changes. When approved, run
`polc project accept --root .` with that package and commit the new source pin,
lock, and both generated projections together. Assess C++ conformance with the
generated review guidance, compiler checks, and behavioral tests.

## Work sequence

Start by removing the Python sender, its tests and package tooling, the Claude configuration, and the sample G-code. The simulator was already removed. Keep the README, this migration plan, the draft behavioral invariants, and the machine reference fixtures. The previous implementation is available in Git history.

Each implementation issue delivers its behavior, tests, and documentation.

| Issue | Deliverable | Prerequisites |
|---|---|---|
| [#15](https://github.com/qprime/SentinelSender/issues/15) | Execution contracts, invariant mapping, and owner review of proposed C++ unit boundaries | Repository cleanup |
| [#23](https://github.com/qprime/SentinelSender/issues/23) | Policy compiler adoption and generation/review artifacts | #15 |
| [#16](https://github.com/qprime/SentinelSender/issues/16) | C++20 build, pinned dependencies, test harness, and CI | #15, #23 |
| [#17](https://github.com/qprime/SentinelSender/issues/17) | Single-owner GRBL session over USB serial | #16 |
| [#18](https://github.com/qprime/SentinelSender/issues/18) | Jobs, configuration, modal state, and durable journals | #17 |
| [#19](https://github.com/qprime/SentinelSender/issues/19) | Machine service, command catalog, CLI, and events | #17, #18 |
| [#20](https://github.com/qprime/SentinelSender/issues/20) | C++ UPS monitoring and power-event handling | #17, #18, #19 |
| [#21](https://github.com/qprime/SentinelSender/issues/21) | C++ recovery, rewind, and soft resume | #18, #19, #20 |
| [#22](https://github.com/qprime/SentinelSender/issues/22) | Native Pi validation and C++ deployment | #15–#21, #23 |

Related work is completed by its owning stage:
[#8](https://github.com/qprime/SentinelSender/issues/8) file identity and [#9](https://github.com/qprime/SentinelSender/issues/9) soft resume in #21;
[#12](https://github.com/qprime/SentinelSender/issues/12) machine verbs in #19.

## Contracts and compatibility

The [execution contracts and acceptance matrix](contracts/execution.md) for [#15](https://github.com/qprime/SentinelSender/issues/15) define controller, connection, job, and position-validity
states; accepted/completed progress; confirmed hold; stop/abort outcomes;
recoverable boundaries; and coordinate semantics.

Power handling uses a controller/profile-specific plan based on confirmed hold,
known queue state, valid position/modes, and durable checkpoint publication.
Recovery planning produces an inspectable result before execution. Mode/offset
restoration precedes generated motion; spindle start has separate operator
authorization. Rewind restores the selected checkpoint's recorded context.
Soft resume runs whole cutting blocks at reduced feed until the configured minimum distance is reached.

The CNC Platform's
[sentinel_journal.py](https://github.com/qprime/tennecnc-platform/blob/main/src/tennecnc/infra/sentinel_journal.py)
reads `job.json` and numbered checkpoints. #18 delivers a tested compatible schema
or explicit versioned projection, including identity, hash, progress, and status
conventions. #19 documents CLI changes and distinguishes command submission from
completion.

## Reference baseline

The [prototype audit](https://github.com/qprime/SentinelSender/tree/9d4268d6680985d7068b12c12bad395df8bca0a5) supplies historical evidence for the new contracts.

The audit identified the following behavior for the C++ contracts and tests:

| Finding | Owning work |
|---|---|
| Independent response/status readers can consume each other's replies | #17 single-owner decoder |
| Completion currently follows acknowledgment count | #18 fresh terminal-state verification |
| Hold timeout can be reported as paused | #15/#17/#18 explicit observed outcomes |
| Critical-power retract currently releases held queued work | #20 verified queue/state interruption plan |
| Recovery helpers generate movement before mode restoration and combine spindle restoration | #21 ordered, operator-approved execution |
| Progress and observed position can describe different execution boundaries | #15/#18 checkpoint eligibility |
| Journal file publication lacks directory sync; latest replacement uses unlink/create | #18 durable publication and fault tests |
| The audit found incorrect coordinate wording in CO-2. The draft now states `WPos = MPos - WCO`. | #15 contract and test mapping |

## Verification and deployment

#16 establishes reproducible CTest presets. Use three kinds of evidence:

- **Calculations and boundaries.** Check unit conversion, coordinate offsets,
  travel and clearance checks, buffer byte counts, checkpoint and replay line selection,
  and soft-resume block distance against independently calculated values. Include
  inputs on both sides of limits and incomplete or invalid inputs.
- **Controller replies and files.** Feed recorded replies and explicit event
  sequences directly into the parser and job state logic. Cover fragmented
  replies, delayed acknowledgments, a later Idle report, alarms, and disconnects.
  Use temporary directories and known JSON fixtures for checkpoint publication,
  restart scanning, file identity, and existing journal consumers.
- **Real hardware.** Verify USB serial, firmware behavior, physical travel and
  axis direction, interruption, and recovery on the Genmitsu with an operator present.

The [Genmitsu lab notes](../README.md#genmitsu-lab-notes) record direct controller
tests, including axis observations, a delayed arc acknowledgment, and an Idle
report with drive power off. Use these as inputs to #15, #17, #19, and #20.

#22 records supervised hardware evidence for connection, machine commands, a pen
program, hold/resume, power interruption, recovery with rewind, and soft resume.
Deployment includes the complete C++ feature matrix, journal compatibility,
installation, configuration migration, service startup, rollback artifacts,
and updated agent and deployment guidance.

## References

- [Boost.Asio serial ports](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview/serial_ports.html)
  and [execution serialization](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview/core/strands.html).
- [CMake presets](https://cmake.org/cmake/help/latest/manual/cmake-presets.7.html)
  and [Catch2/CTest integration](https://catch2-temp.readthedocs.io/en/latest/cmake-integration.html).
- [GRBL response messages](https://github.com/gnea/grbl/blob/master/doc/markdown/interface.md#message-summary)
  and [realtime status reports](https://github.com/gnea/grbl/blob/master/doc/markdown/interface.md#real-time-status-reports).
- [NUT client protocol/libraries](https://networkupstools.org/docs/developer-guide.chunked/ar01s09.html).
- [Linux fsync semantics](https://man7.org/linux/man-pages/man2/fsync.2.html).
