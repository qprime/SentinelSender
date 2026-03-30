# Display Boundary Invariants

Prefix: **DI**

These invariants govern the boundary between the streaming executor and the display layer. The display is a passive event sink behind a protocol — it never reaches into executor internals.

## DI-1: ZERO_SENTINEL_IMPORTS

`sentinel/display.py` must not import from any sentinel subpackage (`sentinel.executor`, `sentinel.journal`, `sentinel.power`, `sentinel.parser`). It defines the boundary contract and event types only.

## DI-2: TUI_IMPORTS_DISPLAY_ONLY

`sentinel/tui.py` (and any future display implementations) must import only from `sentinel.display`. No other sentinel subpackages. If the display needs data, it must arrive through an event.

## DI-3: SINGLE_THREAD_RENDERING

All `Display` method calls must originate from the async event loop thread. The send loop thread must never call display methods directly. This invariant depends on `PowerMonitor.poll()` calling its callback inline from the async context (`monitor.py:37`). If `PowerMonitor` is refactored to use a thread, display emission for power events must be routed through `call_soon_threadsafe` or `_display_lock`.

## DI-4: MANDATORY_CLOSE

`display.close()` must be called in the `finally` block of `StreamingJob.run()`, after `on_complete()` and task cancellation. This covers all exit paths: normal completion, pause, error, Ctrl+C, and `sys.exit(1)` from emergency shutdown (`SystemExit` is a `BaseException` that bypasses `except Exception` but reaches `finally`).

## DI-5: FROZEN_BOUNDARY

All dataclasses crossing the display boundary (`ProgressEvent`, `PositionEvent`, `CheckpointEvent`, `PowerEvent`, `CompleteEvent`) must be frozen. Internal mutable state (e.g., `SendProgress`) must be snapshotted into a frozen form before crossing the boundary.

## DI-6: SENDABLE_DENOMINATOR

`ProgressEvent.total_lines` must represent the count of lines that produce controller acknowledgments (non-comment, non-blank). This ensures `lines_acked / total_lines` reaches 1.0 at job completion. Using `len(lines)` (which includes comments and blanks) makes progress asymptotic — the bar never fills.

## DI-7: LOCK_ORDERING

`_serial_lock` and `_display_lock` must never be held simultaneously. The send loop must release `_serial_lock` before acquiring `_display_lock`. Nesting these locks risks deadlock if any future code path acquires them in the opposite order.
