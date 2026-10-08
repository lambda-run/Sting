# Evidence-backed demonstrations

6 Go counterparts; all implementation work remains open.

## Workstream contract

Demos are acceptance scenarios, not edited narratives. Each declares profile, source/build/evaluator versions, full dependency closure and measured outcomes. Show rejected/uncertain operations as well as successful ones. Do not claim impossible-to-break behavior; demonstrate the exact containment and recovery guarantees exercised.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-DEM-01

**Demonstrate real browser agents.**

Status: **open**. Route: Complete scenarios tied to immutable benchmark manifests.

C trace: `DEM-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Show the C loop executing in Wasm with a tool call and inspectable actor state; identify the model and compiler services involved.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Show a browser-local actor performing a managed edit with persistent revision history.
- [ ] Label any remote model/compiler call and reload the worker mid-scenario.

Acceptance evidence to produce:

- [ ] The demo proves local state execution and honest persistence/recovery behavior.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-DEM-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P12, P22, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-DEM-02

**Demonstrate small deployment and fast rebuilds.**

Status: **open**. Route: Complete scenarios tied to immutable benchmark manifests.

C trace: `DEM-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Start from the documented compatible host, show artifact/install sizes, time a clean build and an edit/rebuild, and disclose optional tooling costs.

Prerequisites: `GO-DEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Show cold/warm build and installed/RSS measurements for a named full profile.
- [ ] Include compiler/native/guest closure alongside the broker binary.

Acceptance evidence to produce:

- [ ] The small-footprint claim is reproducible from retained workload and manifest data.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-DEM-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P12, P22, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-DEM-03

**Demonstrate high actor concurrency.**

Status: **open**. Route: Complete scenarios tied to immutable benchmark manifests.

C trace: `DEM-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Run a bounded workload sweep with live throughput, latency, memory, and backpressure; show completed work rather than actor count alone.

Prerequisites: `GO-DEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Run many actors with bounded admission, fair progress and control-plane reserve.
- [ ] Report accepted work, memory and cancellation latency as load rises.

Acceptance evidence to produce:

- [ ] Concurrency numbers do not count idle identities or dropped/rejected work as throughput.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-DEM-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P12, P22, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-DEM-04

**Demonstrate concurrent semantic edits.**

Status: **open**. Route: Complete scenarios tied to immutable benchmark manifests.

C trace: `DEM-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Have subagents modify related code, detect the changed contract, reconcile proposals, and validate the resulting combined candidate. Show version-bound object reads and conflict resolution surviving a subagent context reset. Present the proposal, invalidation, conflict, reconciliation, and commit as one typed exchange; inject a duplicate delivery and a stale reply without duplicating a committed transition.

Prerequisites: `GO-DEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Run rename/move and absent-export races with full semantic receipts.
- [ ] Display compatible composition, rejected conflict and bounded reconciliation evidence.

Acceptance evidence to produce:

- [ ] The demo catches a conflict invisible to textual overlap detection.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-DEM-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P12, P22, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-DEM-05

**Demonstrate failed self modification and recovery.**

Status: **open**. Route: Complete scenarios tied to immutable benchmark manifests.

C trace: `DEM-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Activate a crashing or hanging candidate in its failure domain, recover the retained version and durable work, then use the trace to repair and activate a successor.

Prerequisites: `GO-DEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Activate a deliberately faulty candidate under independent supervision, then recover.
- [ ] Show preserved experiment history, generation fences and valid fallback closure.

Acceptance evidence to produce:

- [ ] Recovery succeeds without granting the candidate authority over its own evaluator.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-DEM-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P12, P22, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-DEM-06

**Demonstrate containment and version history.**

Status: **open**. Route: Complete scenarios tied to immutable benchmark manifests.

C trace: `DEM-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Show denied capabilities, enforced limits, retained source/artifact/state identities, and rollback behavior with the guarantee's stated assumptions. Attempt raw file writes to a managed contract, show the denial, then apply the authorized object operation and inspect the generated file projection. Edit a task's acceptance criteria while an older attempt runs; inspect both histories and show that the old result cannot silently mark the new task revision done. Change a documented API, inspect affected plan/document nodes, and show the documentation requirement blocking acceptance until an authorized update or no-impact decision is validated. Search the accepted snapshot and open the exact supporting nodes.

Prerequisites: `GO-DEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Attempt a forbidden raw-file/policy mutation and show the authorized structural path.
- [ ] Inspect effect and publication history after containment and restore.

Acceptance evidence to produce:

- [ ] The demonstration preserves exact human decisions and does not resurrect old grants.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-DEM-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P12, P22, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

