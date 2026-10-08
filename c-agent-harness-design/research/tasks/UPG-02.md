# UPG-02 Define durable activation points.

Status: researched design proposal; implementation and acceptance remain open. Part of [UPG dossier](../09-upgrades-restore.md). [All tasks](../task-index.md).

## Original obligation

Write the full transition and crash-state table for prepare/checkpoint/trial/promote/restore.

**Original acceptance:** Every injected crash reaches a documented allowed outcome on boot.

## Separate research pass

Search query issued for this task: `ARIES transaction recovery write ahead logging Mohan 1992 paper`.

Research basis: [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21); [P23 Kitsune: Efficient, General-purpose Dynamic Software Updating for C](../reading-ledger.md#p23); [P29 All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](../reading-ledger.md#p29). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Use durable prepare/checkpoint/trial/promote records and a bootstrap-readable activation decision, with recovery defined for every crash interval.

## Concrete mechanism

Persist the candidate and complete required closure, take a consistent retained checkpoint, run isolated trial checks, then commit a promotion record naming the compatible set and state root. The launcher activates only a verified promoted record. Keep the previous set and its compatible state root until rollback policy permits collection. Cross-store durability is ordered through an adapter contract; successful rename alone is insufficient. A failed trial leaves active state unchanged.

## Failure fixtures and acceptance work

Inject crashes before/after object persistence, checkpoint root registration, trial success, promotion commit, and process switch. Boot chooses the documented old or new complete set, never a mixed set. State updates after promotion can limit rollback; record that rather than promising arbitrary reversal.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

