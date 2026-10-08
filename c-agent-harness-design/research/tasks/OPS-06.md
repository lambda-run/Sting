# OPS-06 Fence late replies and restored operations.

Status: researched design proposal; implementation and acceptance remain open. Part of [OPS dossier](../08-operation-lifecycles.md). [All tasks](../task-index.md).

## Original obligation

Validate actor/task generations and reattach resources only under current authority.

**Original acceptance:** A stale reply is retained as evidence but cannot advance a replacement attempt.

## Separate research pass

Search query issued for this task: `Sagas Garcia Molina Salem 1987 paper compensating transactions`.

Research basis: [P18 CETS: Compiler-Enforced Temporal Safety for C](../reading-ledger.md#p18); [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Route late replies to their original durable operation and check actor/attempt fences before delivering actionable completion.

## Concrete mechanism

Envelope identity includes operation, actor incarnation, attempt revision, request digest, and worker/provider correlation. A stale reply can settle an external effect or add historical evidence but cannot advance a replacement attempt or claim its budget. Restore reattaches only resources whose actual host/provider state and current authority are verified; process IDs and socket numbers from a checkpoint are never blindly reused.

## Failure fixtures and acceptance work

Cancel attempt A, create B in the same actor slot, then deliver A's success. B remains unchanged while A's effect ledger updates. Restore an uncertain operation without its original process and require reconciliation. Test duplicates before and after outcome-record retention expiry.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

