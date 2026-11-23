# Repository Instructions

## Authority

- Follow the user's explicit requirements and architectural decisions.
- Consult the [README](README.md) when a task depends on product scope or current support. Read the applicable [contracts](docs/contracts/) and [safety invariants](docs/invariants/) before changing behavior.
- Report conflicting requirements or unsafe assumptions before proceeding.

## C++ policy

- Before writing or editing C++, read the [POLC generation index](policy/generation/index.md). Follow its coding standard and the guidance for the parts of the code you will change.
- After implementing a C++ change, review your own diff using the [POLC review index](policy/review/index.md). Use the same index for a requested C++ review. Check the affected layers and invariants.
- Edit policy inputs under [`.polc/`](.polc/) and use the [policy maintenance commands](docs/cpp-migration.md#policy-compiler-adoption) to regenerate and check the output.

## Implementation

- Make only changes required by the task.
- When a change alters operator-visible behavior, a wire or journal format, a configuration setting, or a safety guarantee, update its owning contract or invariant in the same commit. Check the changed claims against the implementation and relevant tests, and verify any updated examples and links.
- Use the [architecture map](docs/contracts/architecture.md) to find the implementation. If a change moves responsibility, changes a handoff, or renames a linked entry point, update the map in the same commit.
- Do not execute physical machine motion or recovery tests without operator authorization.

## Development workflows

- [Specify a change](docs/workflows/specify.md)
- [Implement a change](docs/workflows/implement.md)
- [Review and close a code ticket](docs/workflows/review.md)
- [Build and verify](docs/cpp-build.md#verify-a-change)
- [Diagnose and measure](docs/workflows/diagnose-and-measure.md) when needed
- [Release and deploy](docs/workflows/release.md)

## Lab deployment

Use the [Pi deployment guide](docs/pi-deployment.md) and [acceptance record](docs/validation/issue-22.md) for installed paths, tested firmware quirks, physical axis signs, and commissioned limits. Only one normal or validation service may own the USB controller. Keep full reference bounds unverified until commissioning; the acceptance jog/recovery window is deliberately smaller than configured travel.

## Repository workflow

- Work directly on `main`. Do not create branches, worktrees, or pull requests unless requested.
- Treat a direct change request as authorization for that change. Seek approval for changes outside its scope.
- Commit and push completed, verified changes to `main`.
