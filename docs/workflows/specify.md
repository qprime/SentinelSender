# Specify a change

Use the issue to agree on what should happen and how to verify it.

- **Goal.** Describe the behavior to add or the failure to fix. For a bug, record a reproducible case or the evidence that points to it.
- **Constraints.** Name the affected interfaces, compatibility promises, and [invariants](../invariants/README.md). State scope boundaries and consequential decisions.
- **Acceptance.** Describe an observable success case and any failure or boundary case that could otherwise pass unnoticed. Identify the kind of evidence needed, such as a simulated controller trace, an injected storage failure, or supervised hardware observations.

Add detail when two implementations could differ in timing, data compatibility, failure outcomes, or motion safety. Record lasting decisions in the owning [contract](../contracts/) or invariant and link it from the issue. Agree on responsibilities, public interfaces, and dependencies with the project owner before scaffolding a new component.

Start implementation when the outcome, constraints, and acceptance are clear.
