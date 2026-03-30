# Checkpoint Integrity Invariants (JN)

These invariants govern the execution journal — the write-ahead log that enables crash recovery.

## JN-1: ATOMIC_CHECKPOINT
Every checkpoint write uses atomic write: write to `.tmp` → `fsync` → `rename`. A power loss at any point during this sequence must leave either the previous valid checkpoint or the new valid checkpoint on disk — never a partial file.

## JN-2: COMPLETE_MODAL_STATE
Every checkpoint must capture the full modal state at the checkpointed line: motion mode, coordinate system, units, distance mode, plane, feed rate, spindle speed, and spindle state. Partial modal state makes recovery unsafe — the machine may resume in the wrong units or coordinate mode.

## JN-3: LATEST_SYMLINK_VALID
`checkpoint_latest.json` must always point to a valid, complete checkpoint file. The symlink must be updated after the new checkpoint is confirmed on disk, not before. If the symlink target is missing, recovery must fall back to scanning checkpoint files by name.

## JN-4: ROTATION_PRESERVES_LATEST
Checkpoint rotation (deleting old checkpoints to stay within `max_checkpoints`) must never delete the checkpoint that `checkpoint_latest.json` points to. Rotation deletes oldest first.

## JN-5: POSITION_PAIR
Every checkpoint must record both machine position (MPos) and work position (WPos) as reported by the controller at checkpoint time. Storing only one makes G54 restoration ambiguous after re-homing. When the controller has not reported position data (e.g., no status query completed before the checkpoint), both fields must be explicitly null — never a fabricated zero position. Recovery must treat null positions as unknown and force a restart (RC-1).

## JN-6: BUFFER_SNAPSHOT
Every checkpoint must include the last N acknowledged lines (configurable, default 100). This buffer enables the operator to review what was recently cut and choose a rewind point on recovery.

## JN-7: JOB_METADATA_CONSISTENT
The `job.json` metadata file must reflect the current job status and latest checkpoint filename. It is updated atomically alongside each checkpoint write. A stale `job.json` that references a rotated-out checkpoint is a bug.

## JN-8: FILE_HASH_IDENTITY
Job metadata records the SHA-256 hash of the G-code file at job start. On recovery, the file hash must be verified — if the file has changed since the job started, recovery must warn the operator and require explicit confirmation.
