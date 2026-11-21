# Repository workflow

Work directly on `main`. Commit and push completed, verified changes to `main`.
Do not create branches, worktrees, or pull requests unless Stephen explicitly
requests a different workflow. This is a single-maintainer repository.

The C++ target includes power monitoring, checkpoint recovery, rewind, and soft
resume implemented in C++. Sentinel Sensor owns sensor acquisition and forwarding.
See `docs/cpp-migration.md` for the plan and linked implementation issues.
Policy compiler adoption in #23 establishes the C++ generation/review artifacts.
Read `CLAUDE.md` and applicable invariant/specification instructions before work.
