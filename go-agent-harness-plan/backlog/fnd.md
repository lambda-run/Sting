# Product scope, targets and budgets

8 Go counterparts; all implementation work remains open.

## Workstream contract

Treat Go as an alternative implementation with the same complete product obligations. Define claims by execution profile and measure the complete dependency closure. Do not promise impossible breakage prevention; state recoverable failure classes and independent restore assumptions. Every architectural decision records evidence, uncertainty and a review trigger.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-FND-01

**Capture the product requirements.**

Status: **open**. Route: Architecture decisions and measurable requirements.

C trace: `FND-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Map browser execution, small memory and disk, concurrency, fast builds, self-contained delivery, security, self-modification, AST awareness, parallel edits, Git, FUSE, constrained managed-object writes, and recovery to backlog IDs. Treat full representational fidelity and rich manipulation as explicit product requirements across source, documentation, plans, revisions, and dependency graphs. Stage implementation without silently narrowing the target to what an available backend happens to expose.

Prerequisites: requirements baseline; no implementation prerequisite. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Translate the conversation into Go requirement IDs without deleting C/provider/browser obligations.
- [ ] Separate hard semantics, deployment goals and hypotheses that need measurement.

Acceptance evidence to produce:

- [ ] Every existing C task and user demo claim has a traceable Go disposition.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-FND-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-FND-02

**Choose the first useful agent task.**

Status: **open**. Route: Architecture decisions and measurable requirements.

C trace: `FND-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Specify one bounded task involving a model response and a tool operation that can run through native and browser hosts; keep controlled-response and live-model variants.

Prerequisites: `GO-FND-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Choose a vertical slice combining a managed document edit, Go semantic change and acceptance evidence.
- [ ] Include one cancellation race and one stale-read conflict in the first scenario.

Acceptance evidence to produce:

- [ ] The slice exercises real shared contracts rather than only a model chat loop.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-FND-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-FND-03

**Write the runtime and tooling boundary.**

Status: **open**. Route: Architecture decisions and measurable requirements.

C trace: `FND-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define the C execution core, host adapters, compiler workers, object broker, version coordinator, effect broker, and recovery supervisor; identify which process owns each responsibility.

Prerequisites: `GO-FND-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Draw module/process boundaries for broker, supervisor, repair tool and language workers.
- [ ] Record imports, authority, durable ownership and deployment closure for each.

Acceptance evidence to produce:

- [ ] No component can mutate another's authoritative state through an undocumented interface.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-FND-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-FND-04

**Record supported Go targets and retained C language coverage.**

Status: **open**. Route: Architecture decisions and measurable requirements.

C trace: `FND-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Proposed starting point: C17, Linux x86_64, and wasm32 browser builds. Decide subsequent Linux ARM64 and macOS scope from actual backend support.

Prerequisites: `GO-FND-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Record standard Go native and js/wasm targets, supported host OS/architectures and retained C dialect coverage.
- [ ] Distinguish compiler target availability from database/provider/backend support.

Acceptance evidence to produce:

- [ ] Each supported profile has a capability matrix and unsupported cases fail explicitly.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-FND-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-FND-05

**Define the versioned identities.**

Status: **open**. Route: Architecture decisions and measurable requirements.

C trace: `FND-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Specify IDs for actors, managed objects, read receipts, revisions, builds, artifacts, transactions, operations, checkpoints, schemas, contracts, and traces; document their relationships. Include stable task IDs, task/plan revisions, attempt IDs, input manifests, evidence revisions, and head generations from REV without introducing a second identity scheme.

Prerequisites: `GO-FND-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define distinct Go types and canonical encodings for logical, revision, operation and provider identities.
- [ ] Forbid pointer/position-based persistent identity and separate content hashes from capabilities.

Acceptance evidence to produce:

- [ ] Cross-language fixtures preserve domain separation and reject malformed identities.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-FND-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-FND-06

**Set measurable budgets.**

Status: **open**. Route: Architecture decisions and measurable requirements.

C trace: `FND-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> After the first baseline, set hardware-specific budgets for artifact size, actor memory, build time, scheduling latency, throughput, and recovery time. Keep targets separate from measured results.

Prerequisites: `GO-FND-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define measurement methodology for RSS, total worker bytes, disk closure, build latency and useful throughput.
- [ ] Set provisional experiments before choosing numerical product budgets.

Acceptance evidence to produce:

- [ ] No budget is presented as achieved until a versioned workload produces evidence.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-FND-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-FND-07

**Keep an architecture decision log.**

Status: **open**. Route: Architecture decisions and measurable requirements.

C trace: `FND-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Record alternatives and selection evidence for compiler integration, Git storage, filesystem views, sandbox backend, state persistence, and activation semantics.

Prerequisites: `GO-FND-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Create Markdown ADR schemas with alternatives, source references, decision owner and reconsideration trigger.
- [ ] Bind accepted decisions to compatible version sets and affected tasks.

Acceptance evidence to produce:

- [ ] Superseding a decision preserves the old rationale and invalidates dependent claims explicitly.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-FND-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-FND-08

**Set project tracking conventions.**

Status: **open**. Route: Architecture decisions and measurable requirements.

C trace: `FND-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use stable task IDs, explicit prerequisites, pending/active/blocked/done states, and evidence links. Assign owners when contributors exist; do not invent dates or completion.

Prerequisites: `GO-FND-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Use stable task IDs, dependencies, acceptance evidence and revisioned status projections.
- [ ] Keep research-complete, design-proposed and implementation-verified as separate states.

Acceptance evidence to produce:

- [ ] This research package cannot accidentally mark production implementation tasks complete.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-FND-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G04](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

