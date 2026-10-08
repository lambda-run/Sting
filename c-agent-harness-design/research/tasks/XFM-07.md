# XFM-07 Test publication races and authority changes.

Status: researched design proposal; implementation and acceptance remain open. Part of [XFM dossier](../04-transformations.md). [All tasks](../task-index.md).

## Original obligation

Recheck receipts, heads, policy and grants at the commit boundary; preserve idempotent operation outcomes.

**Original acceptance:** Late revocation, stale resolution and duplicate publish requests produce allowed durable outcomes.

## Separate research pass

Search query issued for this task: `Linearizability correctness condition concurrent objects Herlihy Wing 1990 paper`.

Research basis: [P07 Serializable Snapshot Isolation in PostgreSQL](../reading-ledger.md#p07); [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Recheck heads, receipts, fences, and authority in the same local publication transaction that stores the operation outcome.

## Concrete mechanism

A repeated operation ID returns the recorded outcome if the request digest matches; a conflicting payload under that ID is rejected. Revocation or supersession ordered before publication blocks it. If publication commits first, the later control command reports the already committed revision. A lost acknowledgement is resolved by outcome lookup, never by generating a new identity automatically. Prepared blobs remain harmless orphans until referenced.

## Failure fixtures and acceptance work

Explore cancellation before/after commit, two negative reads, stale reconciliation, actor restart, and duplicate publish delivery. Check I01/I03/I04/I05 under the declared atomic transaction abstraction. Host durability tests must separately qualify the database/object-store boundary; model success alone does not do so.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

