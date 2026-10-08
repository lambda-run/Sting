# MEM-01 Specify ownership by API and object class.

Status: researched design proposal; implementation and acceptance remain open. Part of [MEM dossier](../07-c-ownership-storage.md). [All tasks](../task-index.md).

## Original obligation

Document copied, borrowed, transferred, shared and durable values, callback context and yield restrictions.

**Original acceptance:** Every asynchronous interface has an explicit lifetime and cleanup contract.

## Separate research pass

Search query issued for this task: `Cyclone region based memory management Grossman Morrisett 2002 paper`.

Research basis: [P17 Hazard Pointers: Safe Memory Reclamation for Lock-Free Objects](../reading-ledger.md#p17); [P18 CETS: Compiler-Enforced Temporal Safety for C](../reading-ledger.md#p18); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Assign ownership at every API boundary and forbid borrowed views from surviving a yield, callback return, or snapshot release.

## Concrete mechanism

Use owner-thread mutable objects, immutable retained snapshots, copied small messages, transferred buffers, and opaque durable references as separate classes. Each asynchronous call documents who owns request memory after acceptance, who releases callback context on each terminal path, which executor delivers completion, and whether cancellation suppresses delivery or delivers a cancellation result. Prefer exactly one terminal completion plus an idempotent release API over ambiguous mixed conventions.

## Failure fixtures and acceptance work

Review every asynchronous signature against a lifecycle table. Inject rejection before enqueue, cancellation after enqueue, completion during cancellation, and actor destruction before callback. Resource release remains correct on every path; raw borrowed pointers cannot be stored in durable frames or cross-worker messages.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

