# Job preparation and journals

Job preparation reads the source once, strips comments and whitespace for the controller,
and retains each command's 1-based physical source line. Blank and comment-only
lines have source locations and no send index. Sender stages the original bytes as
`program.nc` and hashes those bytes with SHA-256. The original path is informational.
A run uses a new ID even when the same file runs twice. A run directory created by an
interrupted preparation can be retained for diagnosis.

## Configuration

A minimal `sender.toml` at the checkout root can reference the Genmitsu lab profile.

```toml
[job]
machine_profile = "fixtures/machines/genmitsu-4040.toml"
journal_root = "build/jobs"
```

The `[job]` table requires both paths. Relative paths resolve from the settings file's directory. `checkpoint_seconds` defaults to 300 and accepts 0–86,400. Zero disables periodic checkpoints. `retained_records` defaults to 8 and accepts 1–10,000. `maximum_program_bytes` defaults to 512 MiB and must be positive.

A machine profile requires a `[machine]` table with `id`, `name`, and `controller` (`grbl` or `grblhal`). The service needs an absolute serial `port`. `baud` defaults to 115200. Adjust the lab profile path for the actual device. The `[envelope]` gives signed machine-coordinate minima and maxima for XYZ in millimeters. Normal `run` and generated jog and recovery moves require a verified envelope. Both checked-in profiles are references. Set `[envelope].verified = true` only after checking the installed machine's homing and bounds. See the [recovery profile settings](recovery.md#machine-profile) and the [optional NUT settings](power.md#configuration).

The optional `[managed_run]` table in the machine profile configures
`retract_z_mm` (default 10), `traverse_feed_mm_per_min` (default 300), and
`approach_feed_mm_per_min` (default 60). The retract is positive work Z and
can be overridden by the run request. The traverse feed applies to the raise
and XY moves. The approach feed applies to lowering the marker to work zero.
Raise and return stay at the greater of the current height and the selected
retract where the envelope permits it.

## Managed run evidence

Before generated entry movement, `job.json` records the selected
`managed_run` kind, work entry XYZ, retract height, verified work offset,
predicted program end in machine coordinates, and planned `entry_moves` and
`finish_moves`. Each move records its kind, target machine coordinates, and
feed. Numbered records for the run also include the plan and the
`confirmed_machine` coordinate for each observed move, including a no-op
already at the planned position. A null confirmation means no matching
observation was recorded. An abrupt loss before the next numbered record
can leave only the original plan. Terminal `position` for a completed managed
run holds the parked machine and work coordinates. Generated moves are
outside the source program's progress counts and checkpoint eligibility.

## Progress and recovery

- **Transmitted** counts complete writes of program lines to the controller.
- **Accepted** counts paired positive GRBL replies. A reply confirms admission and
  may arrive before the controller finishes motion.
- **Completed** counts the accepted prefix confirmed by a fresh Idle observation in
  the same controller epoch. See the [completion invariant](../invariants/state_machine.md#sm-6-start_and_complete_require_evidence)
  for the requirements to complete the run.
- **Source line** identifies the last confirmed completed physical line. Zero means
  there is no confirmed prefix.

A recovered run has a new ID and starts its counters at the selected checkpoint's completed prefix. Subsequent writes, replies, and completion advance those counters. The inherited prefix represents work established by the source run. The denominator and physical source-line mapping still cover the entire program.

At a periodic checkpoint, Sender stops adding lines, drains the accepted prefix to
Idle and saves it before offering more lines. On a representative long cut, tune
`checkpoint_seconds` to balance planner drains and the amount of work replayed after an
interruption. A hold can be recorded once the controller confirms it. A held queue
may include partially executed motion, so a hold record preserves the previous
eligible boundary. A rejected line, alarm, loss of connection, or unconfirmed stop
records the observed outcome and clears affected position evidence. An explicit
abort is confirmed by a restart banner. A write failure prevents the job from
claiming a saved boundary or successful completion.

A recovery-eligible record includes a completed prefix, a verified work frame,
sufficient modal state for the supported recovery subset, and the staged program hash.
Machine position, work position, and effective work offset are stored separately. GRBL may omit WCO from individual status reports. Within one verified coordinate context and controller epoch, the job retains normalized WCO from its own correlated observations, including Run while draining and confirmed hold. An offset cannot advance completed progress or establish a position by itself: checkpoint position still requires the fresh correlated Idle boundary. A hold clears machine/work position and verification while retaining the offset as descriptive data. An accepted work-system change or unsupported program command invalidates setup for the remainder of that run, even if a later command returns to the original work system. Unrequested, stale, wrong-epoch, and previous-phase observations cannot seed the job offset.
Linear values use millimeters and feed uses millimeters per minute. Optional rotary
values remain in controller units. An unknown or unsupported value can leave a
record ineligible while ordinary streaming continues. Recovery verifies the staged SHA-256 while planning and again before controller action. The current execution engine
requires correlated observations to confirm completion. GRBL 1.1 has that session
support. The grblHAL profile remains a reference pending dialect-specific confirmation.

## Schema version 1

Each run directory contains:

- `job.json` with `schema_version`, `job_id`, `file_path`, `file_hash`
  (`sha256:<hex>`), `staged_program`, `total_lines` (sendable lines), `started_at`,
  `status`, `latest_record`, and `last_checkpoint` (latest eligible record).
  The metadata status uses `running`, `paused`, `completed`, `stopped`, `aborted`, `interrupted`, `failed`, or `uncertain`. Recovered runs add a `recovery` object with `source_run`, `checkpoint`, `next_source_line`, `plan_id`, `setup_approval`, `reposition_approval`, `spindle_approval`, and `soft`. Spindle approval is null until written, then carries an operation ID and UTC timestamp. The soft settings carry the configured feed percentage and distance when selected.
- `checkpoint_<sequence>.json` with a zero-padded decimal sequence. Each record has
  the schema, job ID, sequence, hash, UTC timestamp, controller epoch, event, status,
  reason, `transmitted_lines`, `line_number` (accepted), `completed_lines`, `source_line`, `position`, `modes`, `resume_eligible`, and `terminal`. The `power_hold` outcome is present for a UPS-interrupted streamed job. Unknown optional values are JSON null.
  Mode values are zero-based in the following order: mm/inch, absolute/incremental,
  rapid/linear/clockwise/counterclockwise, XY/ZX/YZ, and off/clockwise/counterclockwise.
- `program.nc` with the original bytes.

The CNC Platform reader consumes `job.json` and the numbered records. For that
reader, `line_number` is the accepted counter, `event = "pause"` indicates a
confirmed operator hold, and `status = "completed"` emits completion. Sender's
additional terminal states remain available in the journal. The current Platform
adapter emits progress for those records. UTC timestamps use RFC 3339. See the [CNC Platform journal reader](https://github.com/qprime/tennecnc-platform/blob/main/src/tennecnc/infra/sentinel_journal.py).

## Filesystem guarantees

The writer uses a local filesystem that supports atomic same-directory rename and
file and directory `fsync`. It writes a temporary sibling, syncs its contents,
renames it into place, and syncs the directory. It syncs the parent when creating
run directories. It publishes the immutable numbered record before updating
`job.json` with an atomic replacement. Storage tasks run one at a time on a
separate worker. A busy worker declines new work and delivers completed operations
on the caller's executor.

If a terminal publication fails, the run result exposes the error and the last
eligible checkpoint remains readable. Before staging the next authorized run or
recovery, the writer retries the outstanding terminal publication using the same
record sequence. If that retry fails, staging returns the storage error.

Rotation occurs after the index is published. It retains the configured newest
records and the last eligible record if older. A cleanup error can leave extra records. Restart inspection checks the format
version, staged-file hash, and source-line mapping, then returns eligible records newest-first. The latest
pointers are optional for this scan. A durable record can therefore be found
when an interruption prevented the index update. Inspection has no controller side
effects. Recovery motion requires separate setup verification and operator approval.
