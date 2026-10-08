# LIV-04 Implement fair work accounting.

Status: researched design proposal; implementation and acceptance remain open. Part of [LIV dossier](../06-progress-resources.md). [All tasks](../task-index.md).

## Original obligation

Budget expensive parsing/indexing and actor execution by useful work cost, with explicit yield points.

**Original acceptance:** Load tests report bounded starvation and tail latency across short and long jobs.

## Separate research pass

Search query issued for this task: `Dominant Resource Fairness Fair Allocation Multiple Resource Types NSDI 2011 paper`.

Research basis: [P15 Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](../reading-ledger.md#p15); [P16 Resource Containers: A New Facility for Resource Management in Server Systems](../reading-ledger.md#p16); [P30 Scientific Benchmarking of Parallel Computing Systems: Twelve Ways to Tell the Masses When Reporting Performance Results](../reading-ledger.md#p30). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Schedule by resource principal and measured work, with bounded cooperative slices or isolated killable workers for opaque calls.

## Concrete mechanism

Charge parser bytes/nodes, query iterations, actor steps, CPU time, retained bytes, and provider usage to their originating goal lineage. A weighted fairness policy and aging govern ready jobs; admission remains capacity-aware. Providers declare yield or cancellation boundaries. Opaque compilers run in supervised processes rather than blocking the coordinator. Distinguish queue delay, execution time, blocked time, and reconciliation overhead in metrics.

## Failure fixtures and acceptance work

Mix many tiny jobs with long parses and repeated model calls. Report per-class tail latency, starvation duration, throughput, and cancellation responsiveness across load levels. DRF-inspired accounting is not itself a hard response-time proof; bound claims by phase duration, reservations, and scheduler assumptions.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

