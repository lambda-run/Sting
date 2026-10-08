# QRY-04 Implement correct incremental reuse.

Status: researched design proposal; implementation and acceptance remain open. Part of [QRY dossier](../02-semantic-queries.md). [All tasks](../task-index.md).

## Original obligation

Separate dirty state, invalidity, value equivalence and provenance renewal; validate authorization scope.

**Original acceptance:** Cache tests cover changed headers, provider revisions, permissions and unchanged values under changed inputs.

## Separate research pass

Search query issued for this task: `Build Systems a la Carte verifying traces constructive traces early cutoff paper`.

Research basis: [P05 Adapton: Composable, Demand-Driven Incremental Computation](../reading-ledger.md#p05); [P06 Build Systems à la Carte](../reading-ledger.md#p06); [P07 Serializable Snapshot Isolation in PostgreSQL](../reading-ledger.md#p07). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Separate dirty marking, validity, value equality, and authority. A cache hit is accepted only after its receipt is valid for the requested interpretation and disclosure.

## Concrete mechanism

Dirty propagation marks possible invalidity without immediately deleting useful bytes. On demand, validate inputs; if changed, recompute or use a provider-defined equivalence check. Equal values can share payload storage but receive a new receipt. Definition/provider/schema changes create new query identities unless a qualified compatibility rule explicitly allows reuse. Visibility is checked on every retrieval and derivative summary.

## Failure fixtures and acceptance work

Change a header without changing a function's inferred type, then verify a new receipt with reused payload. Change query rules while preserving input bytes and require a miss. Revoke access to a cached node and ensure neither value nor summary escapes. Measure conservative invalidations before optimizing.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

