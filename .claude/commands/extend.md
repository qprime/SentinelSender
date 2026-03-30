---
description: Step-by-step patterns for extending the system — adding controller support, power monitors, recovery strategies, or CLI commands. Use when adding new capabilities to the SentinelSender codebase.
---

# Extension Patterns

## Pattern Index

| Pattern | When to use |
|---------|-------------|
| [Add a Power Monitor Backend](#pattern-1-add-a-power-monitor-backend) | New UPS or power detection method |
| [Add a Controller Variant](#pattern-2-add-a-controller-variant) | Support new firmware (e.g., Marlin, FluidNC) |
| [Add a CLI Command](#pattern-3-add-a-cli-command) | New operator-facing command |
| [Add a Machine Profile Field](#pattern-4-add-a-machine-profile-field) | New per-machine configuration option |
| [Add a Recovery Strategy](#pattern-5-add-a-recovery-strategy) | New resume behavior after power event |
| [Add a Journal Event Type](#pattern-6-add-a-journal-event-type) | New checkpoint trigger or metadata |

---

## Pattern 1: Add a Power Monitor Backend

**When:** New power detection method (USB voltage monitor, GPIO pin, systemd inhibitor, etc.).

**Steps:**
1. Create subclass of `PowerMonitor` in `sentinel/power/`
2. Override `_check_power()` to return `PowerState`
3. Wire selection in `sentinel/config.py` via `monitor_type` field
4. Add tests with mocked hardware interface

**Files to modify:**
- `sentinel/power/new_backend.py` (create)
- `sentinel/config.py` (add monitor type option)

**Test location:** `tests/test_power/`

**Constraints:**
- `_check_power()` must be async and non-blocking
- Return `PowerState.NORMAL` on any communication failure (fail-open for monitoring, not for safety)
- Poll interval: 500ms on mains, 100ms on battery

---

## Pattern 2: Add a Controller Variant

**When:** Supporting firmware beyond GRBL 1.1 / grblHAL (e.g., Marlin, FluidNC).

**Steps:**
1. Create new connection class implementing the same interface as `GrblConnection`
2. Handle protocol differences (status format, real-time commands, flow control)
3. Add `controller` option to machine profile
4. Wire selection based on profile's `controller` field
5. Add tests with mock serial responses

**Files to modify:**
- `sentinel/executor/new_controller.py` (create)
- `sentinel/machine/profile.py` (add controller type if needed)

**Test location:** `tests/test_executor/`

**Constraints:**
- Must implement: `send_line()`, `read_response()`, `query_status()`, `feed_hold()`, `resume()`
- Buffer management is controller-specific — don't assume 128 bytes
- Status response parsing is controller-specific

---

## Pattern 3: Add a CLI Command

**When:** New operator-facing command (e.g., `sentinel-send probe`, `sentinel-send config`).

**Steps:**
1. Add argparse subparser and handler function in `sentinel/cli.py`
2. Wire to appropriate subsystem
3. Add integration test if it touches hardware

**Files to modify:**
- `sentinel/cli.py`

**Test location:** `tests/` (CLI tests call `main(argv=[...])` directly)

---

## Pattern 4: Add a Machine Profile Field

**When:** New per-machine configuration (e.g., dust collection relay, tool length sensor).

**Steps:**
1. Add field to appropriate frozen dataclass in `sentinel/machine/profile.py`
2. Provide a sensible default value
3. Update fixture TOML files
4. Add tests for loading profiles with and without the new field

**Files to modify:**
- `sentinel/machine/profile.py` (add field with default)
- `fixtures/machines/*.toml` (add field to examples)

**Test location:** `tests/` (profile loading tests)

**Constraints:**
- New fields must have defaults so existing profiles don't break
- Use frozen dataclass — no mutable defaults

---

## Pattern 5: Add a Recovery Strategy

**When:** New resume behavior (e.g., re-probe Z before resuming, run warm-up routine, verify spindle RPM).

**Steps:**
1. Add method to `RecoveryManager` in `sentinel/recovery/manager.py`
2. Add to `prepare_resume()` command sequence
3. Gate behind machine profile capability flag if hardware-dependent
4. Add tests

**Files to modify:**
- `sentinel/recovery/manager.py`
- `sentinel/machine/profile.py` (if new capability flag needed)

**Test location:** `tests/test_recovery/`

**Constraints:**
- Always require operator confirmation before spindle start
- Never assume position — verify first
- New recovery steps must be idempotent (safe to retry)

---

## Pattern 6: Add a Journal Event Type

**When:** New checkpoint trigger or additional metadata in checkpoints (e.g., tool change events, operator notes).

**Steps:**
1. Add event string constant
2. Update `Checkpoint` dataclass if new fields needed
3. Update `JournalWriter.write_checkpoint()` to handle new event
4. Update `journal/reader.py` to parse new fields (with defaults for backward compat)
5. Add tests

**Files to modify:**
- `sentinel/journal/writer.py`
- `sentinel/journal/reader.py`

**Test location:** `tests/test_journal/`

**Constraints:**
- New checkpoint fields must have defaults so old checkpoints remain loadable
- Atomic write discipline: write tmp → fsync → rename
- Event strings are lowercase with underscores
