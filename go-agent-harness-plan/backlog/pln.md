# Executable planning and evidence-bound completion

7 Go counterparts; all implementation work remains open.

## Workstream contract

Plans are executable control structures with alternative branches, joins, observations, resource prerequisites and recovery steps. Goals, methods, attempts and acceptance evidence remain separate objects. Replanning classifies existing attempts and results rather than deleting them. Markdown provides inspectable managed documentation of this state.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-PLN-01

**Specify goal task plan attempt and acceptance types.**

Status: **open**. Route: Custom revisioned Go plan interpreter.

C trace: `PLN-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Separate desired outcomes, proposed methods, executions, evidence and authorized decisions. **Acceptance evidence:** Completing plan steps alone cannot mark an unmet parent goal complete.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define separate Goal, Method, PlanNode, Attempt, Evidence and Acceptance records.
- [ ] Bind each status projection to its exact definition revision.

Acceptance evidence to produce:

- [ ] Completed implementation work cannot imply an unverified parent goal is satisfied.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PLN-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P13, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [PLN-01](../../c-agent-harness-design/research/tasks/PLN-01.md).

## GO-PLN-02

**Define alternatives branches and joins.**

Status: **open**. Route: Custom revisioned Go plan interpreter.

C trace: `PLN-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Represent all-of/any-of semantics, conditions, speculation and recovery branches tied to observations. **Acceptance evidence:** A plan executes valid branches and preserves evidence from rejected or failed alternatives.

Prerequisites: `GO-PLN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement typed conditional, choice, parallel and join nodes with explicit unknown branches.
- [ ] Define loser cancellation and effect settlement for speculative alternatives.

Acceptance evidence to produce:

- [ ] An any-join cannot abandon an already dispatched child effect without tracking it.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PLN-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P13, P21, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [PLN-02](../../c-agent-harness-design/research/tasks/PLN-02.md).

## GO-PLN-03

**Define resource and budget inheritance.**

Status: **open**. Route: Custom revisioned Go plan interpreter.

C trace: `PLN-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Carry scope, deadlines, quotas and cancellation through delegated attempts. **Acceptance evidence:** Nested speculation cannot exceed the configured aggregate budget or retain authority after revocation.

Prerequisites: `GO-PLN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Reserve resource and spend budgets at ancestor scope with explicit child allocations.
- [ ] Treat resource prerequisites as executable admission conditions.

Acceptance evidence to produce:

- [ ] Parallel branches cannot oversubscribe by copying a budget value.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PLN-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P15, P16, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [PLN-03](../../c-agent-harness-design/research/tasks/PLN-03.md).

## GO-PLN-04

**Implement replanning semantics.**

Status: **open**. Route: Custom revisioned Go plan interpreter.

C trace: `PLN-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Version amendments, supersession and merges; classify running attempts as usable, obsolete or requiring revalidation. **Acceptance evidence:** A plan change does not rewrite an attempt's inputs or silently discard its pending effects.

Prerequisites: `GO-PLN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Create new plan revisions with correspondence and validity decisions for running attempts.
- [ ] Distinguish continued, speculative, cancelled and reusable work.

Acceptance evidence to produce:

- [ ] Replanning never silently changes the goal of an already running attempt.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PLN-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P06, P13, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [PLN-04](../../c-agent-harness-design/research/tasks/PLN-04.md).

## GO-PLN-05

**Specify evidence reuse decisions.**

Status: **open**. Route: Custom revisioned Go plan interpreter.

C trace: `PLN-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define eligibility by check definition, dependencies, configuration, provider and policy; retain reuse rationale. **Acceptance evidence:** Old native evidence can support a new native/browser task only through an explicit valid acceptance path.

Prerequisites: `GO-PLN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement evidence reuse based on input receipts, evaluator version and current criteria.
- [ ] Record reuse decisions separately from the historical evidence object.

Acceptance evidence to produce:

- [ ] Old passing evidence is rejected when its required configuration or goal changed.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PLN-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P06, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [PLN-05](../../c-agent-harness-design/research/tasks/PLN-05.md).

## GO-PLN-06

**Implement completion and documentation gates.**

Status: **open**. Route: Custom revisioned Go plan interpreter.

C trace: `PLN-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Check exact criteria, evidence, effect settlement and required Markdown artifacts under current authority. **Acceptance evidence:** Stale criteria, missing docs and unresolved disallowed effects block acceptance with actionable reasons.

Prerequisites: `GO-PLN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Enforce acceptance and documentation gates in the plan transition interpreter.
- [ ] Allow only authorized explicit exceptions with retained rationale.

Acceptance evidence to produce:

- [ ] Checking a Markdown box cannot bypass missing candidate/evaluator evidence.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PLN-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P13, P14, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [PLN-06](../../c-agent-harness-design/research/tasks/PLN-06.md).

## GO-PLN-07

**Validate historical and current status projections.**

Status: **open**. Route: Custom revisioned Go plan interpreter.

C trace: `PLN-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Display historical acceptance separately from present validity or supersession; preserve task IDs on import. **Acceptance evidence:** The original checklist imports without fabricated attempts, and later invalidation does not erase history.

Prerequisites: `GO-PLN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build historical and current projections from events and revision references.
- [ ] Test branch replacement, rejected results and incomplete observations.

Acceptance evidence to produce:

- [ ] The UI explains why past completion differs from current goal status.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PLN-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P14, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [PLN-07](../../c-agent-harness-design/research/tasks/PLN-07.md).

