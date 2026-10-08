# Messages, delegation and conflict protocols

8 Go counterparts; all implementation work remains open.

## Workstream contract

Use the same causal envelope family for delegation, semantic overlap, reconciliation, steering and completion. Transport IDs, logical operation IDs and acceptance decisions remain distinct. Durable inbox/frame/outbox transitions prevent loss; logical dedup and external reconciliation govern retries. Canonical revision hashing stays separate from transport serialization.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-MSG-01

**Specify the shared message vocabulary and envelope.**

Status: **open**. Route: Custom revision envelope; standard transports.

C trace: `MSG-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define query, command, and fact/event classes plus protocol-specific payloads such as delegate, propose edit, resolve conflict, result, and cancel. Carry message/request identity, protocol/schema version, causation/reply links, task/transaction IDs, and object snapshot or revision references. Specify received, accepted, running, completed, rejected, cancelled, and unknown outcomes where applicable; a delivery receipt never substitutes for a commit result. Task-related messages must carry the task definition revision and attempt ID; replies identify their input snapshot and result evidence rather than targeting an unqualified current task. LNG requests and replies include analysis capability, workspace snapshot, provider/configuration revision, worker generation, and completeness so late or partial facts cannot silently become current.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define typed envelopes with schema, sender, recipient, causation, attempt revision and payload reference.
- [ ] Enumerate delegation, query, conflict, steering and settlement variants with bounded decoding.

Acceptance evidence to produce:

- [ ] Unknown required variants fail negotiation rather than being silently ignored.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MSG-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P14, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MSG-02

**Define routing authority identity and causal order.**

Status: **open**. Route: Custom revision envelope; standard transports.

C trace: `MSG-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use runtime-authenticated actor references with incarnation/generation and scoped send/reply capabilities. Keep payload text separate from authority metadata, validate fact publishers, and use revocable reply routes for timed-out requests. Specify per-sender/per-conversation ordering within an incarnation, explicit causal links across senders, and commit ordering at the object/transaction authority; avoid relying on a global arrival order.

Prerequisites: `GO-MSG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Resolve routes against current actor generations and capability scopes.
- [ ] Preserve causal links and ordering domains without assuming global wall-clock order.

Acceptance evidence to produce:

- [ ] Reused actor names or remote reconnects cannot receive messages for an older authority generation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MSG-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P14, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MSG-03

**Implement durable inbox transition and outbox processing.**

Status: **open**. Route: Custom revision envelope; standard transports.

C trace: `MSG-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> For durable commands, atomically record the input/deduplication receipt, the permitted actor/object/protocol transition, and outgoing message intents in the chosen local transaction. Dispatch from the outbox with retry and stable operation IDs. Retain receipts through the supported retry horizon and reject stale generations after expiration. Scope the guarantee to local state; reconcile external effects separately. Ephemeral progress messages have explicit weaker guarantees.

Prerequisites: `GO-MSG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Commit inbox consumption, frame update and outbox intents in one store operation.
- [ ] Add sender retry and receiver dedup keyed by logical message identity.

Acceptance evidence to produce:

- [ ] Crash after commit but before send causes replay without duplicate logical acceptance.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MSG-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P14, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MSG-04

**Specify subagent request and cancellation lifecycles.**

Status: **open**. Route: Custom revision envelope; standard transports.

C trace: `MSG-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define bounded task delegation, acceptance, progress, result, failure, parent-child supervision, deadline handling, and result joins. Model timeout as potentially unknown completion until reconciled; specify which transition wins when cancellation races with commit. Prevent a restarted or cancelled actor's late result from silently replacing current work, and preserve durable task status for a fresh context. Apply REV-04 completion semantics to child joins: each accepted result must satisfy the revision and criteria requested by that parent attempt.

Prerequisites: `GO-MSG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement request/admit/start/propose-result/accept/cancel/settle exchanges for subagents.
- [ ] Carry parent goal revision, delegated budget and result evidence dependencies.

Acceptance evidence to produce:

- [ ] A child result from a superseded plan is archived and explicitly reconsidered, not auto-accepted.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MSG-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P14, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MSG-05

**Express edit conflicts through the same protocol.**

Status: **open**. Route: Custom revision envelope; standard transports.

C trace: `MSG-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Send edit proposals with exact read sets and versioned evidence; return accepted, stale, rejected, conflict, or committed outcomes from the authority that owns the transition. Store a conflict as an inspectable object referencing base/current/proposed versions, dispatch reconciliation as a normal task, and revalidate the resolution before commit. Define separately how contradictory task goals, ownership disputes, and code-semantic conflicts are decided.

Prerequisites: `GO-MSG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Encode edit intent, overlap notice, receipt comparison and reconciliation proposals as messages.
- [ ] Bind every negotiation to exact candidate revisions and a bounded conflict owner lease.

Acceptance evidence to produce:

- [ ] Two agents cannot negotiate forever without consuming and exhausting a recorded budget.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MSG-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P14, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MSG-06

**Implement bounded subscriptions and model wakeups.**

Status: **open**. Route: Custom revision envelope; standard transports.

C trace: `MSG-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Route changes by object, task, or contract dependency rather than broadcasting all conversations. Give progress coalescing, durable commands, and cancellation/control bounded policies and fairness; prevent blocking sends from holding transaction locks. Let deterministic runtime handlers process receipts, retries, and invalidations, invoking a model only when reasoning is needed. Measure context/token cost and handle delayed or missed notifications through authoritative revalidation.

Prerequisites: `GO-MSG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement subscriptions with cursors, coalescing and per-subscriber byte limits.
- [ ] Distinguish a dropped notification from authoritative state and offer resync snapshots.

Acceptance evidence to produce:

- [ ] A slow UI or model wakeup stream cannot block commits or lose the ability to resynchronize.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MSG-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P14, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MSG-07

**Generate Go message types and cross-language protocol validators.**

Status: **open**. Route: Custom revision envelope; standard transports.

C trace: `MSG-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define a versioned schema that can generate C payload types, encoders/decoders, validation code, and allowed protocol-transition tables. Keep portable wire representations independent of native pointers, padding, or compiler-owned objects. Link message contract changes into the AST/dependency index, define compatibility/migration rules, and reject unsupported protocol versions during actor handoff.

Prerequisites: `GO-MSG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Generate Go tagged types, C-compatible wire schemas and validators from one versioned definition.
- [ ] Separate transport encoding from canonical object hash encoding.

Acceptance evidence to produce:

- [ ] Golden fixtures reject duplicate fields, invalid tags and unsupported schema combinations.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MSG-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P14, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MSG-08

**Validate transports failures and coordination cost.**

Status: **open**. Route: Custom revision envelope; standard transports.

C trace: `MSG-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Run the same protocol fixtures over in-process/native IPC, browser worker, and VM bridges as each becomes available. Inject duplicate/lost/delayed/out-of-order deliveries, receiver crashes, slow consumers, revoked reply routes, stale object revisions, and cancellation races. Verify bounded memory, single accepted local transitions per operation, recoverable conflicts, and traceable outcomes; measure end-to-end useful throughput and model wakeups. Keep distributed cross-host transport as a later extension unless a concrete use case requires it.

Prerequisites: `GO-MSG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Test reconnects, duplicate/out-of-order events, backpressure and transport loss.
- [ ] Measure coordination bytes and durable writes per useful accepted edit.

Acceptance evidence to produce:

- [ ] Throughput reports include conflict/dedup overhead and no loss is hidden as a successful send.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MSG-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P14, P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

