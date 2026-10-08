# Version-set compatibility and disaster restore

7 Go counterparts; all implementation work remains open.

## Workstream contract

Self-modification can alter every schema and evaluator, so compatibility is a graph over the full version set. Retain old readers or usable restore tooling for history. Local rollback is not disaster recovery. Clean-host restoration reestablishes current authority and reconciles pending external effects before new dispatch.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-UPG-01

**Specify compatible version-set manifests.**

Status: **open**. Route: Independent bootstrap plus retained decoders and backup closure.

C trace: `UPG-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Cover binaries, ABIs, frames, messages, storage, language/query schemas and governing policies. **Acceptance evidence:** Activation rejects incompatible combinations before overwriting working state.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define version-set manifests covering runtime, frames, wire, AST, query, database and evaluator.
- [ ] Specify reader/writer/coexistence compatibility and migration prerequisites.

Acceptance evidence to produce:

- [ ] Individually valid component versions can still be rejected as an incompatible combination.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-UPG-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P23, P24 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [UPG-01](../../c-agent-harness-design/research/tasks/UPG-01.md).

## GO-UPG-02

**Define durable activation points.**

Status: **open**. Route: Independent bootstrap plus retained decoders and backup closure.

C trace: `UPG-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Write the full transition and crash-state table for prepare/checkpoint/trial/promote/restore. **Acceptance evidence:** Every injected crash reaches a documented allowed outcome on boot.

Prerequisites: `GO-UPG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Record prepare, checkpoint, activation-generation and health-confirmation boundaries durably.
- [ ] Define crash recovery outcome for every interval.

Acceptance evidence to produce:

- [ ] A crash between durable commit and process startup cannot authorize two active owners.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-UPG-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P21, P23, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [UPG-02](../../c-agent-harness-design/research/tasks/UPG-02.md).

## GO-UPG-03

**Implement coexistence and fencing rules.**

Status: **open**. Route: Independent bootstrap plus retained decoders and backup closure.

C trace: `UPG-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Choose when old actors may finish and when safe-point migration is required. **Acceptance evidence:** Late messages and old runtimes cannot mutate state under an invalid generation.

Prerequisites: `GO-UPG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Fence old workers and dispatchers during mixed-version coexistence.
- [ ] Negotiate protocol capabilities and isolate incompatible provider/schema caches.

Acceptance evidence to produce:

- [ ] An old process cannot publish using a newer generation's authority.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-UPG-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P18, P23, P24 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [UPG-03](../../c-agent-harness-design/research/tasks/UPG-03.md).

## GO-UPG-04

**Preserve migrations and historical decoders.**

Status: **open**. Route: Independent bootstrap plus retained decoders and backup closure.

C trace: `UPG-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Retain original state, conversion identity, lineage mappings and rollback limitations. **Acceptance evidence:** Historical evidence remains interpretable or is explicitly marked unavailable under a documented retention decision.

Prerequisites: `GO-UPG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Retain migration binaries, old decoders and format compatibility evidence with history.
- [ ] Test forward/rollback paths without rewriting original evidence semantics.

Acceptance evidence to produce:

- [ ] An upgraded physical database format cannot strand the only fallback runtime.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-UPG-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P09, P23, P24 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [UPG-04](../../c-agent-harness-design/research/tasks/UPG-04.md).

## GO-UPG-05

**Build an independent bootstrap path.**

Status: **open**. Route: Independent bootstrap plus retained decoders and backup closure.

C trace: `UPG-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define minimal launcher dependencies, integrity policy and supervisor-upgrade fallback. **Acceptance evidence:** The launcher restores a working runtime when the main binary or database adapter cannot start.

Prerequisites: `GO-UPG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build a repair/verification executable independent of the main database startup path.
- [ ] Keep its dependency closure and manifest format small and versioned.

Acceptance evidence to produce:

- [ ] Corrupt broker code or schema still leaves a usable restore interface.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-UPG-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P20, P23, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [UPG-05](../../c-agent-harness-design/research/tasks/UPG-05.md).

## GO-UPG-06

**Specify and implement backup closure.**

Status: **open**. Route: Independent bootstrap plus retained decoders and backup closure.

C trace: `UPG-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Capture consistent state, blobs, Git objects, schemas, configuration and recovery artifacts across a separate failure domain. **Acceptance evidence:** A backup validation proves that all required referenced objects are present and authorized.

Prerequisites: `GO-UPG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Specify all authoritative roots, release artifacts, schema readers and unsettled effects in backups.
- [ ] Separate encrypted secret recovery and verify closure before pruning predecessors.

Acceptance evidence to produce:

- [ ] A backup can be validated as complete without trusting the failed harness.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-UPG-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P20, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [UPG-06](../../c-agent-harness-design/research/tasks/UPG-06.md).

## GO-UPG-07

**Test clean-host disaster restore.**

Status: **open**. Route: Independent bootstrap plus retained decoders and backup closure.

C trace: `UPG-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Restore without the original running harness, re-establish current authority and reconcile pending effects. **Acceptance evidence:** The restored task/history state is usable, revoked grants remain revoked, and loss/time are measured.

Prerequisites: `GO-UPG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Restore onto a clean host with empty caches and no live historical grants.
- [ ] Reauthenticate, select compatible versions and reconcile unknown external effects.

Acceptance evidence to produce:

- [ ] Successful restore proves more than copying a local database file back into place.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-UPG-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).
Inherited theory: P20, P22, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [UPG-07](../../c-agent-harness-design/research/tasks/UPG-07.md).

