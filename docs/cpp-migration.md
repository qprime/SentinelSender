# SentinelSender C++ migration

The software stages of the [C++20 migration](https://github.com/qprime/SentinelSender/issues/14) are complete on `main`. [#22](https://github.com/qprime/SentinelSender/issues/22) tracks target-Pi validation and deployment.

## Implementation status

- The service and CLI operate one GRBL 1.1 controller over USB serial. The session detects grblHAL for capability reporting. AltMill motion and Ethernet transport are future work.
- The service provides machine commands, streaming, versioned job journals, and local IPC for status, operation results, and events.
- Checkpoint recovery verifies staged bytes, supports rewind and reduced-feed re-entry, and requires separate approvals for setup, repositioning, and spindle preparation.
- Optional NUT monitoring handles the Pi-only UPS topology by gating motion on input loss and attempting a bounded hold during a streamed job. Initial Pi deployment leaves `[power]` unset.

See the [C++ architecture](contracts/architecture.md) for unit ownership, [build and test](cpp-build.md) for running from a checkout, and the [command guide](contracts/commands.md) for operation.

## Policy compiler adoption

[#23](https://github.com/qprime/SentinelSender/issues/23) established the managed
[cpp-policy-compiler workflow](https://github.com/qprime/cpp-policy-compiler/blob/50c974060401916ad8a3dacc658496fb2295f453/docs/adopting.md)
before the C++ build scaffold was added. Sender uses the neutral adapter and C++20 / GCC /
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
verifies the output without writing files. CI runs that check. The
generated directories include the policy compiler's reference exemplars. Sender
build targets and tests use the project source and test directories.

For an upgrade, install the candidate package in a separate environment and
run its `polc project diff --root .` to review changes. When approved, run
`polc project accept --root .` with that package and commit the new source pin,
lock, and both generated projections together. Assess C++ conformance with the
generated review guidance, compiler checks, and behavioral tests.

## Work sequence

The repository was cleaned before the C++ scaffold. The Python sender, its tests and tooling, the simulator, and the sample programs are available in Git history. The design notes and machine reference fixtures were retained.

| Issue | Deliverable | Status |
|---|---|---|
| [#15](https://github.com/qprime/SentinelSender/issues/15) | Execution contracts, invariants, and approved C++ unit boundaries | Complete |
| [#23](https://github.com/qprime/SentinelSender/issues/23) | Policy compiler adoption and generation/review artifacts | Complete |
| [#16](https://github.com/qprime/SentinelSender/issues/16) | C++20 build, pinned dependencies, test harness, and CI | Complete |
| [#17](https://github.com/qprime/SentinelSender/issues/17) | Single-owner GRBL session over USB serial | Complete |
| [#18](https://github.com/qprime/SentinelSender/issues/18) | Jobs, configuration, modal state, and durable journals | Complete |
| [#19](https://github.com/qprime/SentinelSender/issues/19) | Machine service, command catalog, CLI, and events | Complete |
| [#20](https://github.com/qprime/SentinelSender/issues/20) | Pi-only UPS monitoring and power-event handling | Complete |
| [#21](https://github.com/qprime/SentinelSender/issues/21) | Checkpoint recovery, rewind, and soft resume | Complete |
| [#22](https://github.com/qprime/SentinelSender/issues/22) | Native Pi validation and C++ deployment | Open |

[#21](https://github.com/qprime/SentinelSender/issues/21) also completed [#8](https://github.com/qprime/SentinelSender/issues/8) file identity and [#9](https://github.com/qprime/SentinelSender/issues/9) soft resume. [#19](https://github.com/qprime/SentinelSender/issues/19) completed [#12](https://github.com/qprime/SentinelSender/issues/12) machine commands.

## Contracts and compatibility

The [system invariants](invariants/README.md) define the state, position, and safety guarantees. The [architecture map](contracts/architecture.md) links to the implementation and focused contracts, including [UPS behavior](contracts/power.md) and [checkpoint recovery](contracts/recovery.md).

The CNC Platform reader consumes `job.json` and numbered records. Sender preserves that interface in [journal schema version 1](contracts/journal.md#schema-version-1). The deployed reader and configuration remain part of #22 acceptance. The [command contract](contracts/commands.md) defines the local IPC interface and distinguishes acceptance from completion.

## Reference baseline

The [prototype audit](https://github.com/qprime/SentinelSender/tree/9d4268d6680985d7068b12c12bad395df8bca0a5) supplies historical evidence for the new contracts.

The audit identified the following behavior for the C++ contracts and tests:

| Finding | Owning work |
|---|---|
| Independent response/status readers can consume each other's replies | #17 single-owner decoder |
| Completion followed acknowledgment count | #18 fresh terminal-state verification |
| Hold timeout can be reported as paused | #15/#17/#18 explicit observed outcomes |
| Critical-power retract could release held queued work | #20 hold and interruption without generated movement |
| Recovery helpers generate movement before mode restoration and combine spindle restoration | #21 ordered, operator-approved execution |
| Progress and observed position can describe different execution boundaries | #15/#18 checkpoint eligibility |
| Journal file publication lacks directory sync; latest replacement uses unlink/create | #18 durable publication and fault tests |
| The audit found incorrect coordinate wording in CO-2. The draft now states `WPos = MPos - WCO`. | #15 contract and test mapping |

## Verification and deployment

[CTest presets](cpp-build.md) cover calculation, simulated controller, service, and persistence cases. The development and sanitizer suites run on hosted Linux ARM64. Use three kinds of evidence.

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
report with drive power off. Use them as the baseline for supervised acceptance.

#22 will record supervised hardware evidence for connection, machine commands, a pen
program, hold/resume, recovery with rewind, and soft resume. The native Pi suite will exercise the power-event workflow with simulated NUT and GRBL. Deployment leaves
`[power]` unset while UPS hardware selection and commissioning are deferred.
Record the tested firmware, toolchain, build revision, and observations in #22.
Deployment also covers journal compatibility, installation, configuration
migration, service startup, rollback artifacts, and updated agent and deployment
guidance.

## References

- [Boost.Asio serial ports](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview/serial_ports.html)
  and [execution serialization](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview/core/strands.html).
- [CMake presets](https://cmake.org/cmake/help/latest/manual/cmake-presets.7.html)
  and [Catch2/CTest integration](https://catch2-temp.readthedocs.io/en/latest/cmake-integration.html).
- [Sender’s controller contract](contracts/controller.md) covers GRBL replies and realtime status.
- [NUT client protocol/libraries](https://networkupstools.org/docs/developer-guide.chunked/ar01s09.html).
- [Linux fsync semantics](https://man7.org/linux/man-pages/man2/fsync.2.html).
