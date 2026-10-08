# OPS-07 Extend controlled backends and parity tests.

Status: researched design proposal; implementation and acceptance remain open. Part of [OPS dossier](../08-operation-lifecycles.md). [All tasks](../task-index.md).

## Original obligation

Inject malformed output, timeouts, duplicates, cancellation, cost uncertainty and documentation failures.

**Original acceptance:** Native/browser adapters expose equivalent supported semantics and explicit host differences.

## Separate research pass

Search query issued for this task: `FoundationDB distributed unbundled transactional key value store simulation testing paper 2021`.

Research basis: [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22); [P27 Finding and Reproducing Heisenbugs in Concurrent Programs](../reading-ledger.md#p27); [P28 FoundationDB: A Distributed Unbundled Transactional Key Value Store](../reading-ledger.md#p28). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Build controlled provider and host backends with a shared semantic contract and explicit capability differences.

## Concrete mechanism

The fake model emits deterministic fragments, malformed requests, duplicate IDs, delayed completions, timeouts, and ambiguous cost receipts. The fake host exposes process/service/artifact events and crash points. Native/browser parity compares normalized outcomes only for supported capabilities; unsupported operations remain explicit. Documentation-gate failures must be injectable at the same acceptance boundary as other failures.

## Failure fixtures and acceptance work

Replay recorded event scripts on both adapters, checking state transitions, ownership conservation, and no partial dispatch. Add a contract matrix for local, browser-only, and browser-plus-remote-broker modes. Live-provider tests qualify adapter assumptions but do not replace deterministic coverage of rare races.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

