# IDN-01 Specify identity domains.

Status: researched design proposal; implementation and acceptance remain open. Part of [IDN dossier](../03-identity-correspondence.md). [All tasks](../task-index.md).

## Original obligation

Separate logical objects, occurrences, symbols, revisions, heads, attempts, providers and evidence; define typed encoding domains.

**Original acceptance:** Identical copied declarations remain distinguishable and head rewinds cannot hide generation changes.

## Separate research pass

Search query issued for this task: `Incremental Computation with Names Nominal Adapton paper Hammer 2015`.

Research basis: [P09 Incremental Computation with Names](../reading-ledger.md#p09); [P18 CETS: Compiler-Enforced Temporal Safety for C](../reading-ledger.md#p18); [P20 Venti: A New Approach to Archival Storage](../reading-ledger.md#p20). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Use disjoint typed identity domains for logical entities, occurrences, representations, content, revisions, heads, attempts, and evidence. Byte equality never implies entity equality.

## Concrete mechanism

Allocate opaque logical IDs independently of source offsets and content digests. A representation ID binds a logical/occurrence endpoint to a snapshot and interpretation. A head has an independent monotonically advancing generation. Domain-tag every serialized identifier and reject mismatches at API boundaries. Symbols may have declarations in several occurrences; source copies create fresh occurrence and usually entity IDs while sharing immutable byte storage.

## Failure fixtures and acceptance work

Copy an identical declaration twice, rewind a head, and recycle a process-local slot. All three cases remain distinguishable. Reject using an occurrence ID where a symbol ID is required. Document which IDs are stable by construction and which are only matching candidates.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

