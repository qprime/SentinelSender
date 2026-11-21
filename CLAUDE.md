# Claude Code — SentinelSender

These are working instructions, not a second product specification.

## Decisions and sources

- The user is the architect. Follow explicit decisions rather than substituting a preferred migration, preservation, or compatibility strategy.
- When instructions, code, issues, or documents disagree, identify the specific conflict and ask for a decision. Do not silently reinterpret an agreed requirement.
- Use `README.md` for product intent. Read only the contracts and `docs/invariants/` documents relevant to the task; verify safety-critical assumptions rather than treating inconsistent documentation as correct.
- Keep design details and coding standards in their owning documents. Do not copy them into this file or create competing summaries.

## Scope and code ownership

- The historical Python Sender is not an implementation reference. Do not consult, translate, preserve, or reintroduce it unless explicitly requested. Git history is the archive.
- When replacing code, remove obsolete implementations, tests, and tooling. Do not retain parallel versions, backup directories, compatibility layers, or migration scaffolding without a concrete requirement.
- Make the smallest coherent change that fulfills the request. Do not add speculative abstractions or unrelated cleanup.
- Keep `README.md` focused on the product's intended behavior, not implementation history or development status.
- For C++ conventions, use the project's policy guidance when available rather than inventing or duplicating rules here.

## Working agreement

- Obtain explicit approval before making code changes unless the user's request already authorizes them.
- Work directly on `main`; commit and push verified changes there. Do not create branches, worktrees, or pull requests unless asked.
- Read `AGENTS.md` when carrying out repository workflow tasks. It is not imported here because its older implementation references are pending cleanup.
- Run relevant available checks, report what ran and what did not, and never describe untested behavior as verified.
- Do not run physical machine-motion or recovery tests without explicit operator authorization.
