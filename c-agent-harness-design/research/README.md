# C Agent Harness — research and component contracts

This is a paper-grounded design pass for the **eleven contract gaps and their 77 audit tasks**. It extends the existing [architecture package](../README.md) and preserves the original backlog. It does not claim the harness has been implemented.

## Start here

1. [Shared contract and atomicity model](00-shared-contract.md): common objects, receipts, commit order, external effects, retention, and invariants.
2. [Research by individual todo](task-index.md): 77 separate notes with original acceptance criteria, paper foundations, decisions, mechanisms, and failure fixtures.
3. [Primary-paper reading ledger](reading-ledger.md): 31 papers, exact full-text sections inspected, findings, assumptions, and limits.
4. [Integration order](integration-order.md): first vertical slice, dependency waves, proposed decisions, and remaining experiments.
5. [Executable specification prototype](spec/README.md): finite safety models, C API sketch, actual run results, and explicit coverage limits.
6. [Fault matrix](fault-matrix.md): required outcomes at durable and external-effect boundaries.

## Eleven integration dossiers

| Area | Dossier | Detailed tasks |
|---|---|---|
| Revisioned context assembly | [01-context-assembly.md](01-context-assembly.md) | CTX-01 through CTX-07 |
| Incremental semantic queries | [02-semantic-queries.md](02-semantic-queries.md) | QRY-01 through QRY-07 |
| Identity and correspondence | [03-identity-correspondence.md](03-identity-correspondence.md) | IDN-01 through IDN-07 |
| Transformation composition | [04-transformations.md](04-transformations.md) | XFM-01 through XFM-07 |
| Executable planning | [05-executable-planning.md](05-executable-planning.md) | PLN-01 through PLN-07 |
| Progress and resources | [06-progress-resources.md](06-progress-resources.md) | LIV-01 through LIV-07 |
| C ownership and physical storage | [07-c-ownership-storage.md](07-c-ownership-storage.md) | MEM-01 through MEM-07 |
| Model and tool lifecycles | [08-operation-lifecycles.md](08-operation-lifecycles.md) | OPS-01 through OPS-07 |
| Upgrades and disaster restore | [09-upgrades-restore.md](09-upgrades-restore.md) | UPG-01 through UPG-07 |
| Trust and human control | [10-trust-human-control.md](10-trust-human-control.md) | HUM-01 through HUM-07 |
| Executable specifications | [11-executable-specifications.md](11-executable-specifications.md) | SPC-01 through SPC-07 |

## What changed

The design now connects snapshots, semantic receipts, contexts, proposals, actors, authority, effects, evidence, and recovery through explicit records and transitions. Negative reads have predicate coverage; transformations distinguish syntactic separation from semantic independence; goal acceptance is separate from method completion; cancellation is separate from remote-effect settlement; and version-set activation depends on complete durable object closure.

The full language model remains intact. Provider-native detailed representations coexist with typed shared indexes and correspondence. Physical chunking and staged implementation do not narrow the promised logical granularity or language coverage.

## Evidence produced

The three correct finite models explored **790 states and 2,229 transitions** with no scoped safety violation. Five deliberately broken variants produced counterexamples. The C17 header passed a strict syntax-only compile. These are limited specification checks, not production tests or a proof of unbounded liveness, security, memory safety, or remote exactly-once behavior.

The research procedure issued a separate search query for each task, followed by reading relevant primary full-text methods and assumptions. Papers are reused where tasks share a mechanism; there are not 77 independent literature reviews or 77 unique papers. Failed/unread search candidates are not treated as substantive evidence. See [machine-readable papers](papers.json), [task dispositions](task-dispositions.json), and [search log](task-search-log.json).

All **299 implementation tasks remain open**: the original 222 plus these 77. A note's researched design status does not satisfy its implementation acceptance. Future completion must bind exact code/configuration revisions and executable or explicitly nonmechanical evidence.

## Reproducibility and document revision

Research date: 2026-10-07. Design revision: 1. The source Page snapshot and its sequence are retained in the parent package. The package manifest records file hashes; task IDs are stable. This is an additive design revision, with proposed decisions visibly distinguished from external paper results and measured implementation facts.

Paper links are direct primary-source or original-paper URLs. The reading ledger identifies technical drafts and mirrored original papers where applicable. This is a targeted research/design pass, not a systematic literature review or an independent reproduction of every cited proof.

