# Repository Instructions

## Authority

- Follow the user's explicit requirements and architectural decisions.
- Use `README.md` for product scope and current support. Read the applicable contracts in `docs/contracts/` and safety invariants in `docs/invariants/`. Use `docs/cpp-build.md` for local build and test commands.
- Report conflicting requirements or unsafe assumptions before proceeding.

## Implementation

- Make only changes required by the task.
- Use `docs/cpp-migration.md` and issue #22 for Pi validation and deployment status. Review unit responsibilities, public interfaces, and dependencies with the project owner before scaffolding. Agree on each component’s scope with the owner before implementing it.
- Read `policy/generation/index.md` before writing or changing C++. Use its routes to find the applicable standards and project context.
- Read `policy/review/index.md` before reviewing a C++ change. Use the affected layer and invariant guidance to verify it.
- Edit policy inputs under `.polc/`, then use the regeneration and check commands in `docs/cpp-migration.md` to update the generated files.
- When a change alters operator-visible behavior, a wire or journal format, a configuration setting, or a safety guarantee, update its owning contract or invariant in the same commit. Check the changed claims against the implementation and relevant tests, and verify any updated examples and links.
- Use the [architecture map](docs/contracts/architecture.md) to find the implementation. If a change moves responsibility, changes a handoff, or renames a linked entry point, update the map in the same commit.
- Do not execute physical machine motion or recovery tests without operator authorization.

## Workflow

- Work directly on `main`. Do not create branches, worktrees, or pull requests unless requested.
- Treat a direct change request as authorization for that change. Seek approval for changes outside its scope.
- Run relevant checks and report results and limitations.
- Commit and push completed, verified changes to `main`.
