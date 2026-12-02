---
name: soymushroom-mode
description: Use when @soymushroom invokes /soymushroom-mode or asks to plan, ticket, or oversee delivery through this GitHub-issue workflow.
---

# soymushroom-mode

Turn a requested plan into a durable, dependency-aware GitHub issue list and a matching local root `todo.md`. Use repository artifacts as context so a new session can continue without chat history.

## Plan and issue workflow

1. Read the applicable design source and repository instructions. For ScoreStream, VST host, MCP, or API work, read `docs/initial-plan.md` first. Inspect the current source, build manifests, existing issues and PRs, `.gitignore`, and `todo.md`; derive architecture and build commands from current files.
2. Derive a concise plan with deliverable outcomes, order, dependencies, and verification from those sources. Resolve ordinary details from repository evidence. Pause for user input only when an unresolved choice materially changes scope or architecture.
3. Inventory the issues and PRs in scope, including closed ones. Reuse matching issues rather than creating duplicates. Preserve existing details and historical outcomes when adding clarification.
4. Break work into verifiable issues. State each goal, scope and exclusions, observable acceptance criteria, direct dependencies and what each blocks, and the relevant design sections. Separate confirmed requirements from open decisions and hardware-dependent observations. Identify where a future decision or verification result must be recorded and which issue consumes it. When a prerequisite is missing, record it as a dependency.
5. In each PR, explain the change, rationale, related issues, actual verification and unrun checks. Link evidence instead of presenting untested behavior as verified. Keep merged PRs' historical results distinct from later findings.
6. Create or update GitHub records, then synchronize the intended checkout's root `todo.md` with open issue links and direct dependencies. Keep it local and ignored by Git. Confirm `/todo.md` is in `.gitignore`; add only that root-scoped rule if missing. Never stage or commit `todo.md`. It does not carry over to another clone or worktree.
7. Re-read every changed issue and PR, confirm their status and links, and compare the TODO dependencies with the issue bodies. Run `git check-ignore -v todo.md`. Use a separate context with only the TODO entry and normal repository access to interpret at least one representative issue: verify scope, dependency status, acceptance criteria and unresolved decisions against the sources. A skill discovery check alone is not a workflow test. Report untested behavior and incomplete writes explicitly.

## Delivery and supervision

1. When implementation is requested, work from the approved issue bodies and blocker edges. Create one PR per issue. Shared files do not create a dependency; stack PRs only when an issue is genuinely blocked by another. Ask before combining issues.
2. Before dispatch, inspect the current branch and worktrees, issue and PR state, worker ownership, and dirty files. Preserve pre-existing changes and keep unrelated files out of PRs; stage explicit paths and inspect the staged diff. Give each assigned worker one self-contained Japanese brief covering the issue, acceptance criteria, scope, exclusions, dependencies, focused checks, PR boundary, and stop conditions. When asked to manage worker panes, direct the named worker with one prompt.
3. Start periodic monitoring only when requested. Use the requested cadence; if none is given, check every 30 minutes. At each check, inspect the actual worker, branch, PR, and check state. Intervene only when evidence shows a retry loop, unnecessary repeated verification, scope creep, or a blocker; give one concrete next action. Verify operation state before retrying, especially after a transport failure.
4. Keep verification proportionate to the changed behavior. Preserve existing safety constraints and required tests, run focused checks, and rely on CI for the current PR head. Repeat passing checks only after a new change or failure. Record rare or out-of-scope cases as follow-ups instead of expanding the current issue without evidence.
5. During delivery, keep the intended checkout's existing root `todo.md` in Japanese and aligned with actual progress. When the work completes or the user's cutoff arrives, stop monitoring and manager interventions, then report each issue and PR with its current head, passed and unrun checks, blockers, and merge state. Leave active workers running and PRs unmerged unless the user explicitly asks otherwise.

## Delivery boundary

This workflow ends after issue creation and TODO synchronization unless the user requests delivery. For a requested PR, branch from `main` unless a real issue dependency requires stacking, capture the decision rationale in `## Why`, and leave a PR comment with exact verification results and unrun checks. Merge PRs or close issues only when the user explicitly requests that delivery step and required checks pass.
