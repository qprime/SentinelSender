# Executor State Machine Invariants (SM)

These invariants govern the executor's state transitions and the behavioral contracts of each state.

## SM-1: VALID_TRANSITIONS_ONLY
Keep connection readiness, controller state, job state, and position confidence separate. Base transitions on the evidence required for each operation. Publish the raw controller report alongside derived state and position. Track recovery before replay separately from the active job. Report confirmed outcomes, rejections with reasons, and uncertainty about motion that may already have executed.

## SM-2: SEND_ONLY_WHEN_RUNNING
Admit normal program lines only while the job is running and the stream gate is open. Realtime controls and approved recovery actions have separate preconditions.

## SM-3: CONFIRMED_HOLD
A hold request gates new lines. Report held only after fresh controller evidence of completed hold. A timeout leaves execution gated. A hold alone cannot establish a completed checkpoint boundary. Resuming requires explicit operator intent and a confirmed hold in the same valid run and controller epoch. Confirm resumed execution or its completion with fresh controller evidence.

## SM-4: STOP_PREVENTS_QUEUED_MOTION
Report stopped or aborted only when the controller-supported cancellation result is verified. Retaining a held queue leaves termination unconfirmed. Keep that queue gated. Any reset ends the prior epoch and invalidates affected evidence. A new run after interruption or restart requires fresh operator intent.

## SM-5: RECOVERY_NO_AUTO_SPINDLE
In RECOVERING state, the spindle must not start without explicit operator confirmation. Automatic spindle start on recovery risks injury — the operator may be inspecting the workpiece, changing tools, or clearing debris.

## SM-6: START_AND_COMPLETE_REQUIRE_EVIDENCE
A new run requires an explicit operator request, verified readiness, and a successful travel check of all staged blocks. The first write requires the confirmed Idle observation in the same controller session. A change to the starting position, offset, or parser modes before dispatch invalidates the check. During normal runs the session waits for a block's acknowledgment before sending the next block. Completion requires the full accepted program prefix, an Idle report correlated to a request sent after the final acknowledgment in the same controller epoch, and a durable terminal record.

## SM-7: MANAGED_COMPLETION
Admit the managed finish only after the same confirmed program boundary required by SM-6. An interrupted run cannot start its finish. A control request or fault during generated motion inhibits subsequent moves. Report managed completion after confirming raised work X0 Y0 and durably recording the terminal result. Count only staged source lines in streamed progress and recovery boundaries.
