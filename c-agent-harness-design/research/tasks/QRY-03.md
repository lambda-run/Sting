# QRY-03 Implement predicate and membership receipts.

Status: researched design proposal; implementation and acceptance remain open. Part of [QRY dossier](../02-semantic-queries.md). [All tasks](../task-index.md).

## Original obligation

Track dependencies on absence, directory membership, child lists, globs and searched scopes.

**Original acceptance:** Concurrent insertion after an empty export query is detected at commit even when no source object was returned.

## Separate research pass

Search query issued for this task: `Serializable Snapshot Isolation in PostgreSQL Ports Grittner 2012 predicate locks paper`.

Research basis: [P07 Serializable Snapshot Isolation in PostgreSQL](../reading-ledger.md#p07); [P08 Differential Dataflow](../reading-ledger.md#p08). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Represent negative reads as predicate receipts over a versioned scope. The initial implementation uses conservative scope generations instead of fine-grained predicate locking.

## Concrete mechanism

An export lookup records namespace/scope ID, normalized name and comparison rules, configuration, index completeness frontier, and scope generation, even when empty. Insert, delete, rename, visibility change, or relevant provider change increments the scope generation atomically with publication. Directory membership, globs, ordered child lists, and permission-filtered enumerations have analogous scopes. Broad scopes may cause false conflicts; narrower indexes are an optimization with a coverage proof.

## Failure fixtures and acceptance work

Two agents observe no export foo and prepare insertions. The first commit changes the scope generation; the second rejects or re-evaluates before publishing. Repeat with an insertion outside the originally returned node set and a changed visibility rule. Zero returned rows must never mean zero dependencies.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

