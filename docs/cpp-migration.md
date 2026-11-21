# SentinelSender — C++ migration plan

Status: plan approved and GitHub issues posted on 2026-11-21.
Track the conversion in [parent issue #14](https://github.com/qprime/SentinelSender/issues/14).
Implementation has not started; this update publishes planning and tracking only.

## Product target

The README's intended product remains the target. Convert the implementation
language and complete its unfinished behavior; do not reduce scope to a basic
G-code streamer.

Required at final cutover:

- GRBL serial/TCP communication and capability reporting.
- Job execution, controller state, progress, alarms, and a usable command CLI.
- Durable execution journals and checkpoint selection.
- UPS/NUT monitoring and defined power-event interruption behavior.
- Position/file-verified, operator-approved recovery with supported retract,
  repositioning, explicit spindle authorization, and warm-up.
- Rewind with reconstructed state at the selected target.
- Reduced-feed soft resume and restoration of programmed feed.
- A persistent machine service on the Pi with a thin CLI, passive display/event
  boundary, and stable execution results for Sentinel Live.

Vibration/camera/audio acquisition, Sensor adapters, analysis, and fleet/business
coordination are outside Sender. UPS handling remains part of Sender's job-control
responsibility; it is not removed with sensor collection.

Use the existing name SentinelSender and CLI name sentinel-send unless the owner
separately requests a rename.

## What exists at the audited baseline

Source revision: [9d4268d](https://github.com/qprime/SentinelSender/tree/9d4268d6680985d7068b12c12bad395df8bca0a5).
Approximately 1,900 sender Python source lines, excluding the co-located simulator.

| Area | Current implementation |
|---|---|
| Job run | CLI wired to StreamingJob; serial and TCP transports |
| Models/configuration | G-code/modal helpers, TOML configuration and machine profiles |
| Journals | JSON job metadata, numbered checkpoints, latest symlink, rotation |
| Power | Generic monitor, NUT adapter, async loop and critical-power path |
| Recovery | Drift assessment and resume-command planning helpers |
| Rewind | CLI option parsed; no rewind execution |
| Soft resume | Configuration stored; no reduced-feed execution |
| Controls | pause/resume/status/checkpoints/recover CLI commands are stubs |
| Display | Passive event interface plus terminal renderer |
| Sensors | No vibration, camera, audio, or accelerometer acquisition found in sender source |
| grblHAL | README describes feature discovery; production sender has no implemented $I discovery path |

Power/recovery are real project requirements, even where the prototype is
incomplete. Feature descriptions in the README should be read as the intended
product, not proof of a completed hardware demonstration.

## Audit findings the C++ design must address

1. **One reader must own the controller stream.** grbl.py:70–80 has independent
   response and status reads. A fake-wire reproduction showed query_status
   consuming an ok while pending_count remained one.
2. **Accepted is different from physically complete.** sender.py:95–97 checks
   acknowledged-line count. A reproduction marked a one-line program complete
   after ok without querying controller state.
3. **Hold and timeout are explicit outcomes.** streaming.py:181 can transition
   PAUSED without confirming a stopped hold; _wait_for_state at line 421 returns
   silently on timeout.
4. **Power retract needs a validated queue/state sequence.** streaming.py:367
   resumes after hold before appending G0 Z. This can release queued cutting.
   Keep the retract feature, but define and test supported safe behavior.
5. **Recovery planning must not cause unexpected motion/spindle start.**
   recovery/manager.py:76 emits G0 before restoring units/distance/WCS; modal
   restoration may include M3/M4. File identity, rewind, and soft resume remain
   unwired.
6. **A checkpoint needs coherent execution meaning.** current snapshots combine
   accepted progress with separately observed position. Periodic progress records
   are not automatically exact resume points. Define resume eligibility and
   reconstruct context at a rewind target.
7. **Durability includes metadata publication.** journal/writer.py:118 flushes
   the file but not its parent directory; latest-symlink replacement is
   unlink/create. Specify supported filesystem guarantees and fault-test the
   publication order.
8. **Reconcile the specifications too.** CO-2 incorrectly says MPos changes with
   work offsets. Amend contradictory invariant text explicitly, preserve IDs,
   and map each accepted rule to tests.

These are design/reproduction findings, not a claim that every failure has
been exercised on real hardware.

## Recommended architecture and migration method

Stage a C++ implementation alongside the Python prototype in this same
repository, working directly on main. Keep Python runnable until final acceptance.
Use separate executable names during development to prevent accidental cutover.

```text
CLI / Sentinel Live
        |
   local IPC
        |
C++ machine service
        |
core: command validation / jobs / journal / power / recovery
        |
single-owner GRBL session
        |
USB serial or TCP controller
```

One asynchronous session owns all controller reads and writes. Typed events
separate acknowledgments, status, alarms, and connection changes. Blocking disk
or UPS operations do not run on the controller executor. The CLI and display
consume stable results/events rather than reaching into protocol internals.

Recommended baseline: C++20, CMake presets, CTest/Catch2, and Boost.Asio.
Pin exact dependency versions in the build milestone. Choose maintained JSON,
TOML, CLI, and SHA-256 support there rather than inventing parsers or cryptography.
Do not require HTTP, WebSocket, a GUI, or a fleet service for the first machine
host. SSH can invoke the local CLI on the Pi.

Keep the independent Python simulator as a development tool. Its current
instantaneous motion and absent jog support cannot prove delayed-Idle completion,
jog correctness, or physical recovery. Add independent scripted-wire cases and
supervised hardware tests. Do not preserve known Python bugs as parity targets.

## Work sequence

Each stage includes its implementation, tests, and documentation.

| Stage | Deliverable | Depends on | Issue |
|---|---|---|---|
| M1 | Accepted contracts, invariant corrections, compatibility and complete feature matrix | Owner review | [#15](https://github.com/qprime/SentinelSender/issues/15) |
| M2 | C++20 build, pinned dependencies, CTest and test harness | M1 | [#16](https://github.com/qprime/SentinelSender/issues/16) |
| M3 | Correct single-owner GRBL session, serial/TCP and connection state | M2 | [#17](https://github.com/qprime/SentinelSender/issues/17) |
| M4 | Job engine, validated configuration, durable compatible journals | M3 | [#18](https://github.com/qprime/SentinelSender/issues/18) |
| M5 | Persistent Pi service, thin CLI, machine verbs and structured results | M3–M4; existing #12 | [#19](https://github.com/qprime/SentinelSender/issues/19) |
| M6 | UPS/NUT monitoring and verified power-event handling | M3–M5 | [#20](https://github.com/qprime/SentinelSender/issues/20) |
| M7 | Full recovery, rewind and soft-resume execution | M4–M6; existing #8/#9 | [#21](https://github.com/qprime/SentinelSender/issues/21) |
| M8 | Pi/hardware validation, compatibility, complete cutover and Python cleanup | M1–M7; existing #13 | [#22](https://github.com/qprime/SentinelSender/issues/22) |

A successful pen square is an intermediate milestone. It does not finish the
conversion while recovery, rewind, power behavior, or soft resume are placeholders.

Existing issues remain linked work:
[#8](https://github.com/qprime/SentinelSender/issues/8) file identity,
[#9](https://github.com/qprime/SentinelSender/issues/9) soft resume,
[#12](https://github.com/qprime/SentinelSender/issues/12) machine verbs, and
[#13](https://github.com/qprime/SentinelSender/issues/13) simulator extraction.
Do not duplicate or silently close them. The receiving simulator repo already
exists; retain sender-owned profiles and integration fixtures as needed.

## Compatibility and cutover

The CNC Platform's existing
[sentinel_journal.py](https://github.com/qprime/tennecnc-platform/blob/main/src/tennecnc/infra/sentinel_journal.py)
reads job.json and numbered checkpoint files. Preserve its consumed identity,
field, status, and file-hash conventions or provide a tested explicit version
transition. Document new failed/stopped/uncertain outcomes rather than silently
relabeling them.

Keep CLI command names where practical. Explicitly document changes to legacy
port/profile flags when moving controller ownership into the service. Separate
submission acceptance from final execution success; controller errors produce
nonzero CLI results. Service restart or restored power never authorizes motion.

Final cutover includes complete C++ documentation, agent instructions, deployment,
rollback using a saved version/configuration, and retirement of obsolete Python
sender code/tooling. No branch/PR workflow is introduced.

## Verification completed during planning

- Source snapshot pinned to the revision above; no production source edited.
- 229 tests collected.
- 196 tests passed in 16.44 seconds with streaming and TCP integration modules
  excluded.
- 13 TCP protocol integration tests passed separately in 0.22 seconds.
- The full run stalled after 66 passing tests around streaming/pause coverage
  and was stopped. The 20-test streaming module is not certified green.
- Audit environment: macOS, Python 3.14.7, pytest 9.2.0,
  pytest-asyncio 1.5.0, pyserial 3.5. The async fixture loop-scope setting emitted
  a deprecation warning. This run is not a substitute for a pinned CI baseline.
- Pi inspected read-only: Debian 13.7 Trixie ARM64, GCC 14.2.0, Python 3.13.5;
  CMake is absent. No controller serial port was opened and no machine commands
  were sent.

The first implementation stage must establish bounded, reproducible tests and
make the stalled coverage visible rather than claiming an all-green baseline.

## Research references

- [Boost.Asio serial ports](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview/serial_ports.html):
  serial and socket work can share an asynchronous I/O model.
- [Asio execution serialization](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview/core/strands.html)
  and [cancellation](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview/core/cancellation.html):
  explicit ownership and bounded shutdown rather than competing readers.
- [CMake presets](https://cmake.org/cmake/help/latest/manual/cmake-presets.7.html)
  and [Catch2/CTest integration](https://catch2-temp.readthedocs.io/en/latest/cmake-integration.html):
  shared configure/build/test commands.
- [GRBL interface](https://github.com/gnea/grbl/blob/master/doc/markdown/interface.md)
  and [commands](https://github.com/gnea/grbl/blob/master/doc/markdown/commands.md):
  authoritative wire behavior; separate observed state from accepted input.
- [NUT protocol/client libraries](https://networkupstools.org/docs/developer-guide.chunked/ar01s09.html):
  retain UPS integration using a maintained C/C++ interface or bounded adapter.
- [Linux fsync semantics](https://man7.org/linux/man-pages/man2/fsync.2.html):
  durable publication requires attention to directory metadata as well as files.

See the [approved issue specifications](cpp-migration-issue-drafts.md) for concrete
scope, file changes, dependencies, and named acceptance tests. Owner review under
the repository's [spec workflow](../.claude/commands/spec.md) is complete. The parent
links all eight stage issues; each stage links its prerequisites and related
existing work. GitHub issues are the current progress tracker.
