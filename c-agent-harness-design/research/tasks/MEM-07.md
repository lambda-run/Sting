# MEM-07 Validate memory failure behavior.

Status: researched design proposal; implementation and acceptance remain open. Part of [MEM dossier](../07-c-ownership-storage.md). [All tasks](../task-index.md).

## Original obligation

Exercise OOM, malformed lengths, cleanup failure, worker death and leak detection.

**Original acceptance:** Failure preserves the configured recovery path and produces complete resource accounting.

## Separate research pass

Search query issued for this task: `SoftBound highly compatible complete spatial memory safety C 2009 paper`.

Research basis: [P18 CETS: Compiler-Enforced Temporal Safety for C](../reading-ledger.md#p18); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22); [P29 All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](../reading-ledger.md#p29). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Design allocation failure as a normal operation outcome, with a small pre-reserved path for recording failure and releasing ownership.

## Concrete mechanism

Use checked size arithmetic, bounded decode depth, allocation quotas, and staged construction whose partially initialized members have one cleanup owner. A failed result allocation cannot lose the operation's terminal state; use reserved compact status records. Cleanup failures are recorded and retried under bounded supervisor policy. Candidate corruption cannot modify the active snapshot, and malformed worker output is decoded outside the trusted state mutation path.

## Failure fixtures and acceptance work

Fail each allocation position in representative parse/query/commit/restore flows. Inject oversized lengths, integer wrap, malformed tags, and worker exit during transfer. Verify no leaked pins, double frees, stale callbacks, or publication of partial objects. Recovery under complete physical memory exhaustion remains host-dependent and must be reported.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

