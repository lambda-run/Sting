# SPC-06 Test the audit scenarios end to end.

Status: researched design proposal; implementation and acceptance remain open. Part of [SPC dossier](../11-executable-specifications.md). [All tasks](../task-index.md).

## Original obligation

Cover absence conflicts, stale criteria, compaction trust, ownership conflicts, saturation and schema changes.

**Original acceptance:** The examples in the protocol document become executable evidence with exact manifests.

## Separate research pass

Search query issued for this task: `FoundationDB deterministic simulation testing fault injection paper`.

Research basis: [P07 Serializable Snapshot Isolation in PostgreSQL](../reading-ledger.md#p07); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22); [P28 FoundationDB: A Distributed Unbundled Transactional Key Value Store](../reading-ledger.md#p28). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Turn the eleven audit interactions into integrated scenario suites with exact initial state, event schedule, expected outcomes, and retained evidence.

## Concrete mechanism

Required scenarios include absent export conflict, partial-index negative result, stale criteria at acceptance, compaction trust laundering, scope capture after disjoint edits, shared-worker death, full-queue cancellation, checkpoint/GC race, parser upgrade during reconciliation, and crash after commit before activation. Each scenario invokes shared contracts rather than a bespoke shortcut. Keep both success and rejection traces.

## Failure fixtures and acceptance work

Run scenarios first against the state model where represented, then against C components and host adapters as they exist. The current deliverable supplies models for selected races only; it does not mark the entire end-to-end suite implemented. Preserve that distinction in the evidence index and backlog.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

