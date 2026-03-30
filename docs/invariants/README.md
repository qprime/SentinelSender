# Invariants — SentinelSender

Invariants are numbered rules that must hold across the codebase. They are not aspirational — they describe what the code **must** do. Violating an invariant is a bug.

Each invariant has a unique ID: `PREFIX-N`. The prefix identifies the subsystem. The number is sequential and permanent — never reuse a retired ID.

## Global Axioms

These apply to every subsystem.

### GA-1: FROZEN_DATACLASSES
All dataclasses that represent data records — values that cross subsystem boundaries, are persisted to disk, or are compared across sessions — must be frozen. Use `replace()` to produce modified copies. Never use `object.__setattr__()` to work around this. Internal accumulators and mutable controller state (e.g., simulator internals) are exempt; see CLAUDE.md for scoped exemptions.

### GA-2: MILLIMETERS
All linear dimensions are in millimeters. All feed rates are in mm/min. No implicit unit conversions — if a value arrives in inches, convert at the system boundary and annotate the conversion.

### GA-3: NO_COMMENTS
Code is self-documenting through clear naming. No inline comments, no docstrings. Invariant files and CLAUDE.md are the documentation.

### GA-4: ATOMIC_WRITES
Any file written to disk that must survive power loss uses atomic write: write to temporary file → `fsync` → rename. No exceptions.

### GA-5: OPERATOR_SAFETY
The system must never put the machine in a state the operator cannot recover from. When in doubt, stop and ask. Err on the side of pausing, not continuing.

## Subsystem Index

| Subsystem Path | Invariant File | Prefix |
|----------------|----------------|--------|
| `sentinel/executor/grbl.py` | [serial.md](serial.md) | SE |
| `sentinel/journal/` | [journal.md](journal.md) | JN |
| `sentinel/executor/state_machine.py`, `sentinel/executor/sender.py` | [state_machine.md](state_machine.md) | SM |
| `sentinel/recovery/` | [recovery.md](recovery.md) | RC |
| All position handling | [coordinates.md](coordinates.md) | CO |
| `sentinel/power/` | [power.md](power.md) | PW |
| `sentinel/display.py`, `sentinel/tui.py` | [display.md](display.md) | DI |
| `grblsim/` | [serial.md](serial.md) | SE (simulator enforces sender-facing invariants) |
