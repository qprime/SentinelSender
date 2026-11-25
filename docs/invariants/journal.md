# Checkpoint Integrity Invariants (JN)

These invariants govern the durable execution journal used to assess checkpoint recovery after an interruption.

## JN-1: ATOMIC_CHECKPOINT
Publish a complete checkpoint using the durable write procedure in GA-4. Power loss during a write must preserve the previous valid checkpoint or expose the complete new one.

## JN-2: COMPLETE_MODAL_STATE
A recoverable checkpoint pairs a proven completed boundary with the verified frame, position, modes, and spindle and feed intent for that boundary. Store an interruption with the known evidence when those conditions cannot be met.

## JN-3: LATEST_VALID_RECORD
Publish a latest reference after durable checkpoint publication. Validate the reference before use and scan committed records when it is missing or invalid. The internal schema can represent the reference by index or pointer.

## JN-4: ROTATION_PRESERVES_LATEST
Rotation preserves the newest valid records and any checkpoint referenced by published metadata. A failed write or failed index update must leave the previous valid reference usable or discoverable.

## JN-5: POSITION_PAIR
Record MPos, WPos, effective WCO, and position confidence with the evidence applicable to the boundary. Derive a missing frame only from a verified transform. Unknown positions stay explicitly unknown and block recovery until a usable reference is verified.

## JN-6: REWIND_CONTEXT
Record the completed source line, verified position, and restorable modal context for every eligible checkpoint. Rewind selects a recorded checkpoint with proven completed motion, and replay starts at the next sendable line.

## JN-7: JOB_METADATA_CONSISTENT
Publish complete versioned job metadata and compatible numbered checkpoints for the CNC Platform. Readers validate references against committed records. Publish or reconstruct metadata from committed state and preserve referenced records through rotation.

## JN-8: FILE_HASH_IDENTITY
Record the SHA-256 of the staged G-code bytes at run start and verify the bytes chosen for recovery before controller action. A mismatch blocks recovery for that run.

## JN-9: MANAGED_MOVE_EVIDENCE
Publish the selected settings and planned generated paths before managed entry. Attach confirmed target observations to the run's numbered records. Keep generated movement out of the staged program and its checkpoint sequence.
