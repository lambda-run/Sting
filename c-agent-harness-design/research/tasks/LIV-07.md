# LIV-07 Explore combined saturation scenarios.

Status: researched design proposal; implementation and acceptance remain open. Part of [LIV dossier](../06-progress-resources.md). [All tasks](../task-index.md).

## Original obligation

Inject full queues, exhausted workers, disk pressure and cancellation at controlled schedule points.

**Original acceptance:** The system reaches an allowed progress, failure or recovery state without unexplained deadlock.

## Separate research pass

Search query issued for this task: `CHESS systematic stress testing concurrent software 2008 paper`.

Research basis: [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22); [P27 Finding and Reproducing Heisenbugs in Concurrent Programs](../reading-ledger.md#p27); [P28 FoundationDB: A Distributed Unbundled Transactional Key Value Store](../reading-ledger.md#p28). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Exercise combined saturation using deterministic events and explicit allowed outcomes, not isolated component stress tests alone.

## Concrete mechanism

Fixtures combine full data queues, unavailable commit tickets, long-lived snapshot pins, compiler death, disk-full writes, and human stop. The oracle distinguishes temporary blocking with an enabled recovery transition from a deadlock. After injected failures cease, fair execution must either complete admitted finite work or produce a recorded failure/reconciliation state. Track resource conservation and control reserve availability after every transition.

## Failure fixtures and acceptance work

Enumerate small resource capacities and wait dependencies, then replay selected schedules against the eventual host adapter. Include cycles through shared query jobs and GC. State the fairness and recovery assumptions in the report; a bounded state search cannot prove arbitrary production workloads are starvation-free.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

