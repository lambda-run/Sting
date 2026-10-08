# XFM-05 Persist reconciliation protocols.

Status: researched design proposal; implementation and acceptance remain open. Part of [XFM dossier](../04-transformations.md). [All tasks](../task-index.md).

## Original obligation

Store competing intents, common base, revisions, failed assumptions and resolution requirements.

**Original acceptance:** A new actor resumes reconciliation after context loss without reconstructing intent from prose.

## Separate research pass

Search query issued for this task: `A comprehensive study of Convergent and Commutative Replicated Data Types Shapiro paper`.

Research basis: [P12 Verifying Semantic Conflict-Freedom in Three-Way Program Merges](../reading-ledger.md#p12); [P14 Provenance Semirings](../reading-ledger.md#p14); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Persist reconciliation as a structured object with its own revisions and owner, so progress survives actor replacement.

## Concrete mechanism

Store common base, exact proposals and intents, dependency differences, incompatible goals, correspondence candidates, attempted resolutions, failed checks, current authority, and required decision. Each resolution produces a candidate plus rationale linked to both proposals. Messages refer to reconciliation revisions and expected state; duplicate or late proposals become historical inputs, not silent replacement of the chosen resolution.

## Failure fixtures and acceptance work

Crash the resolving actor after constructing but before validating a candidate. A new actor reconstructs the case from durable records and resumes or rejects stale assumptions. Reconcile again after a parser or policy upgrade; retained prose alone is insufficient to authorize publication.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

