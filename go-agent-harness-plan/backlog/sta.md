# Durability, checkpoints and replay

8 Go counterparts; all implementation work remains open.

## Workstream contract

Durability is an explicit store guarantee tied to named commit boundaries. Go serialization and successful channel sends do not establish it. Checkpoints include actor frames, inbox/outbox positions, operation settlement and object roots. External effects require reconciliation; historical replay is observational unless current authority separately authorizes new work.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-STA-01

**Specify the event and checkpoint formats.**

Status: **open**. Route: Custom journal protocol over qualified Go storage adapter.

C trace: `STA-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Version actor events, messages, operation records, and checkpoints; define validation, compatibility, and maximum sizes. Include MSG protocol versions, message identity, sender incarnation, causal/reply links, and the durability class. Pin the task/plan/code/schema and input manifest needed to interpret a checkpoint; replay retains original evidence and does not confer present-day authority.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define versioned journal records with checksums, sequence domains and canonical payload references.
- [ ] Separate durable state transitions from disposable diagnostic events.

Acceptance evidence to produce:

- [ ] Truncated, duplicate or unknown mandatory records have deterministic recovery outcomes.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-STA-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P20, P21, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-STA-02

**Implement durable append and recovery.**

Status: **open**. Route: Custom journal protocol over qualified Go storage adapter.

C trace: `STA-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Choose commit/fsync semantics; recover interrupted tails, detect corruption, and test process loss at write boundaries.

Prerequisites: `GO-STA-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Map append/flush/commit behavior to actual engine and filesystem guarantees.
- [ ] Inject crashes around each return boundary and record acknowledged versus uncertain commits.

Acceptance evidence to produce:

- [ ] Recovery never loses a transition reported durable under the documented failure model.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-STA-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P20, P21, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-STA-03

**Serialize frames and mailboxes.**

Status: **open**. Route: Custom journal protocol over qualified Go storage adapter.

C trace: `STA-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use stable IDs and values rather than raw pointers, native stack frames, file descriptors, or compiler-owned AST objects.

Prerequisites: `GO-STA-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Serialize frame variants, inbox cursors, outbox intents and pending operation references.
- [ ] Restore only portable values and resolve native handles through new worker generations.

Acceptance evidence to produce:

- [ ] A checkpoint cannot revive a raw Go pointer, channel or expired host handle.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-STA-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P20, P21, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-STA-04

**Record effect intent and settlement.**

Status: **open**. Route: Custom journal protocol over qualified Go storage adapter.

C trace: `STA-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Journal requested, dispatched, completed, failed, and uncertain outcomes so recovery can distinguish what is known. Persist inbox deduplication, the applicable actor/object transition, and outgoing message intent in one supported local transaction; delivery and external effects retain their own receipts.

Prerequisites: `GO-STA-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Persist external-effect intent before dispatch and settlement after verified outcome.
- [ ] Keep unknown-outcome records pending reconciliation rather than marking timeout as failure.

Acceptance evidence to produce:

- [ ] Executed-but-unacknowledged operations are not blindly repeated after restart.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-STA-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P20, P21, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-STA-05

**Implement duplicate suppression and reconciliation.**

Status: **open**. Route: Custom journal protocol over qualified Go storage adapter.

C trace: `STA-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use idempotency keys when external systems support them; reconcile uncertain outcomes and require an explicit policy for non-idempotent operations.

Prerequisites: `GO-STA-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement durable dedup scopes and provider-specific reconciliation adapters.
- [ ] Define retention windows and behavior when an idempotency record expires.

Acceptance evidence to produce:

- [ ] Duplicate delivery cannot produce duplicate logical acceptance within the promised scope.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-STA-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P20, P21, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-STA-06

**Capture consistent checkpoints.**

Status: **open**. Route: Custom journal protocol over qualified Go storage adapter.

C trace: `STA-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Coordinate frames, mailbox positions, code versions, journal offsets, and capability references at defined safe points.

Prerequisites: `GO-STA-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Register checkpoint roots before collection and snapshot all coordinated state consistently.
- [ ] Abort or retry if the closure cannot be captured under bounded resources.

Acceptance evidence to produce:

- [ ] GC during checkpoint creation cannot produce a backup missing referenced objects.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-STA-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P20, P21, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-STA-07

**Implement schema migrations.**

Status: **open**. Route: Custom journal protocol over qualified Go storage adapter.

C trace: `STA-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Validate migration input/output, retain the original state, and specify whether rollback uses an old checkpoint or a reversible migration.

Prerequisites: `GO-STA-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Version migration readers/writers and keep compatibility manifests with checkpoints.
- [ ] Run migrations in isolated candidates with retained pre-migration state.

Acceptance evidence to produce:

- [ ] Failed migration leaves a usable prior checkpoint and precise error evidence.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-STA-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P20, P21, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-STA-08

**Define retention and replay boundaries.**

Status: **open**. Route: Custom journal protocol over qualified Go storage adapter.

C trace: `STA-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Separate reproducible local computation from external effects and model nondeterminism; retain needed artifacts and cap history growth.

Prerequisites: `GO-STA-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Distinguish audit retention, replay closure, cache retention and effect-dedup retention.
- [ ] Prevent policy-driven deletion from claiming exact replay remains available.

Acceptance evidence to produce:

- [ ] A pruned request is shown as redacted/unavailable rather than reconstructed from current heads.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-STA-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P20, P21, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

