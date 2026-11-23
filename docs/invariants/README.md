# Invariants — SentinelSender

These rules govern the behavior of the C++ implementation. Use the [architecture map](../contracts/architecture.md) to find code and related contracts, and the [verification guide](../cpp-migration.md#verification-and-deployment) for test coverage and deployment checks. The design review was completed in [#15](https://github.com/qprime/SentinelSender/issues/15).

Each invariant has a unique ID: `PREFIX-N`. The prefix identifies the subsystem. The number is sequential and permanent — never reuse a retired ID.

## Global Axioms

These apply to every subsystem.

### GA-1: STABLE_DATA_RECORDS
Publish stable snapshots for data passed across subsystem boundaries, stored on disk, or compared across sessions. Internal accumulators and live controller state can remain mutable.

### GA-2: MILLIMETERS
All linear dimensions are in millimeters. All feed rates are in mm/min. No implicit unit conversions — if a value arrives in inches, convert at the system boundary and annotate the conversion.

### GA-3: RETIRED
The prototype’s comment style rule was retired. See [STD-0022 in the C++ standard](../../policy/generation/standard.md#a-comment-explains-intent-contract-or-a-necessary-constraint) for intent and contract comments.

### GA-4: ATOMIC_WRITES
Publish durable records by syncing a complete temporary file, renaming it atomically on the target filesystem, and syncing the containing directory. Report persistence failure explicitly.

### GA-5: OPERATOR_SAFETY
Gate motion on verified state and the applicable operator approvals. Unknown state blocks actions that depend on it. After an interruption or service restart, motion requires fresh operator intent.

## Subsystem index

| Subsystem | Invariants |
| --- | --- |
| Controller session | [SE](serial.md) |
| Job state | [SM](state_machine.md) |
| Position and coordinates | [CO](coordinates.md) |
| Journals and checkpoints | [JN](journal.md) |
| Power monitoring | [PW](power.md) |
| Recovery | [RC](recovery.md) |
| Display and observers | [DI](display.md) |
