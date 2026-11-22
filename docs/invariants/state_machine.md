# Executor State Machine Invariants (SM)

These invariants govern the executor's state transitions and the behavioral contracts of each state.

## SM-1: VALID_TRANSITIONS_ONLY
Use the [execution state contract](../contracts/execution.md#controller-job-and-position-state) to validate requested and observed transitions. Publish confirmed outcomes and reasoned rejections or uncertainty.

## SM-2: SEND_ONLY_WHEN_RUNNING
Admit normal program lines only while the job is running and the stream gate is open. Realtime controls and approved recovery actions have separate preconditions.

## SM-3: CONFIRMED_HOLD
A hold request gates new lines. Report held only after fresh controller evidence of completed hold. A timeout leaves execution gated. A hold alone cannot establish a completed checkpoint boundary.

## SM-4: STOP_PREVENTS_QUEUED_MOTION
Report stopped or aborted only when the controller-supported cancellation result is verified. Retaining a held queue leaves termination unconfirmed. Any reset ends the prior epoch and invalidates affected evidence.

## SM-5: RECOVERY_NO_AUTO_SPINDLE
In RECOVERING state, the spindle must not start without explicit operator confirmation. Automatic spindle start on recovery risks injury — the operator may be inspecting the workpiece, changing tools, or clearing debris.

## SM-6: START_AND_COMPLETE_REQUIRE_EVIDENCE
A new run requires an explicit operator request and verified readiness. A final acknowledgment moves the job into completion confirmation. Fresh quiescence after the final response is required to mark completion.
