# Recovery Safety Invariants (RC)

These invariants govern the recovery flow after a power event or manual resume from checkpoint. Every rule here exists to prevent the machine from crashing the tool into the stock or the operator.

## RC-1: VERIFY_BEFORE_RESUME
Position verification is mandatory before any resume. The recovery manager must query current machine position and compare it to the checkpoint position. A blind resume — sending G-code without knowing where the machine is — is never permitted.

## RC-2: DRIFT_BLOCKS_RESUME
If the distance between the current work position and the checkpoint work position exceeds `position_tolerance_mm`, the resume must be blocked. The operator must be informed of the drift magnitude and given options: re-home, re-probe, or abort. The system must not silently proceed.

## RC-3: G54_RESTORE_AFTER_HOME
After the machine re-homes (loss of work coordinates), the G54 offset stored in the checkpoint must be restored before position verification. Without G54 restoration, the work position comparison is meaningless — the machine is in machine coordinates, the checkpoint is in work coordinates.

## RC-4: MODAL_BEFORE_MOTION
The full modal state must be restored before any motion commands are sent on recovery. This includes: units (G20/G21), distance mode (G90/G91), plane (G17/G18/G19), coordinate system (G54-G59), and feed rate. Sending a G1 move without first restoring the feed rate results in either an error or movement at the last-set feed rate, which may be wrong.

## RC-5: SAFE_Z_FIRST
On recovery, the first motion command must be a rapid to safe Z height. The tool must clear the workpiece before any XY repositioning. Moving XY at cutting depth risks dragging the tool through the stock.

## RC-6: SPINDLE_CONFIRMATION
Spindle start on recovery requires explicit operator confirmation. After confirmation, the system must wait `spindle_warmup_delay_seconds` before resuming cutting. This delay allows the spindle to reach operating speed — cutting at partial RPM damages the tool and stock.

## RC-7: SOFT_RESUME_FEED
When soft resume is enabled, the first `soft_resume_distance_mm` of cutting after recovery must run at `soft_resume_feed_percent` of the programmed feed rate. This gives the operator time to observe and hit pause if something is wrong.

## RC-8: FILE_INTEGRITY
On recovery, the G-code file must be verified against the hash stored in the job metadata (JN-8). If the file has changed, recovery must warn the operator — line numbers in the checkpoint may no longer correspond to the same commands.
