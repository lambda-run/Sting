# SPC-03 Explore bounded protocol states.

Status: researched design proposal; implementation and acceptance remain open. Part of [SPC dossier](../11-executable-specifications.md). [All tasks](../task-index.md).

## Original obligation

Model key inbox/outbox, commit, cancellation, retention and activation interactions with declared abstractions.

**Original acceptance:** Small-state exploration checks safety/progress assertions and records its limits.

## Separate research pass

Search query issued for this task: `Specifying Systems TLA Plus Lamport model checking safety liveness book`.

Research basis: [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26); [P27 Finding and Reproducing Heisenbugs in Concurrent Programs](../reading-ledger.md#p27). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Use bounded exhaustive exploration for small protocol models, with deliberate bug variants to check that the oracle detects the targeted errors.

## Concrete mechanism

The included specification prototype explores two competing negative-read proposals and control races, retention/checkpoint interleavings, and activation crash states. It records state/transition counts and shortest counterexamples. Its atomic actions abstract database transactions and host operations; these abstractions are assumptions to refine later, not tested implementation facts. Declare bounded IDs, revisions, and event counts explicitly.

## Failure fixtures and acceptance work

Run the correct model and intentionally remove predicate validation, retention protection, and activation durability checks. Correct variants should satisfy their scoped safety assertions; faulty variants should yield interpretable traces. Do not infer unbounded liveness, C memory safety, or remote exactly-once effects from finite exploration.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

