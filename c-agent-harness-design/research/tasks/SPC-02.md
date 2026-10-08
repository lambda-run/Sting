# SPC-02 Build a deterministic schedule harness.

Status: researched design proposal; implementation and acceptance remain open. Part of [SPC dossier](../11-executable-specifications.md). [All tasks](../task-index.md).

## Original obligation

Control message delivery, callbacks, worker completion, time and host observations.

**Original acceptance:** A failing interleaving can be replayed without relying on a live model.

## Separate research pass

Search query issued for this task: `Finding and Reproducing Heisenbugs in Concurrent Programs CHESS 2008 paper`.

Research basis: [P27 Finding and Reproducing Heisenbugs in Concurrent Programs](../reading-ledger.md#p27); [P28 FoundationDB: A Distributed Unbundled Transactional Key Value Store](../reading-ledger.md#p28). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Build a deterministic event scheduler with injectable host ports before integrating live model behavior.

## Concrete mechanism

Represent mailbox delivery, timer firing, query completion, model fragments, tool replies, resource grants, durable writes, crashes, and recovery as controlled events. Record seed, event choices, payload digests, configuration, and model version. A replay consumes recorded external observations; it does not call a live provider and hope for identical output. Production callbacks enter through the same abstract ports.

## Failure fixtures and acceptance work

Replay a failing schedule byte-for-byte, then minimize its event sequence while retaining the violated invariant. Identify hidden nondeterminism such as clock reads, random IDs, unordered iteration, and thread callbacks. C memory-ordering behavior requires additional testing/modeling beyond the discrete event abstraction.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

