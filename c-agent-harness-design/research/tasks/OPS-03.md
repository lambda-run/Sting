# OPS-03 Implement retry and reconciliation policy.

Status: researched design proposal; implementation and acceptance remain open. Part of [OPS dossier](../08-operation-lifecycles.md). [All tasks](../task-index.md).

## Original obligation

Classify known failures versus unknown outcomes and preserve external correlation/idempotency keys.

**Original acceptance:** Success-before-acknowledgement does not cause blind duplicate dispatch.

## Separate research pass

Search query issued for this task: `Implementing Linearizability at Large Scale Low Latency RIFL Lee 2015 paper`.

Research basis: [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Retry only when the effect class and provider contract make it safe. Unknown outcomes enter reconciliation with stable correlation and request identity.

## Concrete mechanism

Local transactional mutations use a durable idempotency key and completion record. Read-only operations may be repeated with new observation time while retaining the first attempt. External mutations require a documented provider idempotency window or status lookup; otherwise obtain an authorized reconciliation decision before repeating a possibly applied action. Billing estimates, confirmed charges, and unknown charges remain distinct. Idempotency-key expiry is part of eligibility.

## Failure fixtures and acceptance work

Simulate execution success followed by lost acknowledgement and a retry after the provider's deduplication window expires. The harness must not silently issue a new mutation. Store retry reason and link all transport attempts to one logical operation; a changed request payload cannot reuse the same key.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

