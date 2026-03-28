# Executor State Machine Invariants (SM)

These invariants govern the executor's state transitions and the behavioral contracts of each state.

## SM-1: VALID_TRANSITIONS_ONLY
State transitions must follow the defined transition graph. Any attempt to transition along an edge that does not exist in `VALID_TRANSITIONS` must raise `InvalidTransitionError`. No implicit or silent transitions.

```
IDLE → RUNNING → PAUSED → RUNNING
                → STOPPING → STOPPED → RECOVERING → RUNNING
                                     → IDLE
```

## SM-2: SEND_ONLY_WHEN_RUNNING
`send_line()` on the sender must only execute when the state machine is in RUNNING. Calling `send_line()` in any other state is a programming error. The `can_send` property gates this.

## SM-3: PAUSE_ISSUES_HOLD
Transitioning to PAUSED must issue a feed hold (`!`) to the controller before any checkpoint is written. The machine must be decelerating or stopped before the checkpoint position is meaningful. A checkpoint taken while the machine is still moving records a position the machine has already passed.

## SM-4: STOP_DRAINS_BUFFER
Transitioning through STOPPING to STOPPED must wait until all pending lines are acknowledged (`ok` or `error`). The pending line queue must be empty before STOPPED is entered. Abandoning unacknowledged lines corrupts buffer accounting for any future session.

## SM-5: RECOVERY_NO_AUTO_SPINDLE
In RECOVERING state, the spindle must not start without explicit operator confirmation. Automatic spindle start on recovery risks injury — the operator may be inspecting the workpiece, changing tools, or clearing debris.

## SM-6: IDLE_CLEAN_SLATE
Entering IDLE resets all execution state: pending lines cleared, buffer accounting zeroed, progress counters reset. IDLE is the only state from which a new job can be started.
