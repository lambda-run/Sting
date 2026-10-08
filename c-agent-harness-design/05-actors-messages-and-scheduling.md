# Actors Messages and Scheduling

Status: proposed actor and protocol contract. ACT and MSG remain the baseline workstreams; LIV and OPS in the additional backlog deepen progress and operation semantics.

## Actor frame

An actor is an explicit resumable computation with owned state. Its durable frame identifies actor and incarnation, parent and supervision relationship, executing code and frame schema, continuation state, task attempt, plan snapshot, input manifest, mailbox position, pending operation references, capability references and budget accounts.

Pointers, thread stacks, raw file descriptors and provider handles are not durable frame state. Durable references must be resolvable after restart under current authority. Large contexts and artifacts should be referenced through immutable objects rather than duplicated into every frame.

Define transitions among runnable, waiting, cancelling, stopped, failed and completed states, plus any proposal-specific states. A child result or tool callback makes an actor runnable only if the operation and incarnation still match. Restarting an actor does not make old completions valid for the new frame.

## Mailboxes and scheduler

Mailboxes are bounded by both count and bytes. State the overflow behavior for commands, replies, progress, invalidations and control traffic. Progress may be coalesced; a durable accepted command cannot be silently discarded under the same rule. Reserve capacity or a separate bounded path for cancellation, failure notifications and resource release.

Use an event-driven scheduler with explicit yield points and work budgets. Compiler indexing, database waits, model inference and subprocess I/O execute through bounded workers or host operations. Fairness should account for work cost and long-running actors, not only round-robin message counts. Measure tail latency and starvation under saturation.

## Proposed message envelope

| Field group | Purpose |
| --- | --- |
| Identity | Message ID, request ID, protocol instance and operation ID |
| Routing | Authenticated sender and incarnation, recipient, reply destination |
| Causality | Parent event, correlation, observed snapshot and relevant revision references |
| Interpretation | Message class, payload schema, protocol version and provider context where needed |
| Authority | Scoped grant reference validated by the receiving authority |
| Lifetime | Deadline, cancellation relation, expiry and deduplication policy |
| Payload | Typed data or bounded immutable artifact references |

Declare query, command, event and reply semantics separately. Acknowledged receipt, durable acceptance, execution, settlement and observation are different milestones. The protocol should make those states inspectable rather than using a single ambiguous “done” message.

## Delivery and durable processing

For local durable messages, commit inbox receipt, state transition and outgoing messages within the selected state-store transaction boundary. Outbox delivery can retry. Receivers deduplicate using durable operation identities for a specified retention horizon. The horizon and behavior after it expires must be explicit.

This yields controlled local transition semantics; it does not guarantee exactly-once external behavior. An HTTP request, email-like action, subprocess side effect or model request may succeed before its acknowledgement is recorded. Such operations use the effect journal and reconciliation rules.

Per-sender ordering and a central commit order may be sufficient initially. Do not invent a global total ordering across all actors and external systems. Causal links explain dependencies without requiring every unrelated event to block on a shared sequencer.

## Delegation and joins

A delegation references an exact task revision, accepted input snapshot, scope, budget, deadline and return contract. The parent records which child attempts can satisfy a join. A late result from a superseded task is retained as evidence but cannot complete a replacement task automatically.

Parent cancellation propagates through child actors and pending operations with explicit settlement states. Cancellation racing with a committed result must report whether the result was accepted before cancellation, rejected as stale, or still has an external effect requiring reconciliation. Timeout is an observation about waiting, not proof that execution never happened.

## Conflict coordination

Use the same envelope and operation identities for edit intent, invalidation, conflict reports, reconciliation requests and publication outcomes. Conflict objects identify the competing intents, common base, candidate revisions, stale assumptions, affected contracts and required checks.

Notifications are advisory latency improvements. Commit-time validation remains authoritative even if an invalidation is delayed or lost. Do not hold database locks or scarce worker slots while waiting for a model or sending to a full mailbox. Escalate repeated contention through bounded retries, designated ownership, serialization or an authorized operator decision.

## System-wide liveness

Construct a resource and wait model covering mailbox credits, worker slots, database transactions, snapshot pins, artifact storage, model budgets and commit lanes. Define acquisition order or rollback rules where cycles are possible. Distinguish waiting for useful work from deadlock, starvation and budget exhaustion.

Reserve enough capacity for draining, cancellation, checkpointing and recovery. A fully saturated compiler pool must not prevent the cancellation that releases its jobs. A history collector must not wait indefinitely for reader pins whose actors have died. Supervision needs bounded restart policies to prevent crash loops from consuming the system.

Same-process C actors share a memory-failure domain. Logical ownership and scheduling rules improve correctness but cannot contain an arbitrary memory overwrite. Stronger isolation comes from the placement policy described in the security document.

Related: [tool lifecycles](15-model-and-tool-lifecycles.md), [context](11-context-memory-and-trust.md), [storage](06-storage-turso-and-git.md), [validation](21-validation-benchmarks-and-demos.md).
