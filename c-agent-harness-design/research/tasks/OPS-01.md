# OPS-01 Specify operation state machines.

Status: researched design proposal; implementation and acceptance remain open. Part of [OPS dossier](../08-operation-lifecycles.md). [All tasks](../task-index.md).

## Original obligation

Separate receipt, acceptance, dispatch, progress, settlement, cancellation and uncertainty.

**Original acceptance:** Each state has allowed transitions, durable fields and owner/incarnation rules.

## Separate research pass

Search query issued for this task: `Implementing Remote Procedure Calls Birrell Nelson 1984 paper call failures`.

Research basis: [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Separate operation control state, attempt eligibility, effect state, and result availability. A single done/cancelled flag cannot encode the required outcomes.

## Concrete mechanism

Control states cover created, admitted, dispatch-intent-recorded, dispatched, streaming, terminal, and reconciliation-required. Effect states cover none, possible, known-applied, known-not-applied, compensated, and unknown; billing has its own observation. Each transition records operation ID, request digest, owner/incarnation, timestamps as observations, authority decision, and external correlation. Only declared transitions update goal progress.

## Failure fixtures and acceptance work

Enumerate timeout before send, timeout after send, provider success before acknowledgement, user stop during streaming, and duplicate completion. The resulting state retains uncertainty where facts are unavailable. A terminal local task may still own reconciliation obligations; it is not necessarily effect-settled.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

