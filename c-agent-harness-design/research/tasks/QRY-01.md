# QRY-01 Specify query identities and result states.

Status: researched design proposal; implementation and acceptance remain open. Part of [QRY dossier](../02-semantic-queries.md). [All tasks](../task-index.md).

## Original obligation

Define versioned typed operations, parameters, snapshot/configuration/provider keys and complete/partial/unknown/error/cancelled states.

**Original acceptance:** An unfinished index cannot produce a complete false or empty-result assertion.

## Separate research pass

Search query issued for this task: `Build Systems a la Carte 2018 paper verifying traces dependencies`.

Research basis: [P05 Adapton: Composable, Demand-Driven Incremental Computation](../reading-ledger.md#p05); [P06 Build Systems à la Carte](../reading-ledger.md#p06); [P08 Differential Dataflow](../reading-ledger.md#p08). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Use a semantic query key and an execution key separately. Neither a running job nor a partial index is a boolean false.

## Concrete mechanism

The semantic key includes operation-definition digest, typed parameters, interpretation, and visibility scope; the execution key additionally binds a snapshot and provider incarnation. Results pair a value with state: computing, complete, incomplete, unknown, failed, or cancelled. Completeness declares indexed scope and frontier. Unknown is a completed inability to establish the fact; incomplete can include useful partial results. Pagination does not upgrade completeness.

## Failure fixtures and acceptance work

Test empty results with missing modules, inaccessible files, unresolved dynamic imports, and unsupported language constructs. A no-callers claim requires complete coverage of its declared scope; consumers reject a negative fact inferred merely from zero returned nodes.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

