# PLN-03 Define resource and budget inheritance.

Status: researched design proposal; implementation and acceptance remain open. Part of [PLN dossier](../05-executable-planning.md). [All tasks](../task-index.md).

## Original obligation

Carry scope, deadlines, quotas and cancellation through delegated attempts.

**Original acceptance:** Nested speculation cannot exceed the configured aggregate budget or retain authority after revocation.

## Separate research pass

Search query issued for this task: `Acting and Planning in Hierarchical Refinement Models Ghallab Nau Traverso paper`.

Research basis: [P15 Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](../reading-ledger.md#p15); [P16 Resource Containers: A New Facility for Resource Management in Server Systems](../reading-ledger.md#p16); [P25 Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](../reading-ledger.md#p25). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Delegate authority by intersection and resources by reservation under a common budget lineage. Child creation cannot multiply a parent's quota.

## Concrete mechanism

A child grant is no broader than the parent and binds goal/attempt, allowed operations, scopes, expiry, and authority epoch. Reserve model cost, worker capacity, storage/pin budget, and output allowance atomically where required. Charge actual usage and retain uncertain spend until reconciled or policy settles it conservatively. Deadlines propagate monotonically unless an authorized amendment changes them. Cancellation ancestry is durable rather than an in-memory token alone.

## Failure fixtures and acceptance work

Spawn nested speculative branches until the aggregate budget is exhausted. New admission fails visibly without losing accepted work. Revoke the parent while a child is queued and ensure dispatch fails. Do not treat per-actor fair scheduling as protection against aggregate budget amplification.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

