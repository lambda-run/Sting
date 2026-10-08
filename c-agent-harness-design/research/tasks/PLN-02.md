# PLN-02 Define alternatives branches and joins.

Status: researched design proposal; implementation and acceptance remain open. Part of [PLN dossier](../05-executable-planning.md). [All tasks](../task-index.md).

## Original obligation

Represent all-of/any-of semantics, conditions, speculation and recovery branches tied to observations.

**Original acceptance:** A plan executes valid branches and preserves evidence from rejected or failed alternatives.

## Separate research pass

Search query issued for this task: `UCPOP sound complete partial order planner ADL Penberthy Weld paper`.

Research basis: [P13 SHOP2: An HTN Planning System](../reading-ledger.md#p13); [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Give branches and joins executable semantics with revision-bound observations. Speculative alternatives cannot independently publish competing external effects.

## Concrete mechanism

Define sequence, all-of, any-of, conditional, and recovery constructs. All-of requires every required branch's eligible evidence; any-of chooses one accepted outcome and fences losers. A condition with unknown/incomplete evidence blocks or follows an explicitly authorized uncertainty branch, never defaults to false. Speculative work is read-only or candidate-only until a selection decision grants publication. Losing branches with dispatched effects enter reconciliation before their obligations can disappear.

## Failure fixtures and acceptance work

Race two successful alternatives, a failed condition query, and a timeout after remote execution. Exactly one selection is durable, but all effects remain tracked. Recovery branches have their own budgets and cannot run forever through cyclic fallback edges.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

