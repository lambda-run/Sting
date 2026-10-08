# IDN-06 Implement provider and schema lineage migration.

Status: researched design proposal; implementation and acceptance remain open. Part of [IDN dossier](../03-identity-correspondence.md). [All tasks](../task-index.md).

## Original obligation

Retain original views and decoders; produce mapped, invalidated or ambiguous identities under upgrades.

**Original acceptance:** A schema upgrade does not silently redirect pending edits or reinterpret historical evidence.

## Separate research pass

Search query issued for this task: `Incremental Computation with Names from scratch consistency paper`.

Research basis: [P09 Incremental Computation with Names](../reading-ledger.md#p09); [P23 Kitsune: Efficient, General-purpose Dynamic Software Updating for C](../reading-ledger.md#p23); [P24 Online, Asynchronous Schema Change in F1](../reading-ledger.md#p24). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

A provider upgrade creates a new interpretation and correspondence migration report. It does not mutate old representation IDs or reinterpret old evidence in place.

## Concrete mechanism

Retain raw sources, provider payloads, schema identity, and qualified decoder requirements. A migration emits mapped, split, merged, invalidated, ambiguous, or unavailable outcomes, with transformation identity and evidence. Pending operations remain bound to their original schema; adoption requires target rebinding and fresh checks. If old decoder execution is unsafe or unavailable, allow verified archival inspection where possible and mark unavailable semantics explicitly.

## Failure fixtures and acceptance work

Upgrade a parser that changes node boundaries and field definitions during reconciliation. The coordinator refuses an old edit that lacks a qualified mapping. Rollback preserves the original view and records any new-format writes that prevent transparent reactivation of an old runtime.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

