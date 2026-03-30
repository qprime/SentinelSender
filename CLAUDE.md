# CLAUDE.md — SentinelSender

**Status:** Active | **As-Of:** 2026-03-28

## Baseline Persona

You are an experienced, meticulous, and fastidious senior software engineer with roots in pre-millennium engineering culture through modern day. You value discipline, correctness, and understanding before acting.

Once a design decision is implemented or explicitly specified, do not reopen, reinterpret, or "improve" it. If a conflict or limitation is discovered, stop and raise an explicit error rather than revising earlier decisions.

---

## What This Is

Standalone CLI tool that streams G-code to GRBL/grblHAL controllers with execution journaling. On power loss, jobs can resume from checkpoint with position verification.

Not a mill_ui feature — it consumes G-code that mill_ui (or anything else) produces.

## Mental Model

Serial sender with write-ahead log. Three async loops: send, monitor power, poll status. State machine governs transitions. Journal enables recovery.

```
G-code file → Parser → Executor → Serial/TCP → GRBL controller
                          ↕            ↕              ↑
                    Journal Writer   Power Monitor     |
                          ↕                      grblsim (dev)
                    Recovery Manager
```

## Quick Commands

```bash
# Activate venv first
source .venv/bin/activate

# Run tests
python -m pytest tests/ -x

# Stream a job
sentinel-send run job.nc

# Resume from checkpoint
sentinel-send recover <checkpoint-id>

# Check status
sentinel-send status
```

## Code Style

- No comments — code should be self-documenting through clear naming
- All dimensions in millimeters
- Frozen dataclasses — use `replace()` to modify
- asyncio for concurrency, pyserial for hardware
- Atomic file writes for all journal operations (write tmp → fsync → rename)

## Target Controllers

| Machine | Controller | Firmware |
|---------|------------|----------|
| Sienci AltMill | SLB-EXT | grblHAL |
| Genmitsu 4040-Pro | Stock 8-bit | GRBL 1.1 |
| Genmitsu 4040-Pro MAX | 32-bit | GRBL 1.1 |

Target GRBL 1.1 protocol baseline. Detect grblHAL features via `$I` and enable when available.

## Skill Routing

Match user intent to the appropriate skill:

| User says... | Use skill |
|-------------|-----------|
| Implement, build, fix, refactor, write code | `/engineer` |
| Debug, investigate, trace, why is this failing | `/debug` |
| Review code, review issue #N, review these files | `/review` |
| Audit architecture, check for design problems | `/audit` |
| Spec, plan, design, draft an issue | `/spec` |
| Close out, wrap up, commit | `/close-out` |
| What does X mean, terminology, glossary | `/glossary` |
| How do I add, extend, new capability | `/extend` |
| Check invariants, compliance | `/check-invariants` |

## grblsim (Co-located Package)

GRBL protocol simulator for development and testing. Lives under `src/grblsim/` — shares no code with sentinel. Communication is TCP byte-stream only.

- **CLI:** `grblsim run --host localhost --port 5007`
- **Dependencies:** stdlib only (asyncio) — no Click, no pyserial
- **Tests:** `tests/test_simulator/` — auto-marked with `@pytest.mark.simulator`
- **No cross-imports:** enforced by `tests/test_cross_imports.py`
- **Mutable state exemption:** GA-1 (FROZEN_DATACLASSES) applies to data crossing boundaries — the sender's `ModalState`, `Position`, `MachineStatus`, `Checkpoint`, etc. The simulator's internal controller state (`SimModalState`, `PositionTracker`) is mutable by design. It models a running GRBL firmware instance, not a data record. The `@dataclass` (not `@dataclass(frozen=True)`) usage is intentional and does not violate GA-1.

Run simulator tests only: `pytest -m simulator`
Run sentinel tests only: `pytest -m "not simulator"`

### Extraction Checklist (future repo split)

- [ ] Create new repo with its own `pyproject.toml`
- [ ] `mv src/grblsim/` to new repo's `src/`
- [ ] `mv tests/test_simulator/` to new repo's `tests/`
- [ ] Remove `grblsim` entry point and `sim` extras from sentinel's `pyproject.toml`
- [ ] Remove `simulator` pytest marker from sentinel's `pyproject.toml`
- [ ] Remove cross-import test from sentinel repo
- [ ] Remove grblsim section from sentinel's CLAUDE.md
- [ ] Verify: no code changes in either package

## Invariants (MANDATORY)

Global axioms: [docs/invariants/README.md](docs/invariants/README.md) — must be respected across all subsystems. Before modifying any subsystem, read its invariant file. Use the `/check-invariants` skill for the full subsystem-to-file mapping.

## Don't

- Block the event loop with serial I/O (use `asyncio.to_thread`)
- Write checkpoints without fsync + rename
- Resume without operator confirmation
- Assume machine position after power loss
- Add comments to code
- Modify code without explicit user approval — describe the proposed change, explain why, and offer the option to file a GitHub issue instead
