---
description: Run the full post-implementation close-out workflow — verification, summary, and commit. Use after finishing an implementation task, when the user says "close it out", "wrap it up", or when implementation work is complete and ready for review.
---

# /close-out — Implementation Close-Out

Close out the implementation for: $ARGUMENTS

This skill runs verification, summary, and commit after an implementation is complete. Follow every phase in order.

---

## Phase 1: Verification

Run all verification steps. Do not skip any.

```bash
source .venv/bin/activate

# 1. Full test suite with coverage
python -m pytest tests/ -x --cov=sentinel --cov=grblsim --cov-fail-under=35

# 2. Lint
ruff check src/ tests/
ruff format --check src/ tests/

# 3. Type check
mypy src/
```

**ALL tests must pass. Zero failures, zero errors, no exceptions.** Coverage must not drop below the `--cov-fail-under` threshold. Ratchet this number up as tests are added — never lower it. Do not classify any failure as "pre-existing" or "not part of this change" — if it fails, it blocks the commit. Fix it or raise it to the user. Do not proceed to Phase 2 with any failures.

Report the results: test count, pass/fail. Zero failures required.

---

## Phase 2: Implementation Summary

Draft an implementation summary as a GitHub issue comment. Use this exact structure:

```
## Implementation Summary

<1-2 sentence description of what shipped.>

### Files Modified (<N>)

| File | Change |
|------|--------|
| `path/to/file.py` | Description of change |

### Files Created (<N>) *(if any)*

| File | Purpose |
|------|---------|
| `path/to/file.py` | Purpose |

### Design Notes
- Key architectural decisions or non-obvious choices made during implementation
- Any deviations from the original spec and why

### Test Results
<N> passed, zero failures
```

Present this to the user before posting.

---

## Phase 3: Commit

After verification passes and summary is approved:

1. Stage the relevant files (not `git add -A` — be specific)
2. Commit with this format:
   - Subject: imperative mood, describes the change, ends with `(closes #N)` if closing an issue
   - Body: categorized bullet points of specific changes
   - Trailer: `Co-Authored-By: Claude Opus 4.6 <noreply@anthropic.com>`
3. Run `git status` to confirm clean state

Do NOT push unless the user explicitly asks.

---

## Phase 4: Final Summary

Present the final summary to the user:

```
## Final Summary

Committed as `<hash>` — <N> tests pass, zero failures.

### What shipped
<2-3 sentence summary of the deliverable>

### Bugs fixed along the way *(if any)*
- **C-N:** <description>

### Files
- <N> source files modified/created
- <N> tests
```

---

## Posting to GitHub *(if user requests)*

Post the Implementation Summary (Phase 2) as a comment on the issue. Use `gh issue comment <number> --body "..."`.
