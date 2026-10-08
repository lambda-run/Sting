# Executable combined-system specifications

7 Go counterparts; all implementation work remains open.

## Workstream contract

Keep the existing bounded model results as prior evidence, not proof of a Go implementation. Extend a deterministic event engine with explicit clocks, random choices, I/O completions, failures and scheduling. Synctest helps with time and blocking but is not exhaustive scheduling. Model extraction/proof experiments remain scoped to supported semantics.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-SPC-01

**Write the shared invariant catalog.**

Status: **open**. Route: Shared transition model plus Go adapter correspondence.

C trace: `SPC-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Name authoritative transitions, linearization points, allowed failures and cross-component invariants. **Acceptance evidence:** Each requirement has a testable assertion or an explicitly scoped nonmechanical acceptance method.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define safety and conditional progress invariants over actors, authority, heads, pins and operations.
- [ ] Name each atomic transition and its durable/external boundary.

Acceptance evidence to produce:

- [ ] Every requirement maps to a model property and an observable implementation trace.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SPC-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P26, P27, P28 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [SPC-01](../../c-agent-harness-design/research/tasks/SPC-01.md).

## GO-SPC-02

**Build a deterministic schedule harness.**

Status: **open**. Route: Shared transition model plus Go adapter correspondence.

C trace: `SPC-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Control message delivery, callbacks, worker completion, time and host observations. **Acceptance evidence:** A failing interleaving can be replayed without relying on a live model.

Prerequisites: `GO-SPC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build an explicit scheduler for transition choices with fake clock, I/O and randomness.
- [ ] Use synctest only where its blocking model applies and keep real I/O outside deterministic claims.

Acceptance evidence to produce:

- [ ] A saved seed/choice trace reproduces the same modeled interleaving.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SPC-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P27, P28 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [SPC-02](../../c-agent-harness-design/research/tasks/SPC-02.md).

## GO-SPC-03

**Explore bounded protocol states.**

Status: **open**. Route: Shared transition model plus Go adapter correspondence.

C trace: `SPC-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Model key inbox/outbox, commit, cancellation, retention and activation interactions with declared abstractions. **Acceptance evidence:** Small-state exploration checks safety/progress assertions and records its limits.

Prerequisites: `GO-SPC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Explore bounded state spaces with symmetry/partial-order reductions only when justified.
- [ ] Retain counterexamples, explored bounds and invariant-breaking mutants.

Acceptance evidence to produce:

- [ ] Passing finite exploration is reported with its bound rather than as universal proof.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SPC-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P26, P27 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [SPC-03](../../c-agent-harness-design/research/tasks/SPC-03.md).

## GO-SPC-04

**Create a durable-boundary fault matrix.**

Status: **open**. Route: Shared transition model plus Go adapter correspondence.

C trace: `SPC-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Inject failure before/after writes, fsync, external dispatch, artifact publication and promotion. **Acceptance evidence:** Every boundary has a fixture and allowed recovery outcome.

Prerequisites: `GO-SPC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Enumerate faults before/after commit, activation, checkpoint root and effect dispatch points.
- [ ] Map each cut to allowed durable state and recovery action.

Acceptance evidence to produce:

- [ ] Crashes between commit and activation or GC and checkpoint creation have specified outcomes.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SPC-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P21, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [SPC-04](../../c-agent-harness-design/research/tasks/SPC-04.md).

## GO-SPC-05

**Generate language coverage fixtures.**

Status: **open**. Route: Shared transition model plus Go adapter correspondence.

C trace: `SPC-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Tie tests to all selected node fields, operations, extensions and configurations in the completeness ledger. **Acceptance evidence:** Missing coverage remains visible and cannot be counted as fully supported language functionality.

Prerequisites: `GO-SPC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Generate language-schema coverage fixtures and hand-authored semantic conflict cases.
- [ ] Include parser upgrades, embedded offsets, macro lineage and invalid source.

Acceptance evidence to produce:

- [ ] A coverage report lists every required field/operation and unresolved gap.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SPC-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P10, P11, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [SPC-05](../../c-agent-harness-design/research/tasks/SPC-05.md).

## GO-SPC-06

**Test the audit scenarios end to end.**

Status: **open**. Route: Shared transition model plus Go adapter correspondence.

C trace: `SPC-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Cover absence conflicts, stale criteria, compaction trust, ownership conflicts, saturation and schema changes. **Acceptance evidence:** The examples in the protocol document become executable evidence with exact manifests.

Prerequisites: `GO-SPC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Run cancellation/publication, parser/rebase, GC/checkpoint and restore/authority scenarios end to end.
- [ ] Compare implementation traces with the reference transition model.

Acceptance evidence to produce:

- [ ] The Go adapters satisfy the same allowed outcomes rather than merely passing unit mocks.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SPC-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P07, P22, P28 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [SPC-06](../../c-agent-harness-design/research/tasks/SPC-06.md).

## GO-SPC-07

**Bind benchmark and demo claims to evidence.**

Status: **open**. Route: Shared transition model plus Go adapter correspondence.

C trace: `SPC-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Attach raw measurements, workload revisions, profiles, failures and limits to each public claim. **Acceptance evidence:** No footprint, throughput, build-speed, security or recovery claim exceeds its demonstrated configuration.

Prerequisites: `GO-SPC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Attach demo and benchmark results to exact workload, build, evaluator and capability revisions.
- [ ] Reject stale or reduced-scope evidence for current claims.

Acceptance evidence to produce:

- [ ] Every advertised property can be traced to reproducible acceptance artifacts.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SPC-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [SPC-07](../../c-agent-harness-design/research/tasks/SPC-07.md).

