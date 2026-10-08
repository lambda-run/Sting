# LIV-03 Reserve control and recovery capacity.

Status: researched design proposal; implementation and acceptance remain open. Part of [LIV dossier](../06-progress-resources.md). [All tasks](../task-index.md).

## Original obligation

Ensure cancellation, cleanup, failure notification, checkpointing and recovery remain schedulable.

**Original acceptance:** Saturated ordinary work cannot prevent the operations needed to drain or stop it.

## Separate research pass

Search query issued for this task: `SEDA architecture well conditioned scalable internet services Welsh Culler Brewer 2001 paper`.

Research basis: [P16 Resource Containers: A New Facility for Resource Management in Server Systems](../reading-ledger.md#p16); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22); [P28 FoundationDB: A Distributed Unbundled Transactional Key Value Store](../reading-ledger.md#p28). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Reserve memory, queue credits, execution, and storage headroom for control and cleanup, with an independent supervisor path.

## Concrete mechanism

Ordinary work cannot consume the control reserve. Cancellation intent and worker-death notifications use compact bounded records with coalescing keyed by operation. Cleanup can release resources without allocating proportional to queued data. Checkpoint and emergency logging have reserved scratch capacity and explicit disk-full degradation; if durability is impossible, fence new external effects and report the limitation through the independent control channel.

## Failure fixtures and acceptance work

Fill ordinary mailboxes, saturate compiler slots, exhaust ordinary heap quota, and simulate disk pressure. A supervisor can still fence new work and initiate cleanup. Measure control completion under the declared host assumptions; do not claim recovery from total host failure using only an in-process queue.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

