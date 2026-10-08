# Comparison materials and failure reproduction

5 Go counterparts; all implementation work remains open.

## Workstream contract

The exact DeepSeek harness/paper and Small Machines product must be identified before making a technical comparison. Preserve the C reference tasks and add Go-specific measurements using identical scenarios. A reported failure is an observation to reproduce, not evidence that every upstream design has the same weakness.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-REF-01

**Pin the comparison materials.**

Status: **open**. Route: Pinned reference research; no unidentified-harness assumptions.

C trace: `REF-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Record exact DeepSeek Harness and Cordis revisions, the linked paper version, runtime configuration, model, and platform before making behavioral comparisons.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Pin the exact DeepSeek paper/repository, Niwa revision and Small Machines API/product.
- [ ] Record accessible evidence and unresolved identity instead of guessing similarly named projects.

Acceptance evidence to produce:

- [ ] Every comparison claim points to a specific inspected version or is marked unverified.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REF-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G62](../research/package-catalog.md), [G01](../research/package-catalog.md).
Inherited theory: P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REF-02

**Map the component lifecycle.**

Status: **open**. Route: Pinned reference research; no unidentified-harness assumptions.

C trace: `REF-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Document registration, activation, dependency changes, cleanup ordering, reload, persistence, and the boundary of managed effects in the pinned implementation.

Prerequisites: `GO-REF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Map reference model/tool/actor/storage/upgrade lifecycles to the shared harness contracts.
- [ ] Identify missing atomicity, authority and recovery boundaries independently of programming language.

Acceptance evidence to produce:

- [ ] The comparison distinguishes absent features from uninspected implementation details.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REF-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G62](../research/package-catalog.md), [G01](../research/package-catalog.md).
Inherited theory: P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REF-03

**Reproduce the reported core failure.**

Status: **open**. Route: Pinned reference research; no unidentified-harness assumptions.

C trace: `REF-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Capture the user's failure scenario when available; otherwise build a separately labeled representative scenario. Retain commands and traces without claiming the user's issue was reproduced.

Prerequisites: `GO-REF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Reproduce the user-observed core breakage in a disposable reference environment.
- [ ] Capture input, filesystem/database damage, surviving recovery tools and version history.

Acceptance evidence to produce:

- [ ] A deterministic or well-characterized failure artifact supports the proposed recovery requirement.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REF-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G62](../research/package-catalog.md), [G01](../research/package-catalog.md).
Inherited theory: P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REF-04

**Write a capability comparison.**

Status: **open**. Route: Pinned reference research; no unidentified-harness assumptions.

C trace: `REF-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Compare plugin replacement, structural code edits, concurrent conflict handling, state migration, recovery, and footprint using observed behavior and documented scope.

Prerequisites: `GO-REF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Compare Go and C profiles on complete AST access, revisions, isolation and update closure.
- [ ] Include native workers, browser remote dependencies and licensing costs.

Acceptance evidence to produce:

- [ ] The matrix does not award zero dependencies to a broker that hides external compilers.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REF-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G62](../research/package-catalog.md), [G01](../research/package-catalog.md).
Inherited theory: P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REF-05

**Define comparison workloads.**

Status: **open**. Route: Pinned reference research; no unidentified-harness assumptions.

C trace: `REF-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Run equivalent useful tasks and failure scenarios with matched model settings, tools, resources, and accounting; separate implementation defects from architectural limitations.

Prerequisites: `GO-REF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Freeze equivalent source corpora, model traces, concurrency schedules and failure injections.
- [ ] Separate reference implementation performance from provider/network variability.

Acceptance evidence to produce:

- [ ] Every reported advantage names workload, hardware, version and confidence limits.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REF-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G62](../research/package-catalog.md), [G01](../research/package-catalog.md).
Inherited theory: P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

