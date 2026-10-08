# System-wide liveness and resource ownership

7 Go counterparts; all implementation work remains open.

## Workstream contract

Local bounded queues do not guarantee global progress. Model resources shared across actor turns, queries, compiler workers, database connections, pins and commit queues. Admission, acquisition order, control reserves and victim selection are protocol rules. Report fairness and liveness under explicit assumptions, including unresponsive external services.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-LIV-01

**Build the resource and wait model.**

Status: **open**. Route: Custom admission/wait model around Go workers and adapters.

C trace: `LIV-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Inventory mailbox credits, workers, transactions, pins, storage, commit lanes and model budgets. **Acceptance evidence:** A reviewable wait graph identifies possible cycles and release ownership.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Inventory every scarce resource and build owner/wait edges with attempt generations.
- [ ] Include retained snapshots and commit capacity as resources, not only goroutines.

Acceptance evidence to produce:

- [ ] A deadlock trace identifies the actual cross-component wait cycle.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LIV-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G35](../research/package-catalog.md), [G41](../research/package-catalog.md), [G55](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P15, P16, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [LIV-01](../../c-agent-harness-design/research/tasks/LIV-01.md).

## GO-LIV-02

**Specify admission and acquisition rules.**

Status: **open**. Route: Custom admission/wait model around Go workers and adapters.

C trace: `LIV-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define resource order, reservations or rollback for multi-resource operations. **Acceptance evidence:** A task cannot hold scarce resources indefinitely while waiting for a model or a full mailbox.

Prerequisites: `GO-LIV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define acquire-all or ordered staged reservations with release-before-wait rules.
- [ ] Prohibit holding database transactions or exclusive worker slots across model waits.

Acceptance evidence to produce:

- [ ] A parent/child nested operation cannot deadlock by consuming the only required slot.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LIV-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G35](../research/package-catalog.md), [G41](../research/package-catalog.md), [G55](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P15, P16 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [LIV-02](../../c-agent-harness-design/research/tasks/LIV-02.md).

## GO-LIV-03

**Reserve control and recovery capacity.**

Status: **open**. Route: Custom admission/wait model around Go workers and adapters.

C trace: `LIV-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Ensure cancellation, cleanup, failure notification, checkpointing and recovery remain schedulable. **Acceptance evidence:** Saturated ordinary work cannot prevent the operations needed to drain or stop it.

Prerequisites: `GO-LIV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Reserve independent queue/memory/execution capacity for cancel, revoke, expiry and recovery.
- [ ] Define pressure modes that shed speculation and disposable caches first.

Acceptance evidence to produce:

- [ ] Cancellation still progresses when ordinary work reaches every configured limit.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LIV-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G35](../research/package-catalog.md), [G41](../research/package-catalog.md), [G55](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P16, P22, P28 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [LIV-03](../../c-agent-harness-design/research/tasks/LIV-03.md).

## GO-LIV-04

**Implement fair work accounting.**

Status: **open**. Route: Custom admission/wait model around Go workers and adapters.

C trace: `LIV-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Budget expensive parsing/indexing and actor execution by useful work cost, with explicit yield points. **Acceptance evidence:** Load tests report bounded starvation and tail latency across short and long jobs.

Prerequisites: `GO-LIV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement weighted fair admission using measured CPU/memory/I/O reservations.
- [ ] Charge failed speculation and retries to the same owner budget.

Acceptance evidence to produce:

- [ ] High-volume actors cannot indefinitely starve small admitted work.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LIV-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G35](../research/package-catalog.md), [G41](../research/package-catalog.md), [G55](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P15, P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [LIV-04](../../c-agent-harness-design/research/tasks/LIV-04.md).

## GO-LIV-05

**Reclaim abandoned ownership.**

Status: **open**. Route: Custom admission/wait model around Go workers and adapters.

C trace: `LIV-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Tie resources to operation and incarnation; reconcile worker death, actor restart and expired preparation. **Acceptance evidence:** Dead workers release pins and slots exactly once without invalidating live shared users.

Prerequisites: `GO-LIV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Reclaim resources after fenced owner crash or lease expiry with idempotent cleanup.
- [ ] Quarantine uncertain external/native resources until settlement is known.

Acceptance evidence to produce:

- [ ] A crashed worker's pins and slots cannot remain permanently charged without visibility.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LIV-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G35](../research/package-catalog.md), [G41](../research/package-catalog.md), [G55](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P18, P21, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [LIV-05](../../c-agent-harness-design/research/tasks/LIV-05.md).

## GO-LIV-06

**Bound restart and conflict loops.**

Status: **open**. Route: Custom admission/wait model around Go workers and adapters.

C trace: `LIV-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Set supervision, retry, reconciliation and speculative-branch ceilings with inspectable escalation. **Acceptance evidence:** Crash loops and repeated conflicts stop consuming resources after policy limits.

Prerequisites: `GO-LIV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Bound restart intensity, conflict retries, reindex storms and self-upgrade loops.
- [ ] Preserve escalation counters across actor/process restarts.

Acceptance evidence to produce:

- [ ] Repeated failure reaches a stable stopped/review state instead of an infinite recovery loop.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LIV-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G35](../research/package-catalog.md), [G41](../research/package-catalog.md), [G55](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P13, P15, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [LIV-06](../../c-agent-harness-design/research/tasks/LIV-06.md).

## GO-LIV-07

**Explore combined saturation scenarios.**

Status: **open**. Route: Custom admission/wait model around Go workers and adapters.

C trace: `LIV-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Inject full queues, exhausted workers, disk pressure and cancellation at controlled schedule points. **Acceptance evidence:** The system reaches an allowed progress, failure or recovery state without unexplained deadlock.

Prerequisites: `GO-LIV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Explore saturated mailbox/database/compiler/pin scenarios in a finite model and real adapters.
- [ ] Record control latency and resources released under each victim policy.

Acceptance evidence to produce:

- [ ] Every explored nonterminal state has a permitted progress/recovery transition under its assumptions.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LIV-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G35](../research/package-catalog.md), [G41](../research/package-catalog.md), [G55](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P22, P27, P28 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [LIV-07](../../c-agent-harness-design/research/tasks/LIV-07.md).

