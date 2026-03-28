---
description: Load and check relevant invariant files before modifying a subsystem. Use automatically when editing source files to ensure invariant compliance. Use explicitly when reviewing changes for invariant violations.
---

# Check Invariants

Before modifying any subsystem, read its invariant file and comply with all rules.

## Global Axioms

Always start with: `docs/invariants/README.md`

These are cross-cutting rules that apply to every subsystem.

## Subsystem Invariant Mapping

Read the invariant file that matches the files you are modifying:

| Subsystem Path | Invariant File | Prefix |
|----------------|----------------|--------|
| `sentinel/executor/grbl.py` | `docs/invariants/serial.md` | SE |
| `sentinel/journal/*` | `docs/invariants/journal.md` | JN |
| `sentinel/executor/state_machine.py` | `docs/invariants/state_machine.md` | SM |
| `sentinel/executor/sender.py` | `docs/invariants/state_machine.md`, `docs/invariants/serial.md` | SM, SE |
| `sentinel/recovery/*` | `docs/invariants/recovery.md` | RC |
| All position handling | `docs/invariants/coordinates.md` | CO |
| `sentinel/power/*` | `docs/invariants/power.md` | PW |

## How to Use

1. Identify which subsystem(s) your changes touch
2. Read the corresponding invariant file(s)
3. Verify your changes comply with every rule
4. If a change requires an invariant exception, document it explicitly in the implementation spec and update the invariant file

## When Multiple Subsystems Are Touched

Read all relevant invariant files. Cross-cutting changes (e.g., adding a recovery feature that touches journal, state machine, and serial) require reading all affected invariant files.

## Invariant Exceptions

If you must bend an invariant:
1. Document which invariant ID is affected
2. Explain why the exception is necessary
3. Explain why the exception is contained (won't spread)
4. Update the invariant file to record the exception
