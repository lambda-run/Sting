# LIV-01 Build the resource and wait model.

Status: researched design proposal; implementation and acceptance remain open. Part of [LIV dossier](../06-progress-resources.md). [All tasks](../task-index.md).

## Original obligation

Inventory mailbox credits, workers, transactions, pins, storage, commit lanes and model budgets.

**Original acceptance:** A reviewable wait graph identifies possible cycles and release ownership.

## Separate research pass

Search query issued for this task: `Coffman Elphick Shoshani System Deadlocks 1971 paper`.

Research basis: [P15 Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](../reading-ledger.md#p15); [P16 Resource Containers: A New Facility for Resource Management in Server Systems](../reading-ledger.md#p16); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Model all scarce resources and waits under one operation ownership graph, including resources outside actor mailboxes.

## Concrete mechanism

Inventory execution slots, compiler processes, DB transactions, commit queue tickets, mailbox byte credits, snapshot retained bytes, object-store space, provider quotas, network connections, and control capacity. Every reservation records operation, incarnation, budget principal, release event, and waiting dependencies. Separate active CPU work from a suspended attempt waiting on a model. Long-lived pins count retained physical bytes, not just pin count.

## Failure fixtures and acceptance work

Construct a wait graph for a parser that needs storage while a commit waits for its output and GC waits for its pin. The design must either prohibit that cycle or identify a bounded cancellation/release transition. Export explanations of blocked admission without requiring the blocked workers.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

