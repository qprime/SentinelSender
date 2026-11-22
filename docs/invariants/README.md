# Invariants — SentinelSender

These draft rules capture behavioral design for the C++ implementation. [Issue #15](https://github.com/qprime/SentinelSender/issues/15) reconciles them with the README and observed controller behavior before implementation. In particular, it must settle the conditions for confirmed hold and checkpoint eligibility, controller-specific retract, and uncertain position.

Each invariant has a unique ID: `PREFIX-N`. The prefix identifies the subsystem. The number is sequential and permanent — never reuse a retired ID.

## Global Axioms

These apply to every subsystem.

### GA-1: STABLE_DATA_RECORDS
Publish stable snapshots for data passed across subsystem boundaries, stored on disk, or compared across sessions. Internal accumulators and live controller state can remain mutable.

### GA-2: MILLIMETERS
All linear dimensions are in millimeters. All feed rates are in mm/min. No implicit unit conversions — if a value arrives in inches, convert at the system boundary and annotate the conversion.

### GA-3: RETIRED
The prototype’s comment style rule was retired. [Issue #23](https://github.com/qprime/SentinelSender/issues/23) establishes C++ guidance.

### GA-4: ATOMIC_WRITES
Any file written to disk that must survive power loss uses atomic write: write to temporary file → `fsync` → rename. No exceptions.

### GA-5: OPERATOR_SAFETY
The system must never put the machine in a state the operator cannot recover from. When in doubt, stop and ask. Err on the side of pausing, not continuing.

## Subsystem Index

| Subsystem | Invariant File | Prefix |
|-----------|----------------|--------|
| Controller session | [serial.md](serial.md) | SE |
| Durable journal | [journal.md](journal.md) | JN |
| Job state | [state_machine.md](state_machine.md) | SM |
| Recovery | [recovery.md](recovery.md) | RC |
| Position handling | [coordinates.md](coordinates.md) | CO |
| Power monitoring | [power.md](power.md) | PW |
| Display and observers | [display.md](display.md) | DI |
