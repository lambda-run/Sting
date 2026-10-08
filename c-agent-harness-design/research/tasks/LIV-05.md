# LIV-05 Reclaim abandoned ownership.

Status: researched design proposal; implementation and acceptance remain open. Part of [LIV dossier](../06-progress-resources.md). [All tasks](../task-index.md).

## Original obligation

Tie resources to operation and incarnation; reconcile worker death, actor restart and expired preparation.

**Original acceptance:** Dead workers release pins and slots exactly once without invalidating live shared users.

## Separate research pass

Search query issued for this task: `Resource Containers new facility resource management server systems Banga Druschel Mogul 1999 paper`.

Research basis: [P18 CETS: Compiler-Enforced Temporal Safety for C](../reading-ledger.md#p18); [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Attach each resource lease to an operation and incarnation, and reclaim through a single idempotent ownership transition.

## Concrete mechanism

Worker death fences its generation before reclaiming externally visible slots. The supervisor detaches subscriptions, resolves shared-job ownership, releases pins and reservations, and records cleanup progress. A lease timeout is evidence of liveness loss, not proof a remote effect never occurred. Shared resources have explicit owner sets; reclaiming one dead waiter must not free another's snapshot. Durable resources need restart reconciliation, not a process-local destructor alone.

## Failure fixtures and acceptance work

Deliver duplicate death notifications, a late completion, and cancellation concurrently. Resource totals change once. Test that an expired worker cannot publish after a slot is reused, and that an old remote call remains in the effect ledger even after all local memory is released.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

