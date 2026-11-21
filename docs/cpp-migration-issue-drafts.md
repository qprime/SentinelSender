# C++ migration — approved issue specifications

Approved and posted on 2026-11-21. Track progress in [parent #14](https://github.com/qprime/SentinelSender/issues/14). Implementation has not started.
This file preserves the approved specifications; GitHub issues track current progress.
Existing #8, #9, #12, and #13 remain linked work and were not closed or replaced.

| Stage | Issue |
|---|---|
| M1 | [#15: Define the C++ migration contract and reconcile execution invariants](https://github.com/qprime/SentinelSender/issues/15) |
| M2 | [#16: Add the C++20 build, test harness, and migration scaffolding](https://github.com/qprime/SentinelSender/issues/16) |
| M3 | [#17: Implement a single-owner GRBL session with correct asynchronous I/O](https://github.com/qprime/SentinelSender/issues/17) |
| M4 | [#18: Port job execution, configuration, and durable journaling to C++](https://github.com/qprime/SentinelSender/issues/18) |
| M5 | [#19: Expose the C++ machine service and command CLI](https://github.com/qprime/SentinelSender/issues/19) |
| M6 | [#20: Implement C++ UPS monitoring and verified power-event handling](https://github.com/qprime/SentinelSender/issues/20) |
| M7 | [#21: Complete C++ recovery, rewind, and soft-resume execution](https://github.com/qprime/SentinelSender/issues/21) |
| M8 | [#22: Validate the Pi deployment and cut over the complete Sender to C++](https://github.com/qprime/SentinelSender/issues/22) |

# Parent #14: Convert SentinelSender to C++ with complete power recovery and rewind

Approved and posted on 2026-11-21. Implementation has not started. Work directly on main; do not create branches or pull requests.

## Migration stages

- [ ] #15 — M1: Define the C++ migration contract and reconcile execution invariants
- [ ] #16 — M2: Add the C++20 build, test harness, and migration scaffolding
- [ ] #17 — M3: Implement a single-owner GRBL session with correct asynchronous I/O
- [ ] #18 — M4: Port job execution, configuration, and durable journaling to C++
- [ ] #19 — M5: Expose the C++ machine service and command CLI
- [ ] #20 — M6: Implement C++ UPS monitoring and verified power-event handling
- [ ] #21 — M7: Complete C++ recovery, rewind, and soft-resume execution
- [ ] #22 — M8: Validate the Pi deployment and cut over the complete Sender to C++

## Summary

Convert SentinelSender from its early Python prototype into a C++20 machine service and CLI on the Raspberry Pi, retaining and completing the README's intended product: reliable streaming, UPS/power handling, journaling, operator-verified recovery, rewind, and soft resume.

## Motivation

The owner wants a substantial C++ application that is also appropriate for the machine-control role. Sensor acquisition/analysis are separate; they are not implemented in the current sender and do not need removal. The conversion must preserve product capability rather than mechanically port unfinished Python behavior.

## Existing Architecture

Audited main 9d4268d6680985d7068b12c12bad395df8bca0a5: about 1,900 sender source lines plus a duplicate Python GRBL simulator. Job run, journals, power-monitor plumbing, recovery helpers, profiles, and a terminal display exist. CLI control/recovery commands are stubs; rewind and soft resume are not wired. Existing open #8/#9/#12/#13 already cover related work. Audit verification: 196 tests passed in a bounded non-streaming subset and 13 TCP integration tests passed separately; the full 229-test run stalled during streaming/pause coverage and was stopped. The audit host used Python 3.14.7 / pytest 9.2 / pytest-asyncio 1.5. No CNC controller connection was opened.

## Design

Target: `CLI / Live -> local IPC -> C++ service -> core job/session/journal/power/recovery -> USB serial or TCP controller`. Use a single controller owner, separate observed versus commanded state, typed coordinate frames, and a passive event/display boundary. Stage C++ alongside Python on main, keep the independent simulator in Python, validate feature slices, and replace the runtime only at final cutover. Recommend C++20 + CMake/CTest + Boost.Asio + Catch2; dependency versions are pinned in the build milestone. No GUI, fleet coordinator, sensor adapter stack, or analysis engine is part of this parent.

## Constraint Interactions

Power/NUT monitoring, graceful interruption with supported safe retract/spindle handling, checkpoint selection, position and file checks, rewind, explicit spindle authorization/warm-up, and soft-resume feed behavior are final acceptance requirements. Preserve platform-readable journal identity/schema or provide a tested explicit version transition. No automatic startup/reconnect/restored-power motion. Apply the user's main-only workflow; no branches, worktrees, or PRs unless explicitly requested.

## Implementation

Follow M1–M8 in order, with simulator extraction (#13) coordinated without duplicating its project. M1 locks corrected contracts; M2 builds the scaffold; M3 owns protocol I/O; M4 builds jobs/journals; M5 completes machine service/verbs (#12); M6 implements power handling; M7 completes recovery/rewind/soft resume (#8/#9); M8 validates and cuts over. Each milestone includes implementation, named tests, and its documentation. A pen plot is an intermediate gate, not the end of this conversion.

## Testing Strategy

Definition of done: native Pi ARM64 build/install; serial/TCP framing and flow-control fault cases; final-Idle completion; confirmed hold; durable crash-recoverable journals; actual control CLI; UPS state changes and failure handling; hash/position-verified recovery; rewind-context reconstruction; reduced-feed re-entry; Live result compatibility; Platform journal compatibility; supervised hardware evidence. Do not require bug-for-bug Python parity. Full-suite stalls/known gaps must be made visible and addressed, not described as green.

## What NOT to do

Do not remove the power or recovery subsystem, port known protocol/recovery bugs, turn this into a sensor/fleet project, rewrite grblsim in C++, or delete the Python sender before acceptance. Do not close existing issues on translation alone.

## Files to Modify

| Area | Planned work |
|---|---|
| `cpp/`, root CMake/presets/dependency configuration (new) | C++ implementation and tests |
| `tests/contract/`, `tests/integration/` (new/relocated) | Shared fixtures and external wire/process tests |
| `deploy/`, build/install/contracts docs (new) | Pi lifecycle and interfaces |
| Python sender and duplicate simulator | Preserve during migration; retire/extract at cutover |
| README, agent instructions/personas, invariant files | Update alongside each milestone |

## Dependencies

Use existing #8 file identity, #9 soft resume, #12 machine verbs, and #13 simulator extraction as linked work. They are not automatically closed or superseded. The parent and stage issues were approved after specification review. Existing related issues remain linked work.

---

# M1 / #15: Define the C++ migration contract and reconcile execution invariants

Parent: #14
Stage: M1
Prerequisites: none; first implementation stage after this planning task.
Related existing work: #8, #9, #12, #13.

## Summary

Record the complete C++ target, acceptance matrix, and corrected execution/recovery contracts before implementing replacement behavior. Preserve power monitoring, recovery, rewind, and soft resume.

## Motivation

The README describes the intended product, while several CLI commands are stubs and some invariants conflict with the protocol or current code. A translation without this step would either omit required features or preserve unsafe assumptions.

## Existing Architecture

[CLI](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/cli.py#L28) runs jobs; lines 69–86 stub pause/resume/checkpoints/recover/status. [RecoveryManager.prepare_resume](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/recovery/manager.py#L76) returns motion commands before restoring modes. CO-2 incorrectly describes machine coordinates as shifting when work offsets change. Read all existing invariant documents and the audit in docs/cpp-migration.md.

## Design

Define separate controller, job, connection, and position-validity states. Proposed C++ value contracts: `struct MachinePositionMm { double x, y, z; };`, `struct WorkPositionMm { double x, y, z; };`, `enum class PositionValidity { unknown, observed, established };`. Document job completion, confirmed hold, stop/abort, recoverable checkpoint boundaries, file identity, rewind-line semantics, modal context, and capability-gated retract. Accepted commands are not executed commands. Record the minimum recoverable G-code subset and explicit rejection reasons for unsupported recovery cases.

## Constraint Interactions

Keep the README feature set, including NUT/UPS behavior, retract where supported, operator-confirmed recovery, rewind, and reduced-feed re-entry. Keep sensor capture/analysis outside Sender. Keep existing no-inline-comments policy unless the owner changes it. Preserve invariant IDs; explicitly amend conflicting wording rather than silently reinterpret it.

## Implementation

1. Update current/target status and map every invariant to a C++ test or explicit implementation task.
2. Pin CLI/daemon result and journal compatibility contracts, including any intentional flag changes.
3. Reconcile PW-2/RC-4/RC-5: controlled retract requires known modes, position, and safe queue handling; it must never resume queued cutting merely to append a retract.
4. Document legacy checkpoint inspection versus resume eligibility and existing platform journal consumers.

## Testing Strategy

Contract review cases: `final_ack_is_not_motion_complete`, `hold_timeout_is_not_paused`, `unknown_position_blocks_recovery`, `modal_restore_does_not_start_spindle`, `rewind_reconstructs_target_context`, `changed_program_cannot_reuse_old_progress`. Every target feature must have a named acceptance case and owning milestone. This ticket changes documentation/contracts, not motion code.

## What NOT to do

Do not drop UPS/recovery/rewind to make the conversion smaller. Do not treat the Python implementation or simulator as a complete correctness oracle. Do not create branches or PRs.

## Files to Modify

| File | Change |
|---|---|
| `docs/cpp-migration.md` | Finalize accepted contracts |
| `docs/invariants/*.md` | Reconcile language-specific or inconsistent requirements |
| `README.md`, `CLAUDE.md`, `.claude/commands/*.md` | Align target, workflow, and migration guidance; retain clearly marked legacy commands |
| `docs/contracts/execution.md` (new) | State, position, capability, result, and recovery contracts |

## Dependencies

First migration implementation ticket. Existing #8, #9, #12, and #13 remain open and linked; update their specifications in their owning stages.

---

# M2 / #16: Add the C++20 build, test harness, and migration scaffolding

Parent: #14
Stage: M2
Prerequisites: #15.

## Summary

Introduce a reproducible C++20 build alongside the existing Python sender, without switching the production entry point.

## Motivation

The Pi already has GCC 14.2 on Debian 13 ARM64, but CMake is absent. A small tested build validates the actual target and dependency choices before substantial porting.

## Existing Architecture

The repository currently builds only Python packages through pyproject.toml and has no CMake project or CI workflow. The sender is about 1,900 source lines, excluding its co-located simulator; tests cover both packages.

## Design

Use a permanent `cpp/` tree with `include/sentinel/`, `src/`, `apps/`, and `tests/`. Root CMake builds `sentinel_core`, a migration CLI executable, and Catch2/CTest tests. Boost.Asio supplies asynchronous serial/TCP/timers; evaluate and pin JSON, TOML, CLI, and SHA-256 dependencies in this ticket. Prefer a small dependency set; use a maintained cryptographic library rather than implementing SHA-256. CMake presets describe debug, release, and sanitizer builds. Exact dependency versions are committed, not floating latest downloads.

## Constraint Interactions

Linux ARM64 is the deployment target; macOS is a development/test host. Keep Python runnable until the cutover acceptance stage. Keep the independent simulator in Python. Development dependencies may include Python; the final Sender runtime must not require Python.

## Implementation

1. Add root/cpp CMake targets and pinned dependency configuration.
2. Build a non-motion version/help executable under a distinct migration name.
3. Add a typed-value smoke test and scripted-wire harness skeleton.
4. Document setup and run native builds on Linux ARM64 and macOS. Add appropriate CI jobs without assuming hosted runners can reach the lab.

## Testing Strategy

Named cases: `build.version_and_help`, `types.coordinate_frames_are_distinct`, `dependencies.offline_rebuild_after_cache`. Proposed commands after presets exist: `cmake --preset dev`, `cmake --build --preset dev`, `ctest --preset dev --output-on-failure`. Compile with warnings enabled; add ASan/UBSan presets and a separate suitable race-check build.

## What NOT to do

Do not replace sentinel-send yet, rewrite the simulator, require containers/Kubernetes, or add a GUI/network fleet stack. Do not install packages on the Pi without the authorized implementation step.

## Files to Modify

| File | Change |
|---|---|
| `CMakeLists.txt`, `CMakePresets.json` (new) | Reproducible build/test entry points |
| `cmake/dependencies.cmake` (new) | Explicit dependency versions |
| `cpp/CMakeLists.txt`, `cpp/apps/`, `cpp/include/sentinel/`, `cpp/src/`, `cpp/tests/` (new) | C++ targets and smoke harness |
| `.github/workflows/cpp.yml` (new), `.gitignore` | CI and generated-output exclusions |
| `docs/build.md` (new) | Native Linux ARM64/macOS setup |

## Dependencies

M1. The Asio/Catch2/CMake references are linked in the parent migration plan; dependency feasibility is verified here rather than presumed.

---

# M3 / #17: Implement a single-owner GRBL session with correct asynchronous I/O

Parent: #14
Stage: M3
Prerequisites: #15, #16.
Related existing work: #13.

## Summary

Implement serial and TCP sessions with one read/dispatch path, ordered writes, flow control, realtime controls, and explicit connection epochs.

## Motivation

The current status reader can consume an acknowledgment intended for the sender. C++ should correct the ownership model instead of reproducing the competing reads and locks.

## Existing Architecture

[GrblConnection.read_response/query_status](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/executor/grbl.py#L70) read independently. [StreamingJob._send_loop](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/executor/streaming.py#L209) and status loop coordinate through a blocking lock. The audit reproduced query_status consuming an ok while pending_count remained one.

## Design

One Asio execution context owns each controller session. One decoder dispatches acknowledgments, status, alarms, startup/build messages, and other supported replies. Proposed boundary: `using ControllerEvent = std::variant<Ack, StatusReport, Alarm, Startup, ConnectionFault>;`. A write arbiter handles partial writes, serialized buffers, and prioritizes realtime bytes without violating an active write's ownership. Queue accounting consumes one pending line on either ok or error, never on status. Reconnection/reset invalidates stale pending state and position confidence.

## Constraint Interactions

Follow the verified controller dialect and capacity; do not assume every GRBL-compatible device has identical buffers or extensions. Readiness must be established before motion; an empty read is not a ready banner. Do not automatically reset a possibly running controller merely to obtain a banner. Blocking work must not delay hold/cancellation processing.

## Implementation

1. Add bounded framing and typed event decoding.
2. Add serial/TCP transports with owned buffers, deadlines, EOF/reset handling, and cancellation.
3. Implement one pending-line FIFO and connection-epoch handling.
4. Add capability discovery/reporting and explicit unsupported results.

## Testing Strategy

`protocol.status_between_acks`, `protocol.error_consumes_one_pending_line`, `protocol.partial_reads_and_writes`, `protocol.alarm_has_no_position`, `session.hold_while_read_pending`, `session.timeout_does_not_mean_ready`, `session.reset_invalidates_epoch`, `session.disconnect_preserves_uncertain_result`. Use scripted peers for byte fragmentation and delayed replies; run ordinary cases against grblsim too. Verify with CTest and sanitizer presets.

## What NOT to do

Do not let CLI, status polling, or Sensor open/read the same controller independently. Do not report a write as accepted/executed before the corresponding observations. Do not implement machining geometry or sensor acquisition.

## Files to Modify

| File | Change |
|---|---|
| `cpp/include/sentinel/protocol.hpp`, `cpp/src/protocol.cpp` (new) | Decoder and event types |
| `cpp/include/sentinel/session.hpp`, `cpp/src/session.cpp` (new) | Single-owner session and flow control |
| `cpp/src/serial_transport.cpp`, `cpp/src/tcp_transport.cpp` (new) | Asio transports |
| `cpp/tests/test_protocol.cpp`, `cpp/tests/test_session.cpp` (new) | Scripted-wire cases |
| `docs/contracts/controller.md` (new) | Wire, capability, and reconnect contract |

## Dependencies

M1–M2. Coordinate simulator extraction through existing #13; do not require simulator motion realism before writing scripted delayed-Idle tests.

---

# M4 / #18: Port job execution, configuration, and durable journaling to C++

Parent: #14
Stage: M4
Prerequisites: #17.

## Summary

Build the job engine and checkpoint store on the C++ session, with explicit progress meanings, confirmed completion, and compatible persisted records.

## Motivation

Power recovery depends on trustworthy persistence and execution boundaries. The current sender equates acknowledged lines with job completion and snapshots the latest status separately from accepted progress.

## Existing Architecture

[Sender.is_complete](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/executor/sender.py#L95) checks ack count only. [JournalWriter](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/journal/writer.py#L43) writes JSON/checkpoint symlinks; _write_atomic at line 118 fsyncs a file then renames without syncing its parent directory. [StreamingJob._write_checkpoint](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/executor/streaming.py#L428) combines latest status with accepted-line state. TOML config/profiles and modal parsing exist.

## Design

Separate source-file indices, transmitted lines, accepted lines, and known completed boundaries. A job completes only after all required replies and a fresh valid terminal controller observation, without a pending alarm/fault. Proposed records: `struct JobResult { JobId id; JobOutcome outcome; Progress progress; std::optional<ControllerFault> fault; };` and an immutable checkpoint carrying identity, modes/offsets, observed position/validity, and resume eligibility. Keep raw program text separate from metadata parsing; reject unsupported recovery semantics explicitly. Use atomic file replacement, directory durability on the supported filesystem, atomic latest-pointer publication, and recovery scanning. Isolate disk work from controller I/O with bounded work queues.

## Constraint Interactions

Preserve current job.json/checkpoint_NNN.json fields and sha256 prefix for the platform's read-only journal adapter, or supply an explicitly versioned compatibility projection. New stopped/failed/uncertain outcomes must be documented; do not silently reinterpret old line_number values. Old checkpoints may remain inspectable without automatically being resume-eligible.

## Implementation

1. Port validated config/profile and modal/value models.
2. Add job state transitions, progress events, error/alarm/timeout outcomes, and final-Idle verification.
3. Add durable job/checkpoint/latest updates and rotation/restart scanning.
4. Add fixtures for the existing platform reader and terminal-state extensions. Preserve observed unknown values instead of zeros.

## Testing Strategy

`job.final_ack_waits_for_idle`, `job.error_and_alarm_are_terminal_results`, `job.comment_lines_keep_source_mapping`, `journal.crash_between_publish_steps`, `journal.disk_full_stops_claiming_durability`, `journal.latest_missing_scans_records`, `journal.rotation_preserves_latest`, `compat.platform_reads_legacy_projection`, `modal.units_distance_offsets_are_explicit`. CTest plus fault-injected subprocess/storage tests; no power-loss guarantee inferred only from ordinary unit tests.

## What NOT to do

Do not treat periodic progress snapshots as exact executed checkpoints. Do not port parser mistakes or fabricate machine position. Do not introduce a database/server solely for the migration.

## Files to Modify

| File | Change |
|---|---|
| `cpp/include/sentinel/job.hpp`, `cpp/src/job.cpp` (new) | Job state/progress/result |
| `cpp/src/config.cpp`, `cpp/src/machine_profile.cpp`, `cpp/src/modal_state.cpp` (new) | Validated models |
| `cpp/include/sentinel/journal.hpp`, `cpp/src/journal.cpp` (new) | Durable persistence |
| `cpp/tests/test_job.cpp`, `cpp/tests/test_journal.cpp`, `tests/contract/` (new) | Semantics, faults, compatibility fixtures |
| `docs/contracts/journal.md` (new) | Schema/version/legacy policy |

## Dependencies

M3. Coordinate the journal boundary with tennecnc-platform's existing sentinel_journal.py reader. This does not add platform control or fleet management.

---

# M5 / #19: Expose the C++ machine service and command CLI

Parent: #14
Stage: M5
Prerequisites: #17, #18.
Related existing work: #12.

## Summary

Implement the persistent Pi service and thin CLI using the existing machine-verb issue #12 as the command requirements, not a second independent command implementation.

## Motivation

Separate CLI invocations must share one controller owner so pause/status/jog can operate consistently while a job is running and survive a remote client disconnect.

## Existing Architecture

[CLI commands](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/cli.py#L69) are mostly stubs; there is no daemon or external control channel. [Display](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/display.py#L1) is already a passive event boundary worth retaining conceptually. Existing #12 describes a declarative machine vocabulary and structured stdout.

## Design

A C++ daemon owns the core/session/job engine. The CLI uses a local, permission-restricted IPC endpoint; SSH can invoke that CLI on the Pi. Proposed API: `CommandResult execute(const CommandRequest& request);`, with typed verbs, request identity, before/after observations, errors, and run identity. A single versioned command catalog is discoverable to Live, and execution rechecks actual state. Implement home, unlock, jog/jog-cancel, work-zero, run, hold/resume, status, and checkpoint inspection; recovery dispatch is completed in M7. JSON output is stable and machine-readable; human progress is a passive sink.

## Constraint Interactions

Preserve the user's vocabulary and document any legacy --port/--machine invocation changes explicitly. A successful submission is distinct from a physically completed command/job. Client reconnect/retry must not repeat a jog or job accidentally. No automatic unlock, resume, or re-run at service restart. Sensor consumes run/events separately; it never owns controller I/O.

## Implementation

1. Finalize #12's catalog ownership: Sender owns executable capabilities/preconditions; Live consumes the published vocabulary.
2. Add daemon lifecycle/local IPC, CLI parsing, structured results and meaningful exit status.
3. Add human output with cleanup/non-TTY behavior; port display semantics, not all ANSI rendering at once.
4. Add documented stage/start/status/hold workflows for a job local to the Pi.

## Testing Strategy

`service.single_controller_owner`, `service.rejects_disallowed_verb`, `service.client_disconnect_keeps_defined_job_policy`, `service.restart_does_not_replay`, `cli.controller_error_is_nonzero`, `cli.json_stdout_is_clean`, `commands.jog_cancel_preserves_modal_state`, `display.failure_closes_sink`. Use a scripted jog-capable peer until qprime/sim adds $J=. CTest subprocess tests exercise actual CLI/service boundaries.

## What NOT to do

Do not add HTTP/WebSocket, a browser UI, fleet scheduling, or arbitrary shell/G-code commands through a conversational verb. Do not silently spawn a second controller connection.

## Files to Modify

| File | Change |
|---|---|
| `cpp/apps/sentineld.cpp`, `cpp/apps/sentinel_send.cpp` (new) | Service and CLI |
| `cpp/src/commands.cpp`, `cpp/src/local_ipc.cpp`, `cpp/src/display.cpp` (new) | Catalog, IPC, event sinks |
| `config/commands.json` (new) | Versioned command catalog |
| `cpp/tests/test_service.cpp`, `tests/contract/cli/` (new) | Process/catalog/result checks |
| `docs/contracts/commands.md` (new), `README.md` | Interface and workflow |
| Issue #12 | Complete its C++ implementation specification and acceptance mapping |

## Dependencies

M3–M4; reuse existing #12 instead of creating a competing machine-verb feature ticket. Recovery remains incomplete until M7.

---

# M6 / #20: Implement C++ UPS monitoring and verified power-event handling

Parent: #14
Stage: M6
Prerequisites: #15, #17, #18, #19.

## Summary

Retain the power subsystem and implement NUT monitoring, logged power transitions, and a tested controller-specific interruption sequence.

## Motivation

Power flicker recovery is a central product requirement. The current critical-power path can resume held queued cutting before appending a retract, so it must be redesigned around observed state and queue semantics.

## Existing Architecture

[PowerMonitor](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/power/monitor.py#L15) and [NutPowerMonitor](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/power/nut.py#L9) exist. [StreamingJob._emergency_shutdown](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/executor/streaming.py#L367) holds/checkpoints, resumes, then appends G0 Z; _wait_for_state at line 421 silently returns after a timeout. README/PW invariants describe the intended power behavior.

## Design

Represent power source state and monitor health separately. Preserve normal/battery-warning/critical/restored events and configurable polling/critical thresholds; monitor communication failure is advisory, not evidence of critical power. Proposed boundary: `struct PowerObservation { PowerState state; MonitorHealth health; std::chrono::steady_clock::time_point observed; };`. Use bounded NUT queries through the maintained client library or a narrowly tested Asio adapter; blocking library calls belong off the control executor. A power policy drives confirmed hold, durable checkpoint, supported safe retract/spindle handling, and controlled exit. Retraction remains required where supported and valid, but cannot use cycle-start to release unknown queued cutting.

## Constraint Interactions

Do not remove power behavior because Sensor is separate; UPS handling is job control. A stale/failed query cannot claim confirmed hold or safe retract. Machine power actually lost can invalidate position and prevent motion. Hardware emergency stopping remains independent. Unknown states produce explicit interrupted/blocked results and retained evidence.

## Implementation

1. Add an injectable monitor with bounded query/deadline behavior and NUT configuration.
2. Log all transitions without conflating restored supply with permission to resume a job.
3. Implement and document each supported controller/profile interruption sequence, including verified parking/retract preconditions and failure outcomes.
4. Coordinate persistence and service shutdown without library-level process exit.

## Testing Strategy

`power.normal_warning_critical_restored`, `power.monitor_outage_is_advisory`, `power.slow_nut_does_not_delay_hold`, `power.hold_timeout_blocks_retract`, `power.no_cycle_start_to_drain_cutting`, `power.position_unknown_blocks_motion`, `power.checkpoint_failure_is_reported`, `power.supported_retract_then_spindle_shutdown`. Use a fake NUT endpoint and scripted controller before supervised hardware interruption tests.

## What NOT to do

Do not delete the UPS subsystem, classify sensor data, or automatically resume when mains returns. Do not copy the existing unconditional shutdown sequence without validating the controller behavior.

## Files to Modify

| File | Change |
|---|---|
| `cpp/include/sentinel/power.hpp`, `cpp/src/power.cpp`, `cpp/src/nut_monitor.cpp` (new) | Observations, monitor and policy |
| `cpp/src/job.cpp`, `cpp/src/session.cpp` (new targets) | Confirmed interruption and shutdown |
| `cpp/tests/test_power.cpp`, `tests/contract/power/` (new) | NUT/controller fault cases |
| `docs/invariants/power.md`, `docs/contracts/power.md` (new contract) | Reconciled sequences and guarantees |

## Dependencies

M1 and M3–M5. NUT support is part of final conversion acceptance, even if optional at runtime.

---

# M7 / #21: Complete C++ recovery, rewind, and soft-resume execution

Parent: #14
Stage: M7
Prerequisites: #17, #18, #19, #20.
Related existing work: #8, #9.

## Summary

Implement the full operator-reviewed recovery workflow, including file identity, selectable checkpoints, rewind, state reconstruction, position verification, spindle confirmation, and reduced-feed re-entry.

## Motivation

These are required product features rather than optional follow-ons. Current helpers do not implement the recovery CLI, rewind, file verification, or soft-resume execution.

## Existing Architecture

[RecoveryManager.assess/prepare_resume](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/recovery/manager.py#L41) assess reported work-position drift and return commands; safe Z currently precedes mode restoration, and modal restoration can include spindle start. [CLI](https://github.com/qprime/SentinelSender/blob/9d4268d6680985d7068b12c12bad395df8bca0a5/src/sentinel/cli.py#L81) prints a recovery stub; --rewind is parsed at line 119 but unused. Existing #8 and #9 track file identity and soft resume.

## Design

Separate assessment/planning from execution. Proposed interface: `RecoveryAssessment assess(const Checkpoint&, const ProgramIdentity&, const MachineSnapshot&);` and `RecoveryPlan plan(const RecoveryRequest&, const RecoveryAssessment&);`. Planning emits no device writes. Reconstruct context at the selected rewind target, not merely at the later checkpoint; verify a supported resumable boundary. Restore the required modes/offsets before generated motion while keeping spindle start separate and operator-authorized. Verify current position/readiness after any re-home/re-probe; unknown or inconsistent state blocks recovery. Apply and restore reduced cutting feed for the configured re-entry distance, covering supported linear/arc motions and units.

## Constraint Interactions

Do not silently discard rewind/retract/soft resume. Inability to prove a supported recovery case produces an explicit blocked plan, not a guessed restart location. A changed program cannot silently reuse old line mapping; any replacement must be a newly validated plan. A coordinate report alone is not proof that an open-loop machine physically retained position. Resume versus checkpoint recovery are distinct workflows.

## Implementation

1. Implement assessment, file hashing, checkpoint selection, and typed rejection reasons (#8).
2. Define and implement --rewind source-line/boundary semantics and prefix modal reconstruction.
3. Execute approved re-home/re-probe/restore/retract/reposition/spindle/warm-up steps with observations and deadlines.
4. Implement reduced-feed re-entry and restoration (#9), then wire actual recover/resume/checkpoint CLI operations.
5. Preserve the audit trail of chosen target, assumptions, approvals, and result.

## Testing Strategy

`recovery.changed_file_blocks`, `recovery.null_or_stale_position_blocks`, `recovery.drift_requires_setup`, `recovery.restore_modes_before_first_motion`, `recovery.no_spindle_without_confirmation`, `rewind.reconstructs_modes_at_target`, `rewind.rejects_unsupported_boundary`, `soft_resume.linear_and_arc_distance`, `soft_resume.restores_programmed_feed`, `recovery.interruption_during_recovery_remains_recoverable`. Test fake wire and durable records first, then a supervised non-cutting/pen demonstration before cutting recovery.

## What NOT to do

Do not equate last acknowledgment with physical execution, replay a mutated program blindly, or let a daemon restart authorize motion. Do not implement a new CAM system to recover unsupported programs.

## Files to Modify

| File | Change |
|---|---|
| `cpp/include/sentinel/recovery.hpp`, `cpp/src/recovery.cpp`, `cpp/src/rewind.cpp`, `cpp/src/soft_resume.cpp` (new) | Recovery planning/execution |
| `cpp/src/modal_state.cpp`, `cpp/src/journal.cpp`, `cpp/apps/sentinel_send.cpp` (new targets) | Context, persistence, CLI wiring |
| `cpp/tests/test_recovery.cpp`, `cpp/tests/test_rewind.cpp`, `cpp/tests/test_soft_resume.cpp` (new) | Required cases |
| `docs/invariants/recovery.md`, `docs/contracts/recovery.md` (new contract) | Exact supported guarantees |
| Issues #8 and #9 | Link and complete their requirements in this C++ work |

## Dependencies

M3–M6 and reconciled M1 contracts. Do not close #8 or #9 merely because a C++ file exists; close only after their behavior is demonstrated.

---

# M8 / #22: Validate the Pi deployment and cut over the complete Sender to C++

Parent: #14
Stage: M8
Prerequisites: #15, #16, #17, #18, #19, #20, #21.
Related existing work: #13.

## Summary

Make the C++ service/CLI the documented implementation only after the full target feature set passes, then retire the Python sender and obsolete agent tooling.

## Motivation

A basic streamed square is useful intermediate evidence but does not complete a conversion whose product includes UPS recovery, rewind, and soft resume.

## Existing Architecture

Python sentinel-send is the active entry point; qprime/sim already exists separately, but the duplicate simulator remains in this repository (#13). CLAUDE.md, the hook, command personas, pyproject.toml, and README currently assume Python. The CNC Platform consumes JSON journals; Live expects a CLI/result boundary.

## Design

Stage the C++ build alongside Python on main and switch the entry point once M1–M7 acceptance is complete. Deploy a supervised Linux service with one configured machine/session, restrictive local IPC, explicit startup behavior, and no job replay on restart. Keep grblsim a pinned external development tool; do not convert it to C++. Use a versioned executable/config backup for rollback, not a branch-based workflow.

## Constraint Interactions

All repository work goes directly to main, with buildable steps and clear status. Preserve journals/configuration or provide an explicit upgrade/compatibility path. Sensor/Vib/analysis/fleet UI remain outside this conversion. Keep controller profiles needed by the sender even if simulator fixture copies move elsewhere.

## Implementation

1. Complete #13's extraction against the actual external simulator revision while preserving sender-owned integration tests and useful machine-profile examples.
2. Run C++ contracts, fault-injection, CLI/service, compatibility, and native Pi tests.
3. Execute a staged supervised hardware matrix: read-only connection, jog/home/zero, pen program, hold/resume, power-policy behavior, recovery/rewind/soft re-entry.
4. Switch documented CLI/service installation and remove Python sender code/dependencies/hooks only after acceptance and rollback artifacts exist.
5. Update README, CLAUDE/personas, all invariant mappings, install/service instructions, and the parent checklist.

## Testing Strategy

`deployment.native_arm64_install`, `deployment.stop_restart_no_motion`, `integration.live_cli_contract`, `compat.platform_journal_fixture`, `hardware.pen_job`, `hardware.hold_resume`, `hardware.power_interruption`, `hardware.recover_with_rewind`, `hardware.soft_resume`. Record firmware, toolchain, build revision, actual results and limitations. Run CTest/sanitizers on suitable hosts and the Python simulator's own checks in its repository. Do not claim hardware tests from simulator success.

## What NOT to do

Do not remove Python at the beginning, leave documentation promising unimplemented recovery, create migration branches/PRs, or expand into sensor collection and fleet orchestration.

## Files to Modify

| File | Change |
|---|---|
| `deploy/sentineld.service`, `deploy/install.sh`, `docs/deployment.md` (new) | Pi lifecycle and rollback |
| `src/sentinel/`, obsolete Python packaging/hooks | Retire after acceptance |
| `src/grblsim/`, simulator-only tests | Finish extraction via #13 |
| `tests/integration/`, machine profiles/contract fixtures | Preserve external integration evidence |
| `README.md`, `CLAUDE.md`, `.claude/`, `docs/invariants/` | Complete C++ documentation/tooling |
| Parent issue and existing #8/#9/#12/#13 | Close only their demonstrated outcomes |

## Dependencies

M1–M7 and existing #13. Cutover does not count as complete while power recovery, rewind, or soft resume are still placeholders.

---
