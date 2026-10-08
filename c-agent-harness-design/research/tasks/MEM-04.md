# MEM-04 Select concurrency and reclamation mechanisms.

Status: researched design proposal; implementation and acceptance remain open. Part of [MEM dossier](../07-c-ownership-storage.md). [All tasks](../task-index.md).

## Original obligation

Choose ownership/thread publication and reference/epoch mechanisms per class with a coherent lifetime argument.

**Original acceptance:** Cancellation/completion and reader/collector races pass stress and relevant sanitizer fixtures.

## Separate research pass

Search query issued for this task: `Hazard Pointers Safe Memory Reclamation Lock Free Objects Michael 2004 paper`.

Research basis: [P17 Hazard Pointers: Safe Memory Reclamation for Lock-Free Objects](../reading-ledger.md#p17); [P18 CETS: Compiler-Enforced Temporal Safety for C](../reading-ledger.md#p18). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Begin with single-owner mutation and retained immutable snapshots; choose reclamation per object class instead of one global mechanism.

## Concrete mechanism

Actor-local arenas die with the actor incarnation after outstanding owned operations settle or transfer. Snapshot roots have explicit retains; immutable chunk ownership follows an acyclic physical storage graph, while semantic cycles are stored as IDs and collected by root tracing. Shared mutable registries use short locks initially. If a lock-free structure becomes necessary, specify hazard/epoch publication, memory orders, retired-node bounds, and stalled-reader behavior separately.

## Failure fixtures and acceptance work

Race snapshot acquisition with release, cancellation with completion, and worker death with result transfer. Run address/undefined/thread sanitizers where supported and account for platform gaps. A reference count on a raw pointer is insufficient unless obtaining that reference is itself synchronized against freeing.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

