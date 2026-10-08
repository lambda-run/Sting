# SPC-04 Create a durable-boundary fault matrix.

Status: researched design proposal; implementation and acceptance remain open. Part of [SPC dossier](../11-executable-specifications.md). [All tasks](../task-index.md).

## Original obligation

Inject failure before/after writes, fsync, external dispatch, artifact publication and promotion.

**Original acceptance:** Every boundary has a fixture and allowed recovery outcome.

## Separate research pass

Search query issued for this task: `All File Systems Are Not Created Equal Crash Consistency Pillai 2014 paper`.

Research basis: [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21); [P29 All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](../reading-ledger.md#p29). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Enumerate every durable and external-effect boundary with a before/after failure fixture and allowed recovery outcomes.

## Concrete mechanism

Cover blob write/flush, metadata transaction, prepared-root registration, outcome record, outbox intent, provider send/acknowledgement, checkpoint pin, backup completion, migration output, promotion, and runtime switch. Distinguish failure before durability from failure after durability but before acknowledgement. The oracle permits unknown external effects where the provider offers no resolving evidence. Qualify each host/filesystem/database configuration.

## Failure fixtures and acceptance work

Inject failure at each boundary and verify reference closure, deduplication, authority fences, and recovery selection. A successful process-level restart test does not substitute for power-loss durability tests. Report unsupported failure modes and required storage assumptions in the adapter contract.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

