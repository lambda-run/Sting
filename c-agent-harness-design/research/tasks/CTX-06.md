# CTX-06 Handle invalidation during invocation.

Status: researched design proposal; implementation and acceptance remain open. Part of [CTX dossier](../01-context-assembly.md). [All tasks](../task-index.md).

## Original obligation

Record immutable input context while dependencies advance; define result eligibility and follow-up reassembly.

**Original acceptance:** A changed API or task criterion invalidates the affected result/context without rewriting the original manifest.

## Separate research pass

Search query issued for this task: `Adapton composable demand driven incremental computation paper invalidation`.

Research basis: [P05 Adapton: Composable, Demand-Driven Incremental Computation](../reading-ledger.md#p05); [P06 Build Systems à la Carte](../reading-ledger.md#p06); [P07 Serializable Snapshot Isolation in PostgreSQL](../reading-ledger.md#p07). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Keep the invocation immutable while tracking a separate eligibility record. Dependency change invalidates affected claims and publication eligibility, not the historical request.

## Concrete mechanism

A watcher maps receipt dependencies to in-flight invocations. Classify updates as irrelevant, requiring revalidation, authority-withdrawing, or goal-superseding. Stop expensive work when useful, but fence commit immediately when required. A completed result can be retained as evidence and proposed for adoption by a new attempt only with a new receipt and exact reuse rationale. A unchanged output value under changed inputs still needs renewed provenance.

## Failure fixtures and acceptance work

Change an exported API during a model call, then deliver its result after cancellation and replanning. The old manifest remains inspectable; the old attempt cannot publish. Test that independent documentation changes need not cancel an unrelated query when its receipt proves independence.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

