# Executor State Machine Invariants (SM)

These invariants govern the executor's state transitions and the behavioral contracts of each state.

## SM-1: VALID_TRANSITIONS_ONLY
State transitions must follow the defined transition graph. Reject attempts to transition along an undefined edge and report the result.

```
IDLE → RUNNING → PAUSED → RUNNING
                → STOPPING → STOPPED → RECOVERING → RUNNING
                                     → IDLE
```

## SM-2: SEND_ONLY_WHEN_RUNNING
Permit normal job streaming only in the RUNNING state. Realtime and other machine controls have their own state requirements.

## SM-3: PAUSE_ISSUES_HOLD
Transitioning to PAUSED must issue a feed hold (`!`) to the controller before any checkpoint is written. The machine must be decelerating or stopped before the checkpoint position is meaningful. A checkpoint taken while the machine is still moving records a position the machine has already passed.

## SM-4: STOP_DRAINS_BUFFER
Transitioning through STOPPING to STOPPED must wait until all pending lines are acknowledged (`ok` or `error`). The pending line queue must be empty before STOPPED is entered. Abandoning unacknowledged lines corrupts buffer accounting for any future session.

## SM-5: RECOVERY_NO_AUTO_SPINDLE
In RECOVERING state, the spindle must not start without explicit operator confirmation. Automatic spindle start on recovery risks injury — the operator may be inspecting the workpiece, changing tools, or clearing debris.

## SM-6: IDLE_CLEAN_SLATE
Entering IDLE resets all execution state: pending lines cleared, buffer accounting zeroed, progress counters reset. IDLE is the only state from which a new job can be started.
