# MEM-05 Implement pin and retention accounting.

Status: researched design proposal; implementation and acceptance remain open. Part of [MEM dossier](../07-c-ownership-storage.md). [All tasks](../task-index.md).

## Original obligation

Charge shared snapshots, candidate roots, messages and provider results to explicit budgets.

**Original acceptance:** A small retained handle cannot hide unbounded arena or history retention.

## Separate research pass

Search query issued for this task: `Read Copy Update Using Execution History Solve Concurrency Problems McKenney Slingwine 1998 paper`.

Research basis: [P16 Resource Containers: A New Facility for Resource Management in Server Systems](../reading-ledger.md#p16); [P19 RRB-Trees: Efficient Immutable Vectors](../reading-ledger.md#p19); [P20 Venti: A New Approach to Archival Storage](../reading-ledger.md#p20). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Charge retained physical storage and memory to explicit roots and principals, including shared and transitive retention.

## Concrete mechanism

Each pin records owner operation, snapshot root, purpose, budget, and expiry/reconciliation policy. Track unique physical bytes globally and attributed retention per principal; document shared-cost allocation so totals are not falsely additive. A small handle that keeps a large arena alive is charged for its retention effect. Accepted evidence and disaster backups may have stronger retention classes than disposable query caches.

## Failure fixtures and acceptance work

Hold one leaf handle across thousands of revisions and inspect retained chunk growth. Release the final root and verify reclamation after the safe barrier. Test expired preparation, shared snapshots, and operator-pinned history; eviction must never silently remove evidence required by an active acceptance or recovery record.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

