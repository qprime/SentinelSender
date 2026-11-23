# Implement a change

1. Read the request or issue and locate the code and its owning contracts in the [architecture map](../contracts/architecture.md).
2. Before editing C++, follow the generation route in [AGENTS.md](../../AGENTS.md#c-policy) and read the affected contracts and invariants.
3. Make the smallest complete change through the normal entry points. Use existing interfaces and tests where they fit. Add regression coverage for a changed promise or failure that the suite would otherwise miss.
4. Run focused [local checks](../cpp-build.md#verify-a-change). Update the owning docs when behavior, a contract, or an architectural handoff changes. Identify the checks run and any evidence still outstanding.
5. [Review the change](review.md) with the issue, diff, affected guarantees, and verification results available to the reviewer.
