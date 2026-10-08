# SPC-01 Write the shared invariant catalog.

Status: researched design proposal; implementation and acceptance remain open. Part of [SPC dossier](../11-executable-specifications.md). [All tasks](../task-index.md).

## Original obligation

Name authoritative transitions, linearization points, allowed failures and cross-component invariants.

**Original acceptance:** Each requirement has a testable assertion or an explicitly scoped nonmechanical acceptance method.

## Separate research pass

Search query issued for this task: `Linearizability Herlihy Wing 1990 paper histories safety liveness`.

Research basis: [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26); [P27 Finding and Reproducing Heisenbugs in Concurrent Programs](../reading-ledger.md#p27); [P28 FoundationDB: A Distributed Unbundled Transactional Key Value Store](../reading-ledger.md#p28). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Maintain one invariant catalog shared by design documents, model assertions, implementation checks, and acceptance evidence.

## Concrete mechanism

Each invariant names authoritative state, enforcing transition, required assumptions, failure outcome, and validation method. Local publication, authority change, dispatch authorization, root registration, and activation have separate atomicity points. Classify properties as safety, conditional liveness, confidentiality, or empirical performance. Requirements needing human semantic review remain explicitly nonmechanical rather than disguised as binary automated checks.

## Failure fixtures and acceptance work

Trace every audit task to at least one invariant or acceptance procedure. Check that no requirement is satisfied solely by a component-local test when its failure crosses components. Review pending operations and crash outcomes against the sequential contract, including uncertainty rather than forced success/failure.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

