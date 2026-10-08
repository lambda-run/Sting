# QRY-07 Integrate query receipts with commits and context.

Status: researched design proposal; implementation and acceptance remain open. Part of [QRY dossier](../02-semantic-queries.md). [All tasks](../task-index.md).

## Original obligation

Make transaction validation and context assembly consume the same receipt semantics.

**Original acceptance:** Negative-read, stale-context and partial-index scenarios pass with measured invalidation cost.

## Separate research pass

Search query issued for this task: `Serializable isolation snapshot databases Cahill Rohm Fekete 2008 paper`.

Research basis: [P07 Serializable Snapshot Isolation in PostgreSQL](../reading-ledger.md#p07); [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Use one receipt validator for context eligibility, candidate publication, and evidence adoption. Different consumers may demand different completeness levels but cannot reinterpret receipt meaning.

## Concrete mechanism

A commit request names sealed receipt IDs and expected heads. The coordinator checks current generations, interpretation, authority, and required completeness in one short decision. Candidate checks refer to the exact combined revision. Re-evaluation occurs outside the commit lane, then retries with a new receipt; it cannot hold the coordinator while invoking a compiler. Record rejection reasons and changed dependencies.

## Failure fixtures and acceptance work

Run negative-read insertion, partial-index no-callers, changed criteria, and duplicate publication scenarios through the same validator. Measure dependency fanout and validation latency separately from model latency. A successful SQL write does not count as valid publication if harness receipt checks were omitted.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

