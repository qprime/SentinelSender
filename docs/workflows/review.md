# Review and close a code ticket

## Review the change

1. After implementing a code change, use the [POLC review index](../../policy/review/index.md) for a self-review of the diff. Give a different agent the issue, diff, affected contracts and invariants, and verification results for an independent review. Use the same review guidance for a requested review.
2. On a ticketed code change, record each review round in a comment on the issue. Identify the diff or revision reviewed. For each finding, cite the location and evidence and explain the consequence. If there are no findings, record what you checked.
3. The implementer or responding agent posts a shorter reply on the same issue. Give each finding a disposition and a brief reason. Link the fix or give the verification evidence where applicable. Have the independent reviewer recheck substantive fixes and record the result on the issue.
4. Share the reviewed diff and verification results with the project owner and ask whether they want a personal review. Complete a requested owner review before closeout.

## Close the ticket

Close the issue once the acceptance criteria are met, review findings are resolved, and the required local tests and hosted CI pass for the landed change. Use the [verification workflow](../cpp-build.md#verify-a-change) to confirm CI for the exact revision on `main`.

Before closing, post a final issue comment with the outcome, the checks that passed, and links to the implementation and follow-up fix commits on GitHub. Use commit links with the actual SHAs and include the passing CI run. Link separately tracked deployment or hardware work where applicable.
