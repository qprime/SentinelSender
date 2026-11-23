# Power Monitor Invariants (PW)

These invariants govern power event detection and the shutdown sequence triggered by power loss.

## PW-1: MONITOR_HEALTH
Track UPS supply, monitor health, and drive-power confidence independently. A query failure or timeout makes the monitor unavailable and leaves the previous supply reading as historical evidence. Controller responsiveness or Idle alone does not establish drive power.

## PW-2: CONTROLLED_INTERRUPTION
For the Pi-only UPS, gate streaming when input power is lost and attempt a confirmed hold. A serial Idle response after input loss cannot establish a new recoverable boundary. Record the interruption. Retract only through a validated controller/profile sequence with stationary state, proven queue safety, verified position, modes and clearance, adequate drive power and time, and a durable restart record. Skip motion when a prerequisite fails. Use separately supported spindle shutdown actions that cannot release queued motion. Record unverified outcomes.

## PW-3: BOUNDED_POLLING
Use validated polling intervals and deadlines. Polling on battery can be faster. Keep monitoring work outside controller I/O so a stalled query cannot delay status or a hold.

## PW-4: CRITICAL_THRESHOLD
Enter critical power state when the UPS reports off or forced shutdown, or when an on-battery reading reports low battery or reaches a configured runtime or charge threshold. The available time bounds the permitted intervention. Remaining runtime is an estimate, and low-battery urgency is separate from the immediate input-loss gate.

## PW-5: STATE_TRANSITIONS_LOGGED
Record UPS transitions and monitor-health changes with evidence and active run identity where applicable. Keep interrupted-run evidence separate from checkpoint eligibility.

## PW-6: RESTORED_EVENT
Emit a distinct restored event when mains returns. Record it even if the outage was brief. Restored power leaves the interrupted run awaiting operator action.
