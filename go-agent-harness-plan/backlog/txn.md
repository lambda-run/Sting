# Concurrent semantic transactions

9 Go counterparts; all implementation work remains open.

## Workstream contract

Every edit reads a stable snapshot, accumulates positive/negative dependencies, and proposes a typed transformation. Validation covers the combined candidate and current authority. Conflict detection is conservative where semantic coverage is incomplete. Reconciliation consumes a bounded budget and has a documented escalation route.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-TXN-01

**Define the edit transaction protocol.**

Status: **open**. Route: Custom receipts and reconciliation over short commits.

C trace: `TXN-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Include base revision, observed inputs, intended changes, contracts, candidate artifacts, validation evidence, and transaction state. Carry broker-issued read receipts and authenticated actor scope; recheck revisions atomically when committing, including during conflict resolution. Carry edit proposals and decisions as MSG protocol messages referring to immutable transaction objects and the exact observed dependency revisions.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define Begin/Read/Propose/Validate/Publish/Abort records with explicit snapshot and owner generation.
- [ ] Separate preparation artifacts from the short durable publication boundary.

Acceptance evidence to produce:

- [ ] Aborted preparation cannot mutate accepted heads or erase its audit trail.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TXN-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P07, P11, P12, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TXN-02

**Give each actor a stable working snapshot.**

Status: **open**. Route: Custom receipts and reconciliation over short commits.

C trace: `TXN-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Keep private writes separate; prevent actors from reading partially published peer changes or mutating each other's candidate trees.

Prerequisites: `GO-TXN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Issue snapshot leases and controlled overlays per actor attempt.
- [ ] Preserve a stable tracked read view while live heads advance.

Acceptance evidence to produce:

- [ ] The same query within a snapshot cannot accidentally read a newer file from disk.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TXN-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P07, P11, P12, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TXN-03

**Track observed and inferred dependencies.**

Status: **open**. Route: Custom receipts and reconciliation over short commits.

C trace: `TXN-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Record revision-bound object reads, approved file reads, semantic queries, contract reads, and inferred impact; invalidate cached agent context when its source assumptions change.

Prerequisites: `GO-TXN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Capture object fields, collection membership, predicate absence and inferred semantic dependencies.
- [ ] Attach completeness/configuration to each receipt.

Acceptance evidence to produce:

- [ ] Two absent-name readers conflict even though no existing node was returned.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TXN-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P07, P11, P12, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TXN-04

**Expose edit intent and overlap notifications.**

Status: **open**. Route: Custom receipts and reconciliation over short commits.

C trace: `TXN-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Publish intended symbols/contracts and notify affected actors early; define advisory leases without making declarations the sole correctness mechanism. Publish targeted invalidation events through MSG subscriptions; final commit validation remains authoritative if notifications are delayed or absent.

Prerequisites: `GO-TXN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Publish bounded edit-intent notifications keyed by semantic scope and candidate revision.
- [ ] Keep notifications advisory and resynchronizable rather than authoritative locking.

Acceptance evidence to produce:

- [ ] Lost overlap notifications do not compromise final commit validation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TXN-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P07, P11, P12, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TXN-05

**Detect textual structural and contract conflicts.**

Status: **open**. Route: Custom receipts and reconciliation over short commits.

C trace: `TXN-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Separate overlapping text, symbol/layout changes, stale dependency reads, and incompatible ownership/message/effect assumptions. Include Markdown node edits, moves, reference-definition changes, and stale documentation assumptions; disjoint byte ranges can still affect the same parsed structure or dependency. For additional languages, attach LNG capability and completeness to conflict reports; unresolved names, generated code, dynamic dispatch, or unsupported cross-language edges remain explicit uncertainty.

Prerequisites: `GO-TXN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement textual, structural, name-resolution, effect and contract conflict classifiers.
- [ ] Preserve unknown/ambiguous cases for reconciliation.

Acceptance evidence to produce:

- [ ] Scope capture is detected even when source ranges do not overlap.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TXN-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P07, P11, P12, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TXN-06

**Build optimistic validation and rebase.**

Status: **open**. Route: Custom receipts and reconciliation over short commits.

C trace: `TXN-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Recheck changed dependencies, rebuild combined candidates, rerun affected validation, and retry publication against the current parent. Revalidate the combined Markdown parse, typed links, and MD documentation obligations; coupled code/document revisions publish as one intended snapshot when consistency requires it. LNG edit recipes and server-proposed changes must be revalidated against the combined project snapshot, applicable language checks, generated artifacts, and documentation obligations.

Prerequisites: `GO-TXN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Rebase selectors and receipts onto a new snapshot with explicit correspondence evidence.
- [ ] Re-run affected analysis and compare head/authority generations at commit.

Acceptance evidence to produce:

- [ ] An ambiguous moved/copied node never receives a guessed automatic edit.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TXN-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P07, P11, P12, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TXN-07

**Create reconciliation tasks.**

Status: **open**. Route: Custom receipts and reconciliation over short commits.

C trace: `TXN-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Provide both intents, base/current/candidate diffs, impacted symbols, and failing evidence to a resolving actor; preserve rejected proposals and provenance. Use the same request/reply and durable task protocol as other subagent work, and require a resolving result to pass a fresh commit check. Version the reconciliation task's own inputs and acceptance criteria. A plan merge must validate dependency edges and cycles, and cannot transfer a completed checkbox between incompatible task revisions.

Prerequisites: `GO-TXN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Create revisioned reconciliation tasks with competing intents, preimages and candidate evidence.
- [ ] Separate proposal authorship from evaluator/acceptance authority.

Acceptance evidence to produce:

- [ ] A reconciliation agent cannot self-approve a policy change while merging code.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TXN-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P07, P11, P12, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TXN-08

**Handle contention and failures.**

Status: **open**. Route: Custom receipts and reconciliation over short commits.

C trace: `TXN-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Bound retries, avoid starvation, recover abandoned transactions, and serialize high-contention or uncertain changes.

Prerequisites: `GO-TXN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Bound retries, retained candidates and conflict ownership leases.
- [ ] Escalate to narrow serialization or human choice with preserved alternatives.

Acceptance evidence to produce:

- [ ] Adversarial proposals cannot create an unlimited rebase/retry loop.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TXN-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P07, P11, P12, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TXN-09

**Validate semantic conflict fixtures.**

Status: **open**. Route: Custom receipts and reconciliation over short commits.

C trace: `TXN-09`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Include header-layout versus serializer changes and enqueue copy-versus-borrow changes; show which conflicts are detected statically and which need runtime evidence.

Prerequisites: `GO-TXN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build fixtures for absent exports, rename/move, macros, imports and documentation-link changes.
- [ ] Compare expected accepted/rejected/uncertain outcomes under varied schedules.

Acceptance evidence to produce:

- [ ] A textually clean merge with changed semantic binding is rejected or explicitly reviewed.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TXN-09`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P07, P11, P12, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

