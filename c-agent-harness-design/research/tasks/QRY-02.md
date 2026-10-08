# QRY-02 Capture dynamic dependency receipts.

Status: researched design proposal; implementation and acceptance remain open. Part of [QRY dossier](../02-semantic-queries.md). [All tasks](../task-index.md).

## Original obligation

Record source, field, configuration, generated-artifact and subquery reads from trusted execution paths.

**Original acceptance:** Results and full dependency sets publish together; interrupted analysis cannot publish a prefix receipt.

## Separate research pass

Search query issued for this task: `Adapton composable demand driven incremental computation PLDI 2014 paper`.

Research basis: [P05 Adapton: Composable, Demand-Driven Incremental Computation](../reading-ledger.md#p05); [P06 Build Systems à la Carte](../reading-ledger.md#p06); [P14 Provenance Semirings](../reading-ledger.md#p14). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Capture dependencies through trusted provider reads, with value and full receipt published together. Self-reported reads from an agent are insufficient.

## Concrete mechanism

Give workers immutable snapshot ports whose read, enumerate, configuration, generated-input, and subquery operations append dependencies to a private trace. Seal the trace only on successful query completion. Store ordered dynamic dependency observations where evaluation order affects which reads occur. A crashed worker's partial trace is diagnostic only. An uninstrumented compiler must conservatively declare its entire input closure, environment, and filesystem view.

## Failure fixtures and acceptance work

Kill the worker after discovering one of two dependencies. No reusable complete result appears. Alter an include-search path or generated header that never appeared as a syntax node; reuse must fail. Compare incremental output with a fresh evaluation under the same deterministic provider.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

