# Incremental semantic query engine

7 Go counterparts; all implementation work remains open.

## Workstream contract

A query is a versioned computation over a snapshot/configuration/authority view with explicit result completeness. The custom engine records dynamic dependencies and absence predicates, supports bounded shared execution, and validates receipts at publication. Salsa-inspired reuse must be adapted to branching snapshots; no package was established as satisfying the whole contract.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-QRY-01

**Specify query identities and result states.**

Status: **open**. Route: Custom Go memo/receipt engine; algorithmic references.

C trace: `QRY-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define versioned typed operations, parameters, snapshot/configuration/provider keys and complete/partial/unknown/error/cancelled states. **Acceptance evidence:** An unfinished index cannot produce a complete false or empty-result assertion.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define query recipe and execution IDs plus separate lifecycle, truth and completeness fields.
- [ ] Canonicalize parameters and include rule/provider/configuration/visibility versions.

Acceptance evidence to produce:

- [ ] Failed, computing and incomplete-empty results cannot be mistaken for complete false.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-QRY-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P05, P06, P08 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [QRY-01](../../c-agent-harness-design/research/tasks/QRY-01.md).

## GO-QRY-02

**Capture dynamic dependency receipts.**

Status: **open**. Route: Custom Go memo/receipt engine; algorithmic references.

C trace: `QRY-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Record source, field, configuration, generated-artifact and subquery reads from trusted execution paths. **Acceptance evidence:** Results and full dependency sets publish together; interrupted analysis cannot publish a prefix receipt.

Prerequisites: `GO-QRY-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Expose a tracked reader that records field, object, query and external-evidence dependencies.
- [ ] Prevent ordinary filesystem/database reads inside certified pure evaluators.

Acceptance evidence to produce:

- [ ] A changed hidden input is detected or the query is explicitly marked untracked/nonreusable.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-QRY-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P05, P06, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [QRY-02](../../c-agent-harness-design/research/tasks/QRY-02.md).

## GO-QRY-03

**Implement predicate and membership receipts.**

Status: **open**. Route: Custom Go memo/receipt engine; algorithmic references.

C trace: `QRY-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Track dependencies on absence, directory membership, child lists, globs and searched scopes. **Acceptance evidence:** Concurrent insertion after an empty export query is detected at commit even when no source object was returned.

Prerequisites: `GO-QRY-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement scope membership generations and predicate/range receipts for negative answers.
- [ ] Include searched universe, configuration coverage and index completeness watermark.

Acceptance evidence to produce:

- [ ] Two no-export observations detect conflicting creation even with empty node read sets.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-QRY-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P07, P08 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [QRY-03](../../c-agent-harness-design/research/tasks/QRY-03.md).

## GO-QRY-04

**Implement correct incremental reuse.**

Status: **open**. Route: Custom Go memo/receipt engine; algorithmic references.

C trace: `QRY-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Separate dirty state, invalidity, value equivalence and provenance renewal; validate authorization scope. **Acceptance evidence:** Cache tests cover changed headers, provider revisions, permissions and unchanged values under changed inputs.

Prerequisites: `GO-QRY-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build memo validation, reverse dependency indexes and output-equivalence policies.
- [ ] Separate semantic equality from source-byte/span equality.

Acceptance evidence to produce:

- [ ] Reuse preserves comments/source mappings while avoiding unnecessary downstream type recomputation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-QRY-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P05, P06, P07 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [QRY-04](../../c-agent-harness-design/research/tasks/QRY-04.md).

## GO-QRY-05

**Define recursive analysis behavior.**

Status: **open**. Route: Custom Go memo/receipt engine; algorithmic references.

C trace: `QRY-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Classify allowed cycles, fixed-point rules, convergence, iteration limits and incomplete outcomes by analysis. **Acceptance evidence:** Recursive fixtures terminate under the declared policy and never label a budget-limited result exhaustive.

Prerequisites: `GO-QRY-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Classify query cycles as forbidden or supported monotone fixed-point components.
- [ ] Define lattice, iteration budget, cancellation and incomplete convergence outcomes.

Acceptance evidence to produce:

- [ ] Recursive analysis never returns a convenient empty value to break a cycle.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-QRY-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P08, P10 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [QRY-05](../../c-agent-harness-design/research/tasks/QRY-05.md).

## GO-QRY-06

**Implement bounded concurrent queries.**

Status: **open**. Route: Custom Go memo/receipt engine; algorithmic references.

C trace: `QRY-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Specify shared-job cancellation, worker generations, pagination, snapshot pins and publication. **Acceptance evidence:** One cancelled waiter does not corrupt other waiters, and worker death releases all owned pins.

Prerequisites: `GO-QRY-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Coalesce identical in-flight queries with per-subscriber ownership and cancellation.
- [ ] Bound fanout, queue bytes, retained snapshots and worker reservations.

Acceptance evidence to produce:

- [ ] Cancelling one subscriber cannot destroy another's still-owned shared result.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-QRY-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P15, P17, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [QRY-06](../../c-agent-harness-design/research/tasks/QRY-06.md).

## GO-QRY-07

**Integrate query receipts with commits and context.**

Status: **open**. Route: Custom Go memo/receipt engine; algorithmic references.

C trace: `QRY-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Make transaction validation and context assembly consume the same receipt semantics. **Acceptance evidence:** Negative-read, stale-context and partial-index scenarios pass with measured invalidation cost.

Prerequisites: `GO-QRY-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Bind query receipts to transformation validation and context assembly manifests.
- [ ] Revalidate required generations at the short publication boundary.

Acceptance evidence to produce:

- [ ] A stale or visibility-scoped negative result cannot authorize a global edit.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-QRY-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G36](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P07, P21, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [QRY-07](../../c-agent-harness-design/research/tasks/QRY-07.md).

