# Power Monitor Invariants (PW)

These invariants govern power event detection and the shutdown sequence triggered by power loss.

## PW-1: FAIL_OPEN_MONITORING
If the power monitor cannot communicate with the UPS or monitoring hardware, it must return `NORMAL`, not `CRITICAL`. A monitoring failure must not trigger a false shutdown. The monitor is an advisory system — its failure should be logged, not acted upon as if power is lost.

## PW-2: SHUTDOWN_SEQUENCE
When `POWER_CRITICAL` is detected, the shutdown sequence must execute in this exact order:
1. Feed hold (`!`) — stop machine motion
2. Write checkpoint — capture current state
3. Rapid to safe Z — clear the workpiece
4. Spindle off (`M5`) — stop the spindle
5. Controlled program exit

No step may be skipped. No step may execute out of order. Step 3 (safe Z) requires step 1 (feed hold) to have completed — the machine must be stationary before the retract.

## PW-3: ADAPTIVE_POLLING
Poll interval adapts to power state: 500ms when on mains (`NORMAL`), 100ms when on battery (`WARNING` or `CRITICAL`). Faster polling on battery reduces the gap between power loss and detection, maximizing time available for the shutdown sequence.

## PW-4: CRITICAL_THRESHOLD
The `CRITICAL` state is entered when battery runtime remaining drops below `critical_threshold_seconds` (default 60). This threshold must provide enough time for the full shutdown sequence (PW-2) to complete. If the threshold is set too low, the system may lose power mid-checkpoint.

## PW-5: STATE_TRANSITIONS_LOGGED
All power state transitions must be recorded. When a journal is active (job running), transitions are written as checkpoint events. When no journal is active, transitions are written to the system log. Silent state changes make post-incident debugging impossible.

## PW-6: RESTORED_NOT_NORMAL
`POWER_RESTORED` is a distinct state from `POWER_NORMAL`. Transitioning from battery back to mains produces `RESTORED`, not `NORMAL`. This distinction allows the system to log the event and optionally alert the operator that a power event occurred, even if it resolved before reaching `CRITICAL`.
