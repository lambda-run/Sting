# HUM-04 Resolve operator and commit races.

Status: researched design proposal; implementation and acceptance remain open. Part of [HUM dossier](../10-trust-human-control.md). [All tasks](../task-index.md).

## Original obligation

Specify outcomes when steering, revocation or stop competes with publication or external dispatch.

**Original acceptance:** Fixtures distinguish already committed effects from cancellable pending work without rewriting history.

## Separate research pass

Search query issued for this task: `Time of Check to Time of Use attacks defenses permission revocation paper`.

Research basis: [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Order steering against local publication and dispatch authorization, while treating remote completion as an independent fact.

## Concrete mechanism

If stop/revocation commits first, affected later publication and dispatch authorization fail. If publication commits first, stop reports the committed revision. If dispatch authorization precedes stop, the broker attempts cancellation where supported and records possible/known effects; stop cannot claim that nothing happened. Goal amendment invalidates acceptance against old criteria unless explicitly revalidated. Command receipts list in-flight operations and their uncertainty.

## Failure fixtures and acceptance work

Enumerate both orders around commit and dispatch, including crashes between intent persistence and network transmission. Verify exact human decision history and no post-stop local publication by a fenced attempt. The UI must distinguish command acceptance from complete process/effect settlement.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

