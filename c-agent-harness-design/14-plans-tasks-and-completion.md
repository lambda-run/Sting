# Plans Tasks and Evidence Bound Completion

Status: required revisioned planning model with proposed execution semantics.

## Separate planning concepts

| Concept | Meaning |
| --- | --- |
| Goal | Desired outcome and its governing constraints |
| Task definition | Versioned scope, inputs and acceptance criteria for a unit of work |
| Plan | A versioned proposed method and dependency structure for goals/tasks |
| Attempt | One execution under pinned task, plan and input revisions |
| Evidence | Immutable observations and validation results |
| Acceptance | An authorized decision that evidence satisfies the exact criteria |

A checklist is a useful projection of this model. A checked box is not the authoritative definition of completion. A parent goal does not complete merely because a method's steps executed; it needs evidence for its own criteria.

## Plan revision

A plan snapshot names exact task revisions, dependency requirements, execution constraints and ownership. Attempts resolve allowed dependency ranges to pinned revisions. Changes to semantic inputs create new revisions; display-only changes can be treated separately under a documented policy.

Support forks, supersession, reprioritization, cancellation and merges. Validate missing prerequisites and cycles in the executable graph. A plan merge cannot import a completed checkbox into incompatible acceptance criteria without a new evidence-reuse decision.

## Rich execution structure

Beyond a simple DAG, define alternatives, conditional branches, parallel joins, speculative attempts, contingent recovery steps and resource prerequisites. Branch conditions must be tied to exact observations and evaluation rules. A change in those observations can invalidate the selected branch.

Distinguish all-of joins, any-of alternatives and explicitly chosen outcomes. A failed speculative attempt may be useful evidence without failing a goal if an authorized alternative succeeds. Budgets and cancellation rules prevent alternative exploration from becoming uncontrolled recursive spawning.

## Attempt manifest

Record task and plan revisions, code/runtime versions, input snapshot, context manifests, provider/tool schemas, capability references, acceptance policy, resource budget and causal parent. The attempt's status transitions include running, blocked, cancelling, failed, superseded and awaiting acceptance as appropriate.

Results should include artifacts, observations, limitations and unresolved effects, not only a narrative completion claim. Human-readable reports use Markdown and link to typed evidence records.

## Completion protocol

An acceptance request references the exact task revision, result snapshot, evidence set and governing evaluator. Verify that required inputs remain compatible, documentation obligations are satisfied, effects are settled or explicitly allowed, and the caller has current authority.

If criteria changed during execution, retain the old result under its original attempt. Decide whether it can satisfy the new revision through an explicit comparison and acceptance step. Do not silently rewrite the attempt's inputs or treat an old success as success under new rules.

## Evidence reuse

Reuse can be valuable when a change does not affect a particular check. Eligibility depends on the check definition, inputs, environment, dependency receipts, provider versions and policy. Content equality alone may be insufficient if configuration or authority changed.

Record why evidence was reused and which new candidate it supports. Failed and inconclusive evidence remains in history. “Not run” and “passed” are distinct states, even when a scheduler predicts the check would pass.

## Human steering

Represent goal amendments, scope changes, priority changes, cancellation, grants and acceptance decisions as authenticated revisioned events. Show their effective order relative to commits and effect dispatch. An emergency stop path must remain available outside a broken candidate runtime.

Human intervention may resolve competing intents rather than choosing a textual merge. The system should present base/current/candidate differences, costs, affected obligations and pending effects so the decision is concrete and reviewable.

## Documentation and maintenance

Every task class specifies its required Markdown artifacts. A completed task can later have invalidated evidence or a superseded goal without erasing its historical completion. Display current validity separately from the fact that a prior acceptance occurred.

Import this documentation's checklists as an initial snapshot if desired. Preserve task IDs and unchecked state; do not invent prior execution history. The original 222 tasks and new audit tasks are planning records, not evidence of implementation.

Related: [context](11-context-memory-and-trust.md), [Markdown](10-markdown-documentation-and-search.md), [roadmap](22-implementation-roadmap.md), [additional tasks](27-additional-implementation-backlog.md).
