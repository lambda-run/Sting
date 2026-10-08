# XFM-06 Bound contention and escalation.

Status: researched design proposal; implementation and acceptance remain open. Part of [XFM dossier](../04-transformations.md). [All tasks](../task-index.md).

## Original obligation

Define retry limits, ownership decisions, serialization and authorized goal-conflict escalation.

**Original acceptance:** A repeated conflict terminates in an inspectable decision rather than unbounded model spending or starvation.

## Separate research pass

Search query issued for this task: `On Optimistic Methods for Concurrency Control Kung Robinson paper 1981`.

Research basis: [P15 Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](../reading-ledger.md#p15); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Bound automatic reconciliation by a versioned budget and escalate to deterministic serialization or an authorized decision.

## Concrete mechanism

Track retries, useful changed assumptions, model cost, elapsed policy time, and conflicting scopes. After a configurable finite threshold, acquire an expiring scope lease for candidate preparation or enqueue serialized proposals; leases do not bypass receipt checks. If intents themselves conflict, produce a decision request with concrete alternatives. Keep waiting age so newer work cannot repeatedly starve the same proposal. No universal numeric threshold is chosen without workload evidence.

## Failure fixtures and acceptance work

Force two agents to alternate renames and invalidate one another. The run reaches a recorded accepted, rejected, deferred, or decision-required outcome within policy ceilings. Test expired leases and resolver crashes; ownership release must allow queued work to proceed.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

