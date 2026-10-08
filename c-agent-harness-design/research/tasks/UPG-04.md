# UPG-04 Preserve migrations and historical decoders.

Status: researched design proposal; implementation and acceptance remain open. Part of [UPG dossier](../09-upgrades-restore.md). [All tasks](../task-index.md).

## Original obligation

Retain original state, conversion identity, lineage mappings and rollback limitations.

**Original acceptance:** Historical evidence remains interpretable or is explicitly marked unavailable under a documented retention decision.

## Separate research pass

Search query issued for this task: `Online Asynchronous Schema Change F1 database 2013 paper`.

Research basis: [P09 Incremental Computation with Names](../reading-ledger.md#p09); [P23 Kitsune: Efficient, General-purpose Dynamic Software Updating for C](../reading-ledger.md#p23); [P24 Online, Asynchronous Schema Change in F1](../reading-ledger.md#p24). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Keep migration code and source state as immutable evidence, with explicit historical reader and rollback policies.

## Concrete mechanism

A migration record names source/target schema, code digest, input closure, output root, correspondence report, validation evidence, and reversibility class. Pure conversions run in isolation with bounded resources; nondeterministic observations are recorded. Preserve old bytes and qualified decoders for promised retention periods. Security revocation may prevent executing an old decoder; archival bytes can remain available without claiming executable historical semantics.

## Failure fixtures and acceptance work

Migrate a frame and AST schema that split one field into two, then inspect an old task and pending edit. Verify no in-place reinterpretation. Attempt rollback after a new-only write and require a qualified reverse migration or explicit refusal. Decoder retention is included in backup closure.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

