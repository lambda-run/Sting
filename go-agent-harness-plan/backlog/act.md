# Actors and resumable frames

9 Go counterparts; all implementation work remains open.

## Workstream contract

Go channels and goroutines are execution mechanisms, not durable actors. Frames use explicit tagged continuations. Admission bounds messages and bytes before spawning work, with independent control capacity. One turn owns mutable frame state; all published payloads are immutable or copied. Framework adoption must preserve the same observable transition protocol.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-ACT-01

**Specify the actor state machine.**

Status: **open**. Route: Custom durable-turn scheduler; framework comparison.

C trace: `ACT-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define creation, runnable, waiting, suspended, cancelling, failed, and completed states plus legal transitions and supervision behavior.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define actor states, transition inputs and durable event outputs as typed Go records.
- [ ] Specify panic, cancellation, stop and supervision outcomes without relying on goroutine disappearance.

Acceptance evidence to produce:

- [ ] Every accepted inbox event produces one durable transition or an explicit retryable failure.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-ACT-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G35](../research/package-catalog.md), [G55](../research/package-catalog.md).
Inherited theory: P15, P16, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-ACT-02

**Define resumable actor frames.**

Status: **open**. Route: Custom durable-turn scheduler; framework comparison.

C trace: `ACT-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Store code version, schema version, continuation state, mailbox position, pending operation IDs, and capability handles as explicit data. Pin the task definition, plan snapshot, attempt, and resolved input manifest; use an explicit transition when adopting newer task or code revisions.

Prerequisites: `GO-ACT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Represent suspension points with frame tags and serialized local values/operation references.
- [ ] Exclude closures, channels, mutexes, contexts and native pointers from durable frames.

Acceptance evidence to produce:

- [ ] Restart resumes a pending model/tool wait without serializing a Go stack.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-ACT-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G35](../research/package-catalog.md), [G55](../research/package-catalog.md).
Inherited theory: P15, P16, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-ACT-03

**Implement bounded mailboxes.**

Status: **open**. Route: Custom durable-turn scheduler; framework comparison.

C trace: `ACT-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Set count and byte limits, ordering rules, overflow behavior, and backpressure for producers. Reuse MSG delivery classes and bounded control/progress handling; make acceptance and overflow visible without silently dropping required commands.

Prerequisites: `GO-ACT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement admission by message count and byte cost before mailbox insertion.
- [ ] Reserve separate control messages and store large payloads as charged artifact references.

Acceptance evidence to produce:

- [ ] Oversized or saturated mailboxes reject/defer work while cancellation remains deliverable.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-ACT-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G35](../research/package-catalog.md), [G55](../research/package-catalog.md).
Inherited theory: P15, P16, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-ACT-04

**Build the scheduler.**

Status: **open**. Route: Custom durable-turn scheduler; framework comparison.

C trace: `ACT-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Start with a simple event-driven scheduler; define fairness, work budgets, wakeups, and yield points before adding worker threads. Route language analysis as bounded cancellable jobs through LNG-05 worker ownership and cache rules; expensive parsing or project indexing must not monopolize the agent scheduler.

Prerequisites: `GO-ACT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Compare bounded turn workers with goroutine-per-active-actor and framework adapters.
- [ ] Measure fairness, runnable queue cost and wait-state memory under identical durable semantics.

Acceptance evidence to produce:

- [ ] The selected scheduler meets measured latency/resource bounds without starving low-volume actors.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-ACT-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G35](../research/package-catalog.md), [G55](../research/package-catalog.md).
Inherited theory: P15, P16, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-ACT-05

**Handle asynchronous completions.**

Status: **open**. Route: Custom durable-turn scheduler; framework comparison.

C trace: `ACT-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Correlate model/tool results with operation IDs and actor generations; reject stale or duplicate completions according to explicit rules. Use MSG correlation and causal identifiers, revocable reply routes, and distinct accepted versus completed outcomes.

Prerequisites: `GO-ACT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Match completions to operation, attempt, snapshot and worker/owner generations.
- [ ] Atomically record accepted, duplicate, late or superseded disposition.

Acceptance evidence to produce:

- [ ] A restarted worker's stale completion cannot advance an actor's new frame.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-ACT-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G35](../research/package-catalog.md), [G55](../research/package-catalog.md).
Inherited theory: P15, P16, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-ACT-06

**Implement deadlines and cancellation.**

Status: **open**. Route: Custom durable-turn scheduler; framework comparison.

C trace: `ACT-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Propagate cancellation through child actors and host operations; release owned resources and settle pending work consistently.

Prerequisites: `GO-ACT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Propagate cancellation through operation trees with requested/stopped/settled states.
- [ ] Escalate uncooperative work at process/backend boundaries and retain unknown effects.

Acceptance evidence to produce:

- [ ] Parent cancellation does not claim descendants stopped before their settlement evidence exists.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-ACT-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G35](../research/package-catalog.md), [G55](../research/package-catalog.md).
Inherited theory: P15, P16, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-ACT-07

**Account for memory and resources.**

Status: **open**. Route: Custom durable-turn scheduler; framework comparison.

C trace: `ACT-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Track frames, mailboxes, context, buffers, and active operations per actor and per execution group; enforce quotas through the appropriate host.

Prerequisites: `GO-ACT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Charge frames, buffers, goroutines, native allocations and pinned revisions to owners.
- [ ] Implement reservation release on turn completion, cancellation and fenced crash recovery.

Acceptance evidence to produce:

- [ ] Repeated actor restarts do not leak pins or evade ancestor budgets.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-ACT-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G35](../research/package-catalog.md), [G55](../research/package-catalog.md).
Inherited theory: P15, P16, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-ACT-08

**Add actor supervision and subagents.**

Status: **open**. Route: Custom durable-turn scheduler; framework comparison.

C trace: `ACT-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Support parent-child relationships, bounded spawn, restart policies, failure propagation, result collection, and parent cancellation. Express delegation and task/result joins through MSG lifecycle contracts with explicit deadline and stale-generation behavior.

Prerequisites: `GO-ACT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Add supervision policies with bounded restart intensity and child budget inheritance.
- [ ] Distinguish logical subagent result acceptance from transport delivery and child exit.

Acceptance evidence to produce:

- [ ] A failing child cannot recursively spawn unlimited replacements or complete a stale parent goal.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-ACT-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G35](../research/package-catalog.md), [G55](../research/package-catalog.md).
Inherited theory: P15, P16, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-ACT-09

**Validate concurrency boundaries.**

Status: **open**. Route: Custom durable-turn scheduler; framework comparison.

C trace: `ACT-09`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Make shared-memory access explicit if threads are introduced; document that logical actors do not isolate arbitrary native C memory corruption.

Prerequisites: `GO-ACT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Exercise concurrent producers, restart-before-send, cancellation storms and saturated workers.
- [ ] Use race instrumentation plus deterministic protocol traces where possible.

Acceptance evidence to produce:

- [ ] No writable alias crosses a committed frame boundary and all resource reservations settle.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-ACT-09`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G35](../research/package-catalog.md), [G55](../research/package-catalog.md).
Inherited theory: P15, P16, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

