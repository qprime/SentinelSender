# Display Boundary Invariants

Prefix: **DI**

These invariants govern the boundary between the streaming executor and the display layer. The display is a passive event sink behind a protocol — it never reaches into executor internals.

## DI-1: DISPLAY_CONTRACT

Display events and their observer interface form a boundary independent of controller I/O, job execution, storage, and power monitoring.

## DI-2: PASSIVE_DISPLAY

The display receives job data through events. Rendering does not access execution internals or control the machine.

## DI-3: SERIALIZED_RENDERING

Deliver and render display events on a single execution context.

## DI-4: DISPLAY_CLEANUP

Release display resources on every exit path, including completion, interruption, error, and shutdown.

## DI-5: STABLE_EVENT_SNAPSHOTS

Capture a stable snapshot of event data when it crosses the display boundary.

## DI-6: SENDABLE_DENOMINATOR

Acknowledgment progress uses the number of lines expected to produce controller acknowledgments. Blank and comment-only lines are excluded from that denominator. Job completion is a separate observed result.

## DI-7: DISPLAY_ISOLATION

Display delivery must not block controller I/O. Keep controller synchronization out of rendering.
