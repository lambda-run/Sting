# Supervision, activation and repair

9 Go counterparts; all implementation work remains open.

## Workstream contract

Recovery must function when the broker or its current database cannot start. Keep the bootstrap dependency closure small and independent. Activation changes a durable generation record, not merely a process pointer. Old workers and effects are fenced at the host boundary. The supervisor's own update path retains a prior usable bootstrap.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-RCV-01

**Implement the external supervisor.**

Status: **open**. Route: Independent Go or retained C bootstrap; staged process replacement.

C trace: `RCV-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Own launch, termination, resource limits, activation records, fallback selection, and candidate health checks outside the candidate process.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build a minimal supervisor that verifies release manifests and starts a selected generation.
- [ ] Keep its state readable without the main runtime's current database/schema.

Acceptance evidence to produce:

- [ ] A broker startup crash leaves emergency inspection and fallback selection available.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-RCV-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P21, P23, P24, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-RCV-02

**Specify the activation transaction.**

Status: **open**. Route: Independent Go or retained C bootstrap; staged process replacement.

C trace: `RCV-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Order artifact verification, checkpoint capture, trial launch, health validation, traffic/message handoff, and active-version publication.

Prerequisites: `GO-RCV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define prepared, activated, health-confirmed and rollback activation records.
- [ ] Identify the durable selection point and allowed outcomes for every crash interval.

Acceptance evidence to produce:

- [ ] At most one generation is authorized to dispatch after recovery.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-RCV-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P21, P23, P24, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-RCV-03

**Use generation fences for operation ownership.**

Status: **open**. Route: Independent Go or retained C bootstrap; staged process replacement.

C trace: `RCV-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Prevent old and replacement runtimes from both acting as the current writer or issuing the same pending effect.

Prerequisites: `GO-RCV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Attach generation fences to tools, workers, connections and publication requests.
- [ ] Validate at the last host/commit boundary, not only when work is queued.

Acceptance evidence to produce:

- [ ] An old process returning after activation cannot issue a newly authorized effect.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-RCV-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P21, P23, P24, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-RCV-04

**Implement safe-point handoff.**

Status: **open**. Route: Independent Go or retained C bootstrap; staged process replacement.

C trace: `RCV-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Drain or checkpoint supported work at yield points; keep old actors on their code version when migration is unsupported. Retain the original task/plan/input revisions with a restored attempt; joining it to newer work requires the same compatibility checks used during normal execution.

Prerequisites: `GO-RCV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement safe points that persist frames, cursors and pending operation settlement.
- [ ] Bound quiescence and define cancellation/escalation for stuck work.

Acceptance evidence to produce:

- [ ] Handoff neither loses an outbox intent nor repeats an already accepted inbox event.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-RCV-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P21, P23, P24, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-RCV-05

**Validate state and protocol compatibility.**

Status: **open**. Route: Independent Go or retained C bootstrap; staged process replacement.

C trace: `RCV-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Check message, ABI, frame, and capability contracts before launch; reject incompatible migrations without overwriting the original state.

Prerequisites: `GO-RCV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Check runtime/frame/protocol/provider/database/evaluator compatibility as one version set.
- [ ] Reject unsupported coexistence before touching the active state.

Acceptance evidence to produce:

- [ ] A candidate with a new frame schema cannot activate against an unreadable checkpoint.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-RCV-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P21, P23, P24, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-RCV-06

**Implement failure detection and rollback.**

Status: **open**. Route: Independent Go or retained C bootstrap; staged process replacement.

C trace: `RCV-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Exercise crashes, hangs, resource exhaustion, invalid migrations, and activation interruption; restore the retained artifact/checkpoint and reconcile effects.

Prerequisites: `GO-RCV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define health/evidence windows, bounded restart policy and fallback eligibility.
- [ ] Preserve failed candidate diagnostics and allocate a new generation for rollback.

Acceptance evidence to produce:

- [ ] Rollback cannot revive stale worker ownership or pretend an external effect was undone.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-RCV-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P21, P23, P24, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-RCV-07

**Make boot and repair idempotent.**

Status: **open**. Route: Independent Go or retained C bootstrap; staged process replacement.

C trace: `RCV-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Recover from an interrupted supervisor or machine restart by reading durable activation state; select a known usable version without depending on the broken candidate.

Prerequisites: `GO-RCV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Make repair operations inspectable, idempotent and safe under repeated invocation.
- [ ] Record partial progress and verify objects before changing recovery selections.

Acceptance evidence to produce:

- [ ] Interrupting repair at any documented boundary permits a consistent retry.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-RCV-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P21, P23, P24, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-RCV-08

**Design supervisor upgrades.**

Status: **open**. Route: Independent Go or retained C bootstrap; staged process replacement.

C trace: `RCV-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Allow edits to supervisor source through a separate candidate upgrade, retaining a working external launcher and fallback authority.

Prerequisites: `GO-RCV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Stage supervisor updates separately from ordinary runtime candidates.
- [ ] Retain a compatible older bootstrap and verify the emergency command path.

Acceptance evidence to produce:

- [ ] A bad supervisor candidate cannot remove the last independent repair route.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-RCV-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P21, P23, P24, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-RCV-09

**State the recovery guarantee and limits.**

Status: **open**. Route: Independent Go or retained C bootstrap; staged process replacement.

C trace: `RCV-09`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Name the fault model, storage/supervisor assumptions, data-loss window, external-effect limitations, and manual recovery steps.

Prerequisites: `GO-RCV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] State supported process/storage/backend failure classes and remaining host/key-loss assumptions.
- [ ] Test clean-host restoration in addition to local rollback.

Acceptance evidence to produce:

- [ ] Recovery claims name their backup and authority prerequisites explicitly.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-RCV-09`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P21, P23, P24, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

