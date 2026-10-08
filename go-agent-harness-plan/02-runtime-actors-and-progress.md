# Actors, message passing and system progress in Go

## Durable actor model

An actor is a durable identity plus an explicit frame schema. A goroutine is an execution resource. They are not interchangeable. Persist `ActorID`, frame schema/version, program counter or continuation tag, immutable local values, pending operation references, subscriptions, attempt revision and owner generation. Do not persist goroutine stacks, closures, mutexes, contexts, sockets or channels.

A turn takes a frame and one validated inbox event and produces a new frame, outgoing message intents, query/effect requests and a resource delta. Keep the transition deterministic where practical. Inject clock, random choices and external responses as logged inputs. Commit the turn atomically before acknowledging inbox consumption. Persisting only the frame but not its outbox loses messages; sending first can duplicate effects after restart.

## Scheduling choice

Prototype a custom bounded turn scheduler alongside Protoactor and Ergo adapters [G33–G35]. Compare actual durable-turn integration, byte limits and stop behavior. Framework adoption is conditional on preserving these contracts; do not fork a large actor runtime merely to rename its types.

Use runnable actor IDs in a bounded queue and a bounded pool of turn workers. Actors waiting for model calls or compiler results consume durable state and reservations, not necessarily a parked goroutine each. A goroutine per active actor remains a benchmark alternative. Measure stacks, scheduler latency and retained inputs before choosing.

Only one turn owns an actor's mutable in-memory frame at a time. Concurrent producers submit immutable envelopes. The mailbox limit includes bytes, messages, age and durable backlog. Bound payloads before decoding. Store large attachments as artifact references with verified length and charge their retained bytes separately.

## Shared message and conflict protocol

Use one envelope family for delegation, query completion, proposal overlap, rebase request, conflict evidence, human steering and cancellation. Distinguish transport message ID from logical operation ID, correlation ID, causation edge and revision. A redelivered envelope is not a new proposal.

Conflict exchange is a protocol: proposal announced → overlap suspected → receipts compared → compatible/rebase-required/reconciliation-required → candidate validated → published/rejected/superseded. Suspected overlap does not freeze the world. A private actor may continue speculation within a budget while publication waits.

Subagent lifecycle: requested → admitted → running → result proposed → accepted/rejected/cancelled. A parent completion cannot imply child effects have settled. Child results state their source snapshot and goals/evidence; the parent decides reuse against its current plan revision. Waiting for a child while holding the only compiler/database slot must be prohibited.

## Global resource protocol

Maintain an admission vector: runnable turns, retained bytes, durable mailbox bytes, query slots, compiler workers, database connections, snapshot pins, process/VM slots, model concurrency and spend reservation. Each reservation has owner generation, expiry/renewal policy and reclaim action.

Prefer acquire-all admission for composite operations. Where staged acquisition is necessary, define an order and a release/retry rule. Never hold a database transaction while waiting for a model, compiler, VM boot or network response. Never block control events behind a full user mailbox.

Reserve independent capacity for cancellation, lease expiry, effect settlement, checkpoint abort and recovery. Reservation does not mean those actions cannot fail; it means ordinary work cannot consume their entire queue and memory allowance. On severe pressure, stop admitting work, cancel speculative attempts, release disposable caches and preserve settlement/control processing.

Build a wait-for graph with resource ownership edges and dependency edges. Detect cycles and choose a documented victim by priority, sunk external effects and restart cost. The victim releases reservations before retry. Fairness is measured across tenants/attempts in resource units, not raw message counts.

## Cancellation and bounded reconciliation

Cancellation has separate requested, authority-revoked, dispatch-stopped, descendants-stopped and settled states. Go cancellation is cooperative; unresponsive native or Go code requires a killable worker boundary. A late result is archived under its operation and may be considered by an explicit reuse decision, but cannot advance the cancelled or superseded attempt.

Give conflicts a retry budget, accumulated work budget and escalation deadline. Escalation may serialize publication for a scope, elect a reconciliation owner, narrow a proposal, or request a human decision. Restarts consume the same budget; an actor cannot evade it by spawning children.

## Acceptance evidence

Run a saturation fixture in which every ordinary resource is occupied, then revoke a grant and cancel a subtree. Control and settlement must still progress. Run two actors that each observe an absent export, then create it; only a receipt-valid candidate may publish. Restart after the turn commit but before outbox send and demonstrate deduplicated logical delivery. Report bounds and assumptions rather than claiming universal deadlock freedom.

Theory carried forward: [liveness dossier](../c-agent-harness-design/research/06-progress-resources.md), and papers P15/P16/P21/P22/P26 in the [reading ledger](../c-agent-harness-design/research/reading-ledger.md). Go-specific inputs: [G03, G33–G35, G55, G57, G58](research/package-catalog.md).

## Deeper implementation work

The [revision-2 dossier](implementation/09-actor-admission.md) specifies API-level integration, state transitions, failure fixtures and additional open tasks for this area. Its current source observations qualify the proposed adapter; they do not constitute implemented behavior.
