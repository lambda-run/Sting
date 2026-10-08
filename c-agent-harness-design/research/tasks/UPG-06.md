# UPG-06 Specify and implement backup closure.

Status: researched design proposal; implementation and acceptance remain open. Part of [UPG dossier](../09-upgrades-restore.md). [All tasks](../task-index.md).

## Original obligation

Capture consistent state, blobs, Git objects, schemas, configuration and recovery artifacts across a separate failure domain.

**Original acceptance:** A backup validation proves that all required referenced objects are present and authorized.

## Separate research pass

Search query issued for this task: `Venti content addressed archival storage backup snapshots paper`.

Research basis: [P20 Venti: A New Approach to Archival Storage](../reading-ledger.md#p20); [P29 All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](../reading-ledger.md#p29). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

A backup is a verified transitive closure plus restoration metadata in a separate failure domain, captured at a consistent authoritative frontier.

## Concrete mechanism

Include state database checkpoint/log requirements, immutable blobs, accepted/candidate roots selected by policy, operation/dedup records, Git objects and refs not reconstructible elsewhere, language/provider/evaluator schemas, migration code, runtime/launcher artifacts, configuration, and key identifiers with a separate approved key-recovery procedure. Pin the closure while transferring. Verify destination availability and digest integrity before declaring complete. Disposable caches are excluded only if their deterministic rebuild inputs survive.

## Failure fixtures and acceptance work

Delete one referenced blob, decoder, Git object, or required log segment from a test backup and ensure closure validation fails. A root hash or Git push alone cannot pass. Verify backup confidentiality/retention policy and distinguish backup completion time from its captured event frontier.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

