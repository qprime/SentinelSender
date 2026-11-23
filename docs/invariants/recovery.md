# Recovery Safety Invariants (RC)

These invariants govern the recovery flow after a power event or manual resume from checkpoint. Every rule here exists to prevent the machine from crashing the tool into the stock or the operator.

## RC-1: VERIFY_BEFORE_RESUME
Require current readiness and an explicit operator request. Continuing a confirmed hold requires the same valid run and controller epoch. Recovering from disk requires a verified setup and an eligible completed boundary. Unknown or stale position blocks generated repositioning.

## RC-2: DRIFT_REQUIRES_VERIFICATION
Measure drift in a verified work frame with the configured tolerance. Excess drift requires setup verification and a revised plan before repositioning. Drift may include motion after the last checkpoint.

## RC-3: VERIFY_WORK_REFERENCE
Require a fresh home for each checkpoint recovery. Restore or verify the selected work frame and applicable offsets against the current setup before comparing positions or moving. Verify Z with a trustworthy reference or operator check when needed.

## RC-4: MOTION_CONTEXT_BEFORE_MOVE
Establish verified offsets and an explicit known modal context before generated repositioning. Verify and apply the selected checkpoint's recorded modes and feed before replay. Spindle intent remains data until separately authorized.

## RC-5: CLEARANCE_BEFORE_TRAVERSE
After setup is verified, move to approved Z clearance before generated XY repositioning. Verify bounds and clearance before the approach. Homing and setup verification are separate approved operations.

## RC-6: SPINDLE_CONFIRMATION
Require separate operator authorization before spindle startup. Wait the configured warm-up before cutting and record the outcome.

## RC-7: SOFT_RESUME_FEED
When selected, reduce the active programmed cutting feed for whole supported cutting blocks until the configured minimum distance is reached. Exclude rapids and repositioning. Restore programmed feed before the next cutting block. Preserve motion geometry and reject plans with unsupported geometry or feed modes.

## RC-8: FILE_INTEGRITY
Verify the staged program against the recorded SHA-256 before controller action. A mismatch makes the existing run ineligible for recovery. The operator can supply the matching program or start a new run.
