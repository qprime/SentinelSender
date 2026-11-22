# SentinelSender C++ migration

Track implementation in [#14](https://github.com/qprime/SentinelSender/issues/14). The repository currently contains
the Python prototype; the following work delivers the C++ implementation.

## Product

Implement a C++20 machine service and CLI for the Raspberry Pi with:

- GRBL/grblHAL communication over serial and TCP, with capability reporting.
- Job execution, machine commands, status, progress, alarms, and structured results.
- Validated configuration, machine profiles, and durable execution journals.
- C++ NUT/UPS monitoring and controlled power-event interruption.
- C++ checkpoint recovery with file/position verification, operator approval,
  supported retract/repositioning, spindle authorization, and warm-up.
- C++ rewind with state reconstructed at the selected target.
- C++ reduced-feed soft resume and restoration of programmed feed.
- Run identifiers and events for Sentinel Live and Sentinel Sensor.

The deployed Sender service and CLI use C++. The external simulator and policy
compiler are development tools.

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
USB serial or TCP controller
```

One asynchronous session owns controller reads and writes. Its decoder routes
acknowledgments, status, alarms, and connection events. Storage and UPS queries
run outside the controller I/O executor with bounded work and deadlines.
The CLI and passive displays consume stable results and events.

Sender publishes run context for Sensor's data association. Sensor owns sensor
adapters, acquisition, and forwarding.

The C++ implementation is developed alongside the runnable Python prototype,
using distinct executable names until deployment cutover. Repository workflow
is recorded in [AGENTS.md](../AGENTS.md).

## Policy compiler adoption

[#23](https://github.com/qprime/SentinelSender/issues/23) establishes the managed
[cpp-policy-compiler workflow](https://github.com/qprime/cpp-policy-compiler/blob/50c974060401916ad8a3dacc658496fb2295f453/docs/adopting.md)
before the C++ build scaffold. The selected profile is C++20 / GCC / application,
with a pinned tool package and corpus. The inspected source revision is
`50c974060401916ad8a3dacc658496fb2295f453`.

```sh
polc project init --root . --language-version 20 --compiler gcc --domain application
polc project build --root .
polc project check --root .
```

The adoption issue delivers:

- Authored inputs, lock, and architecture/invariant context under `.polc/`.
- Generated generation and review harnesses with provenance under
  `policy/generation/` and `policy/review/`.
- Agent routing through the corresponding `index.md` entry points.
- Project guidance reconciled with the selected standards, including layer
  boundaries, adjacent unit tests, Catch2 3, comments, and error handling.
- Reproducible regeneration and an artifact drift check wired into CI by #16.

Generated guidance supplies the C++ conventions. Project-specific decisions
belong in `.polc/`. Upgrades use `polc project diff` followed by
`polc project accept` to update the lock and both projections together.
Policy artifact freshness is checked by polc; compiler checks, behavioral tests,
and the generated review guidance assess the C++ implementation.

## Work sequence

Every issue includes implementation, tests, and documentation for its deliverable.

| Issue | Deliverable | Prerequisites |
|---|---|---|
| [#15](https://github.com/qprime/SentinelSender/issues/15) | Execution contracts and invariant mapping | — |
| [#23](https://github.com/qprime/SentinelSender/issues/23) | Policy compiler adoption and generation/review artifacts | #15 |
| [#16](https://github.com/qprime/SentinelSender/issues/16) | C++20 build, pinned dependencies, test harness, and CI | #15, #23 |
| [#17](https://github.com/qprime/SentinelSender/issues/17) | Single-owner GRBL session and serial/TCP transports | #16 |
| [#18](https://github.com/qprime/SentinelSender/issues/18) | Jobs, configuration, modal state, and durable journals | #17 |
| [#19](https://github.com/qprime/SentinelSender/issues/19) | Machine service, command catalog, CLI, and events | #17, #18 |
| [#20](https://github.com/qprime/SentinelSender/issues/20) | C++ UPS monitoring and power-event handling | #17, #18, #19 |
| [#21](https://github.com/qprime/SentinelSender/issues/21) | C++ recovery, rewind, and soft resume | #18, #19, #20 |
| [#22](https://github.com/qprime/SentinelSender/issues/22) | Native Pi validation, deployment, and C++ cutover | #15–#21, #23 |

Related work is completed by its owning stage:
[#8](https://github.com/qprime/SentinelSender/issues/8) file identity and [#9](https://github.com/qprime/SentinelSender/issues/9) soft resume in #21;
[#12](https://github.com/qprime/SentinelSender/issues/12) machine verbs in #19;
[#13](https://github.com/qprime/SentinelSender/issues/13) simulator extraction in #22.

## Contracts and compatibility

[#15](https://github.com/qprime/SentinelSender/issues/15) defines controller, connection, job, and position-validity
states; accepted/completed progress; confirmed hold; stop/abort outcomes;
recoverable boundaries; and coordinate semantics.

Power handling uses a controller/profile-specific plan based on confirmed hold,
known queue state, valid position/modes, and durable checkpoint publication.
Recovery planning produces an inspectable result before execution. Mode/offset
restoration precedes generated motion; spindle start has separate operator
authorization. Rewind reconstructs context at its selected source boundary.
Soft resume applies reduced feed over the configured supported re-entry distance.

The CNC Platform's
[sentinel_journal.py](https://github.com/qprime/tennecnc-platform/blob/main/src/tennecnc/infra/sentinel_journal.py)
reads `job.json` and numbered checkpoints. #18 delivers a tested compatible schema
or explicit versioned projection, including identity, hash, progress, and status
conventions. #19 documents CLI changes and distinguishes command submission from
completion.

## Reference baseline

Audited source:
[9d4268d](https://github.com/qprime/SentinelSender/tree/9d4268d6680985d7068b12c12bad395df8bca0a5),
approximately 1,900 Sender Python source lines.

| Area | Prototype state |
|---|---|
| Execution | Job streaming over serial/TCP |
| Configuration | TOML settings, machine profiles, G-code/modal helpers |
| Journals | JSON job/checkpoint files, latest symlink, rotation |
| Power | Monitor abstraction, NUT adapter, critical-power path |
| Recovery | Drift assessment and resume-planning helpers |
| Controls | pause/resume/status/checkpoints/recover CLI placeholders |
| Rewind | Parsed CLI option; execution pending |
| Soft resume | Stored configuration; execution pending |
| Display | Passive events and terminal renderer |
| Capability discovery | Production `$I` discovery pending |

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
| CO-2 describes MPos changing with work offsets | #15 corrected coordinate invariant |

## Verification and cutover

Planning validation at the reference baseline recorded:

- 229 collected Python tests.
- 196 passing tests in 16.44 seconds with streaming and TCP integration modules
  excluded; 13 TCP integration tests passed separately in 0.22 seconds.
- The full run stalled after 66 passing tests around streaming/pause and was
  stopped. The 20-test streaming module requires bounded baseline verification.
- macOS test environment: Python 3.14.7, pytest 9.2.0,
  pytest-asyncio 1.5.0, pyserial 3.5; an async fixture loop-scope deprecation
  warning was observed.
- Pi inspection: Debian 13.7 Trixie ARM64, GCC 14.2.0, Python 3.13.5; CMake
  installation is part of build setup.

#16 establishes reproducible build/test presets with pinned dependencies.
Scripted peers supply fragmented I/O, delayed replies, jog behavior, and fault
cases. The independent simulator supplies ordinary protocol integration;
its current instantaneous motion model provides limited execution-timing evidence.

The [Genmitsu lab notes](../README.md#genmitsu-lab-notes) record direct controller
tests, including axis observations, a delayed arc acknowledgment, and an Idle
report with drive power off. Use these as inputs to #15, #17, #19, and #20.

#22 records supervised hardware evidence for connection, machine commands, a pen
program, hold/resume, power interruption, recovery with rewind, and soft resume.
Cutover includes the complete C++ feature matrix, journal compatibility,
installation, configuration migration, service startup, rollback artifacts,
updated agent/deployment guidance, and retirement of the Python Sender.

## References

- [Boost.Asio serial ports](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview/serial_ports.html)
  and [execution serialization](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview/core/strands.html).
- [CMake presets](https://cmake.org/cmake/help/latest/manual/cmake-presets.7.html)
  and [Catch2/CTest integration](https://catch2-temp.readthedocs.io/en/latest/cmake-integration.html).
- [GRBL interface](https://github.com/gnea/grbl/blob/master/doc/markdown/interface.md)
  and [commands](https://github.com/gnea/grbl/blob/master/doc/markdown/commands.md).
- [NUT client protocol/libraries](https://networkupstools.org/docs/developer-guide.chunked/ar01s09.html).
- [Linux fsync semantics](https://man7.org/linux/man-pages/man2/fsync.2.html).
