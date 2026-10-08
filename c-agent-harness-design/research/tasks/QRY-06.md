# QRY-06 Implement bounded concurrent queries.

Status: researched design proposal; implementation and acceptance remain open. Part of [QRY dossier](../02-semantic-queries.md). [All tasks](../task-index.md).

## Original obligation

Specify shared-job cancellation, worker generations, pagination, snapshot pins and publication.

**Original acceptance:** One cancelled waiter does not corrupt other waiters, and worker death releases all owned pins.

## Separate research pass

Search query issued for this task: `Naiad timely dataflow 2013 progress tracking paper`.

Research basis: [P15 Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](../reading-ledger.md#p15); [P17 Hazard Pointers: Safe Memory Reclamation for Lock-Free Objects](../reading-ledger.md#p17); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Share deterministic work by query execution key, while maintaining independent waiter lifetimes and a worker incarnation fence.

## Concrete mechanism

The job owns one snapshot pin and reserved working budget; each waiter owns a subscription. Cancelling one subscription removes its delivery right, not the shared job. Cancel the job when no waiter or cache policy requires it. Pagination cursors bind result identity, ordering, visibility, and snapshot; expiry is explicit. Worker death transitions the job once, releases its ownership, and invalidates late replies by incarnation.

## Failure fixtures and acceptance work

Use two waiters, cancel one, crash/restart the worker, and inject its old reply. The live waiter receives a valid new result or explicit failure, never a stale partial result. Pin accounting returns to baseline after the last owner releases, including failed cursor creation.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

