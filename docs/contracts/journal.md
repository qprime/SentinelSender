# Job preparation and journals

Job preparation reads the source once, strips comments and whitespace for the controller,
and retains each command's physical source line. Sender stages the original bytes as
`program.nc` and hashes those bytes with SHA-256. The original path is informational.
A run uses a new ID even when the same file runs twice. A run directory created by an
interrupted preparation can be retained for diagnosis.

## Configuration

Sender settings are TOML. Paths resolve relative to the settings file. A `[job]` table
requires `journal_root` and `machine_profile`. Optional settings are
`checkpoint_seconds` (default 300, zero disables periodic checkpoints),
`retained_records` (default 8), and `maximum_program_bytes` (default 512 MiB).
A machine profile requires a `[machine]` table with `id`, `name`, and `controller`
(`grbl` or `grblhal`). Serial `port` can be omitted until the machine is connected.
`baud` defaults to 115200. The optional `[envelope]` uses signed machine coordinates
in millimeters. Set `verified = true` only after checking the installed machine's
homing and bounds. Both repository machine profiles are references.

## Progress and recovery

- **Transmitted** counts complete writes of program lines to the controller.
- **Accepted** counts paired positive GRBL replies. A reply confirms admission and
  may arrive before the controller finishes motion.
- **Completed** counts the accepted prefix confirmed by a fresh Idle observation in
  the same controller epoch. After the last reply, the job waits for that observation
  and the durable terminal record before reporting completion.
- **Source line** identifies the last confirmed completed physical line. Zero means
  there is no confirmed prefix.

At a periodic checkpoint, Sender stops adding lines, drains the accepted prefix to
Idle and saves it before offering more lines. A hold can be recorded once the
controller confirms it. A held queue may include partially executed motion, so a hold
record preserves the previous eligible boundary. A rejected line, alarm, loss of
connection, or unconfirmed stop records the observed outcome and clears affected
position evidence. An explicit abort is confirmed by a restart banner. A write
failure prevents the job from claiming a saved boundary or successful completion.

A recovery-eligible record includes a completed prefix, a verified work frame,
sufficient modal state for the supported recovery subset, and the staged program hash.
Machine position, work position, and effective work offset are stored separately.
Linear values use millimeters and feed uses millimeters per minute. Optional rotary
values remain in controller units. An unknown or unsupported value can leave a
record ineligible while ordinary streaming continues. The current execution engine
requires correlated observations to confirm completion. GRBL 1.1 has that session
support. The grblHAL profile remains a reference pending dialect-specific confirmation.

## Schema version 1

Each run directory contains:

- `job.json` with `schema_version`, `job_id`, `file_path`, `file_hash`
  (`sha256:<hex>`), `staged_program`, `total_lines` (sendable lines), `started_at`,
  `status`, `latest_record`, and `last_checkpoint` (latest eligible record).
  The status uses `running`, `paused`, `completed`, `stopped`, `aborted`,
  `interrupted`, `failed`, or `uncertain`.
- `checkpoint_<sequence>.json` with a zero-padded decimal sequence. Each record has
  the schema, job ID, sequence, hash, UTC timestamp, controller epoch, event, status,
  reason, three progress counters, physical source line, position, modes, eligibility,
  and whether the record is terminal. Unknown optional values are JSON null.
  Mode values are zero-based in the following order: mm/inch, absolute/incremental,
  rapid/linear/clockwise/counterclockwise, XY/ZX/YZ, and off/clockwise/counterclockwise.
- `program.nc` with the original bytes.

The CNC Platform reader consumes `job.json` and the numbered records. For that
reader, `line_number` is the accepted counter, `event = "pause"` indicates a
confirmed operator hold, and `status = "completed"` emits completion. Sender's
additional terminal states remain available in the journal. The current Platform
adapter emits progress for those records. UTC timestamps use RFC 3339.

## Filesystem guarantees

The writer uses a local filesystem that supports atomic same-directory rename and
file and directory `fsync`. It writes a temporary sibling, syncs its contents,
renames it into place, and syncs the directory. It syncs the parent when creating
run directories. It publishes the immutable numbered record before updating
`job.json` with an atomic replacement. Storage tasks run one at a time on a
separate worker. A busy worker declines new work and delivers completed operations
on the caller's executor.

Rotation occurs after the index is published. It retains the configured newest
records and the last eligible record if older. A cleanup error can leave extra records. Restart inspection checks the format
version, staged-file hash, and source-line mapping, then returns eligible records newest-first. The latest
pointers are optional for this scan. A durable record can therefore be found
when an interruption prevented the index update. Inspection has no controller side
effects. Recovery motion requires separate setup verification and operator approval.
