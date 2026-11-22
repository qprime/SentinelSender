# Repository Instructions

## Authority

- Follow the user's explicit requirements and architectural decisions.
- Use `README.md` for product intent. Read applicable design contracts and safety invariants for the task.
- Report conflicting requirements or unsafe assumptions before proceeding.

## Implementation

- Make only changes required by the task.
- Remove superseded implementations, tests, and tooling when replacing functionality. Git history retains previous versions.
- Do not add parallel implementations or compatibility layers without an explicit requirement.
- Follow the applicable project coding standards.
- Keep detailed design and product documentation in their designated files.
- Do not execute physical machine motion or recovery tests without operator authorization.

## Workflow

- Work directly on `main`. Do not create branches, worktrees, or pull requests unless requested.
- Treat a direct change request as authorization for that change. Seek approval for changes outside its scope.
- Run relevant checks and report results and limitations.
- Commit and push completed, verified changes to `main`.
