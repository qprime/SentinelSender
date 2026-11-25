# Checkpoint recovery

Checkpoint recovery starts a new run from a proven completed boundary in a previous GRBL 1.1 run. The original run and staged program remain available. The new run keeps the original source line numbers and starts its progress counters at the completed boundary. A same-session `resume` continues a live, confirmed hold.

## Operator sequence

For a local checkout, use `build/dev/cli/sentinel-sender` in the commands below. See the [command guide](commands.md) for starting the service.

1. Use `sentinel-sender checkpoints RUN_ID` to list durable checkpoints. Run `sentinel-sender recover-plan RUN_ID` to assess the newest eligible checkpoint. Add `--checkpoint SEQUENCE` to rewind farther or `--soft` to use the profile's configured reduced feed. The result includes the SHA-256, checkpoint position and modes, next sendable source line, replay range, and available live evidence. Use the returned `details.plan_id` for subsequent commands.
2. At the machine, run `sentinel-sender home`. Restore the original work zero by hand with the original setup and tool in place. Use the work coordinate system recorded in the checkpoint. Use `zero all` at the original XYZ origin or `zero x`, `zero y`, and `zero z` as you locate each reference. Run `recover-setup PLAN_ID` to confirm. The service checks fresh Idle, the re-established home and work reference, and agreement with the saved offset. Review the resulting machine-coordinate path and confirm the stock and clamps clear it.
3. Run `recover PLAN_ID` to authorize repositioning. The service rechecks the staged SHA-256 before controller commands, verifies the active work coordinate system, stops the spindle, raises Z, and traverses XY at clearance. Each leg requires post-acknowledgment Idle and position readback. The result confirms positioning and gives the new `run_id`. The machine waits at clearance for spindle approval for up to 10 minutes.
4. Run `recover-spindle PLAN_ID` while the machine remains at the approved clearance. The service records the authorization, restores saved active spindle direction and speed, waits the configured warm-up, and approaches the checkpoint at controlled feed. If the checkpoint has the spindle off, it stays off for the generated approach and the approval also covers subsequent spindle commands in the staged program. The controller restores the saved program context and replays from the next sendable line. Inherited motion is carried onto the first move that needs it.

Review a nearby earlier checkpoint when a straight vertical approach is unsuitable. The verified machine envelope covers travel limits. The operator verifies clearance around stock, clamps, and other obstructions. During a recovery plan, a new jog, zero, home, reset, or changed position invalidates the approval for the prior position. A service restart discards open plans. A newly completed `recover-plan` supersedes the prior plan.

## Machine profile

Recovery planning requires a GRBL profile with a verified `[envelope]` and a `[recovery]` table. Set `[envelope].verified = true` only after commissioning the machine envelope. Both checked-in machine profiles are reference values.

| Setting | Meaning |
| --- | --- |
| `clearance_z_mm` | Positive-up work-coordinate Z clearance for XY traverse. The machine can remain higher if it already is. |
| `traverse_feed_mm_per_min` | Feed for generated clearance and XY moves, from 0.001 to 100,000 mm/min. |
| `approach_feed_mm_per_min` | Feed for the generated Z approach, at least 0.001 mm/min and at most the traverse feed. |
| `tolerance_mm` | Allowed XYZ Euclidean discrepancy in the restored offset and generated position readback, from 0.001 to 1 mm. |
| `spindle_warmup_ms` | Integer delay from 0 to 600,000 ms after the controller acknowledges restored spindle operation and reports Idle. |
| `spindle_off_min_z_mm` | Optional lowest work Z for a spindle-off approach, based on verified stock clearance. Defaults to `clearance_z_mm`. |
| `soft_feed_percent`, `soft_distance_mm` | Optional pair for `--soft`. Feed percentage must be greater than 0 and less than 100. Distance must be positive. |

Recovery accepts three linear axes, G0/G1, and nonhelical XY G2/G3 with I/J centers. It respects absolute or incremental distances and inch or metric units in a single verified work system. Coordinate changes, probing, tool changes, rotary moves, and unsupported modal states block replay. A four-axis status report can still supply the three linear positions used in recovery.

Soft recovery counts the full geometric length of replayed cutting moves even where the cutter passes through air. It excludes rapid and generated repositioning moves. A cutting block that crosses the configured distance runs to completion at reduced feed. The following cutting block restores its programmed feed. The staged bytes, axes, and arc centers are preserved.

## Shared clearance planning

Recovery and managed runs share the envelope-checked raise and XY traverse
planner. Both convert the selected clearance and target through the verified
work offset and preserve a higher starting Z. For recovery the target is
the approved checkpoint, and the existing setup, spindle, and replay
approvals control the approach. A managed run uses its declared entry and
finishes at work X0 Y0. Its generated clearance jogs leave the staged
program's modal state intact. Replay from a checkpoint follows the recovery
workflow and does not invoke the original run's managed finish.

## Interruption

A failure during preparation or positioning ends the active recovery attempt. The service records interruption when a new durable run was already staged and inhibits any further replay. If a generated controller command might still be pending or the spindle might be running, the service requests a controller reset. A new attempt requires fresh setup and a verified controller state. The previous checkpoint remains available for reassessment. If the staged bytes were changed or lost, stop the service and restore the exact original bytes to that run’s `program.nc`, or start a new job. The new run's journal ties the selected checkpoint and setup, positioning, and spindle approvals to its result.

Supervised Raspberry Pi validation and machine-specific clearance settings are tracked in [#22](https://github.com/qprime/SentinelSender/issues/22).
