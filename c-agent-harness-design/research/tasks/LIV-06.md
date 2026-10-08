# LIV-06 Bound restart and conflict loops.

Status: researched design proposal; implementation and acceptance remain open. Part of [LIV dossier](../06-progress-resources.md). [All tasks](../task-index.md).

## Original obligation

Set supervision, retry, reconciliation and speculative-branch ceilings with inspectable escalation.

**Original acceptance:** Crash loops and repeated conflicts stop consuming resources after policy limits.

## Separate research pass

Search query issued for this task: `SEDA overload control admission resource controllers paper`.

Research basis: [P13 SHOP2: An HTN Planning System](../reading-ledger.md#p13); [P15 Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](../reading-ledger.md#p15); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Put finite ceilings on restart, retry, reconciliation, and speculative branching, scoped to a stable goal lineage.

## Concrete mechanism

Version policy fields for maximum attempts, cumulative cost, repeated identical failure signatures, elapsed active time, and escalation authority. A restart inherits counters; renaming an actor or replanning does not reset them. Distinguish transient host failures from conflicting goals and invalid contracts. Exhaustion produces a durable blocked/failed/decision-required state with evidence and viable recovery options.

## Failure fixtures and acceptance work

Use a worker that always crashes, two conflicting agents, and a provider that remains ambiguous. Each loop reaches its configured terminal or escalation state. A human-authorized reset is a revisioned decision with a new budget, not an implicit unlimited retry.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

