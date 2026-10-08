# Transformation composition and reconciliation

7 Go counterparts; all implementation work remains open.

## Workstream contract

Rich syntax access supplies material for editing; the harness defines legal operations and their composition. Records include preconditions, positive/negative reads, semantic writes, intended effects, preimages and evidence. Combined-candidate validation precedes conditional publication. Inversion creates new history and cannot retract external effects.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-XFM-01

**Specify transformation records.**

Status: **open**. Route: Custom typed operation algebra and validation.

C trace: `XFM-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define recipe revisions, targets, preconditions, observed reads, writes, intended effects, invalidation and required evidence. **Acceptance evidence:** Every accepted edit is explainable as a typed operation against exact inputs.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define typed Go operation records with selectors, receipts, preconditions, effects and invalidation sets.
- [ ] Separate source patches from semantic intent and attach required evidence policy.

Acceptance evidence to produce:

- [ ] A syntactically valid patch without required semantic preconditions cannot publish.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-XFM-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G07](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G17](../research/package-catalog.md), [G36](../research/package-catalog.md).
Inherited theory: P06, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [XFM-01](../../c-agent-harness-design/research/tasks/XFM-01.md).

## GO-XFM-02

**Define composition and commutativity laws.**

Status: **open**. Route: Custom typed operation algebra and validation.

C trace: `XFM-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Specify target rebinding, list position semantics, parent deletion, copy identity and conditions for independent execution. **Acceptance evidence:** Move/rename, scope/capture and disjoint-field fixtures distinguish valid composition from semantic conflict.

Prerequisites: `GO-XFM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Specify commutativity/composition per operation family with observable equivalence criteria.
- [ ] Use disjoint byte ranges only as a conservative optimization, not a general proof.

Acceptance evidence to produce:

- [ ] Rename-plus-move tests catch changed scope/import binding in one composition order.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-XFM-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G07](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G17](../research/package-catalog.md), [G36](../research/package-catalog.md).
Inherited theory: P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [XFM-02](../../c-agent-harness-design/research/tasks/XFM-02.md).

## GO-XFM-03

**Define structural inversion.**

Status: **open**. Route: Custom typed operation algebra and validation.

C trace: `XFM-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Retain preimages and lineage; model undo as a new authorized proposal with intervening-change checks. **Acceptance evidence:** Undo restores intended structure where valid and returns conflicts rather than overwriting unrelated newer work.

Prerequisites: `GO-XFM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Retain source/field preimages and lineage needed to construct inverse proposals.
- [ ] Validate inverses against current state rather than rewinding heads or deleting history.

Acceptance evidence to produce:

- [ ] Undo after intervening edits either produces a valid new candidate or a conflict.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-XFM-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G07](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G17](../research/package-catalog.md), [G36](../research/package-catalog.md).
Inherited theory: P11, P21 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [XFM-03](../../c-agent-harness-design/research/tasks/XFM-03.md).

## GO-XFM-04

**Implement combined-candidate validation.**

Status: **open**. Route: Custom typed operation algebra and validation.

C trace: `XFM-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Reparse and validate syntax, source preservation, binding, contracts, builds and documentation on the merged snapshot. **Acceptance evidence:** Two individually valid candidates that violate a combined ownership or ABI contract cannot publish unchecked.

Prerequisites: `GO-XFM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build the combined candidate and run language/contract/documentation validation on its digest.
- [ ] Keep long compiler work outside the short commit transaction.

Acceptance evidence to produce:

- [ ] Passing independent candidate tests cannot certify an invalid combined program.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-XFM-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G07](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G17](../research/package-catalog.md), [G36](../research/package-catalog.md).
Inherited theory: P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [XFM-04](../../c-agent-harness-design/research/tasks/XFM-04.md).

## GO-XFM-05

**Persist reconciliation protocols.**

Status: **open**. Route: Custom typed operation algebra and validation.

C trace: `XFM-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Store competing intents, common base, revisions, failed assumptions and resolution requirements. **Acceptance evidence:** A new actor resumes reconciliation after context loss without reconstructing intent from prose.

Prerequisites: `GO-XFM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Persist negotiation state, competing intents, selected owner and accepted/rejected alternatives.
- [ ] Fence replies by reconciliation generation and parent proposal revisions.

Acceptance evidence to produce:

- [ ] A late compromise proposal cannot overwrite a newer human decision.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-XFM-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G07](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G17](../research/package-catalog.md), [G36](../research/package-catalog.md).
Inherited theory: P12, P14, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [XFM-05](../../c-agent-harness-design/research/tasks/XFM-05.md).

## GO-XFM-06

**Bound contention and escalation.**

Status: **open**. Route: Custom typed operation algebra and validation.

C trace: `XFM-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define retry limits, ownership decisions, serialization and authorized goal-conflict escalation. **Acceptance evidence:** A repeated conflict terminates in an inspectable decision rather than unbounded model spending or starvation.

Prerequisites: `GO-XFM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Charge retries and candidate storage to conflict budgets and ancestor resource reservations.
- [ ] Escalate to narrow serialization or review after bounded attempts.

Acceptance evidence to produce:

- [ ] Restarting or spawning a reconciler cannot reset an exhausted conflict budget.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-XFM-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G07](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G17](../research/package-catalog.md), [G36](../research/package-catalog.md).
Inherited theory: P15, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [XFM-06](../../c-agent-harness-design/research/tasks/XFM-06.md).

## GO-XFM-07

**Test publication races and authority changes.**

Status: **open**. Route: Custom typed operation algebra and validation.

C trace: `XFM-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Recheck receipts, heads, policy and grants at the commit boundary; preserve idempotent operation outcomes. **Acceptance evidence:** Late revocation, stale resolution and duplicate publish requests produce allowed durable outcomes.

Prerequisites: `GO-XFM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Explore publication versus revocation, cancellation, parser upgrade and stale-evidence schedules.
- [ ] Validate authority and head generations at the actual commit point.

Acceptance evidence to produce:

- [ ] No schedule publishes a candidate whose required authorization was already withdrawn.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-XFM-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G07](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G17](../research/package-catalog.md), [G36](../research/package-catalog.md).
Inherited theory: P07, P21, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [XFM-07](../../c-agent-harness-design/research/tasks/XFM-07.md).

