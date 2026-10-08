# System-wide progress and resource admission

Research basis: P15–P16, P21–P22, P27–P28, and P30 in the [reading ledger](reading-ledger.md). Tasks: [LIV-01](tasks/LIV-01.md), [LIV-02](tasks/LIV-02.md), [LIV-03](tasks/LIV-03.md), [LIV-04](tasks/LIV-04.md), [LIV-05](tasks/LIV-05.md), [LIV-06](tasks/LIV-06.md), [LIV-07](tasks/LIV-07.md).

## One ownership and wait model

A resource principal is the goal/attempt budget lineage, not necessarily an actor, thread, process, container, or microVM. Parsing, storage, kernel work, model calls, and descendants can all serve one principal. Isolation boundaries and accounting boundaries are recorded separately.

```text
Reservation {
  reservation_id, operation_id, owner_incarnation, principal,
  resource_vector, phase, acquired_at_event,
  release_condition, expiration_policy, shared_owners
}
Wait {
  waiter_operation, required_resource_or_event,
  resources_held, cancellation_route, diagnostic_reason
}
```

Inventory worker slots, mailbox bytes, database transactions, commit tickets, pin-retained bytes, disk capacity, model quota/cost, provider concurrency, service ports, and control reserve. Every wait must be attributable without asking the blocked actor to explain itself.

## Acquisition protocol

Split work into phases with known admission requirements. Reserve a phase's resource vector atomically or wait without holding execution resources. Dynamic demand beyond the reservation causes checkpoint/requeue or explicit failure; it must not create unbounded hold-and-wait. Short locks follow one documented order. The commit coordinator never performs arbitrary callbacks or waits for worker output.

A suspended actor waiting for a model holds a durable continuation and charged history, but no compiler slot, DB transaction, or commit lane. Sending to a full mailbox either uses pre-reserved credit, returns backpressure, or persists a bounded outbox intent; it cannot block while holding resources needed by the receiver to drain that mailbox.

This does not imply every resource can be perfectly predicted. Opaque providers run with quotas in killable workers. Overruns become controlled failure or re-admission, with costs retained in the record.

## Control reserve and cleanup

Separate ordinary capacity from reserved control memory, event credits, execution, and storage headroom. Cancellation and death notifications are small idempotent records; redundant requests coalesce by operation. Cleanup frees owned resources without allocating proportional to the backlog. An independent supervisor can fence dispatch even if ordinary actor execution hangs.

Disk exhaustion needs a defined degradation: stop admitting writes, preserve enough metadata for settlement where the host permits it, and expose fail-closed status if durable control cannot be recorded. A checkpoint cannot be promised under complete loss of writable storage. Recovery guarantees name required surviving resources.

## Fairness and bounded escalation

Use weighted principal accounting with aging and capacity-aware admission. Measure actual useful work alongside resource consumption. Yield boundaries exist in parsers and incremental analyses; uncooperative foreign calls are isolated. Fair scheduling cannot make a nonterminating task finish, so claims require finite/interruptible phases.

Restart and conflict budgets attach to stable goal lineage. A new actor ID does not reset them. Exhaustion produces a durable failed, blocked, or decision-required state, with remaining effects and retained evidence. Scope leases for reconciliation expire and are fenced by generation.

## Progress argument and tests

The intended argument is conditional: admitted phases either finish or become interruptible; operations do not wait while holding resources required by their wait target; control can always run under ordinary saturation; abandoned ownership is reclaimed exactly once; and fair admission eventually considers a bounded waiting job. Violating assumptions yields visible failure rather than hidden deadlock.

Validate conservation after every transition: allocated plus available plus reserved equals capacity under each resource's accounting rule. Test cycles involving query workers, GC pins, commit queues, and output backpressure. After injected faults cease, require completion or an allowed recorded failure. Report starvation and tail latency empirically; neither a DRF-inspired policy nor bounded exploration alone establishes a production real-time guarantee.

