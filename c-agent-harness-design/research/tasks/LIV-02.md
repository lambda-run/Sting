# LIV-02 Specify admission and acquisition rules.

Status: researched design proposal; implementation and acceptance remain open. Part of [LIV dossier](../06-progress-resources.md). [All tasks](../task-index.md).

## Original obligation

Define resource order, reservations or rollback for multi-resource operations.

**Original acceptance:** A task cannot hold scarce resources indefinitely while waiting for a model or a full mailbox.

## Separate research pass

Search query issued for this task: `Dijkstra EWD108 banker algorithm allocation resources deadlock`.

Research basis: [P15 Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](../reading-ledger.md#p15); [P16 Resource Containers: A New Facility for Resource Management in Server Systems](../reading-ledger.md#p16). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Use phase-specific resource reservations and forbid blocking hold-and-wait across uncontrolled operations.

## Concrete mechanism

Before launching a bounded phase, atomically reserve its declared vector or enqueue without acquiring scarce execution resources. Release worker and transaction ownership before waiting for a model, remote tool, or mailbox capacity. A phase whose dynamic demand grows beyond its reservation checkpoints/requeues or fails cleanly; it cannot hoard partial resources indefinitely. Small internal lock acquisitions follow a documented order, while the commit lane never invokes arbitrary callbacks.

## Failure fixtures and acceptance work

Test requests needing two resource types in opposite apparent order and a worker whose output exceeds its budget. Verify rollback of partial admission, preserved continuation, and eventual visible failure or execution. Fairness assumes admitted phases finish or can be fenced; uninterruptible host failures remain outside a bounded latency guarantee.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

