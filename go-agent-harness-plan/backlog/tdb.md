# Turso Go storage integration

8 Go counterparts; all implementation work remains open.

## Workstream contract

Start with Turso Database's current Go route, not an assumed old module or libSQL replacement. Qualify engine, driver, ABI and platform artifacts as one version set. The adapter must prove the short optimistic publication protocol and handle ambiguous commits. Alternative SQLite engines are explicit profiles using the same conformance suite.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-TDB-01

**Pin the Turso engine, Go driver and native ABI closure.**

Status: **open**. Route: Wrap official Go driver; qualify native payload and alternatives.

C trace: `TDB-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Select an exact tursodatabase/turso revision and supported C ABI route, starting with sdk-kit/turso.h. Distinguish Turso Database from libSQL and its C bindings. Record API/ABI, transaction mode, platform, build, linking, and stability requirements before adopting features.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Pin Turso Go driver, engine revision, native ABI and platform library checksums together.
- [ ] Read current loader and transaction source; record unsupported targets and dependency closure.

Acceptance evidence to produce:

- [ ] The dossier distinguishes no-cgo compilation from native-library-free execution.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TDB-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G25](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).
Inherited theory: P07, P20, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TDB-02

**Implement a narrow Go storage adapter.**

Status: **open**. Route: Wrap official Go driver; qualify native payload and alternatives.

C trace: `TDB-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Wrap open/connect/prepare/bind/step/finalize/close and status ownership behind the harness storage interface. Verify borrowed row-value lifetimes, error cleanup, thread/connection ownership, cancellation, and shutdown; copy data before the underlying statement invalidates it.

Prerequisites: `GO-TDB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement a narrow Go storage port with connection ownership and explicit Close behavior.
- [ ] Choose database/sql or direct API after testing transaction, cancellation and row-stream semantics.

Acceptance evidence to produce:

- [ ] A cancelled statement cannot leak a connection or be mistaken for a rolled-back commit.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TDB-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G25](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).
Inherited theory: P07, P20, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TDB-03

**Design the versioned object and compiler schema.**

Status: **open**. Route: Wrap official Go driver; qualify native payload and alternatives.

C trace: `TDB-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Store immutable object revisions and source payload references, analysis generations, symbols/types/edges/contracts, observed dependencies, edit proposals, actor/event records, and activation/artifact references. Key compiler facts by source snapshot, build configuration, compiler version, and analysis version. Publish only complete analysis generations and preserve explicit unknown relationships; raw Clang AST memory is not a durable schema. Add inbox/outbox records, protocol-instance state, reply/correlation links, subscriptions, and deduplication receipts with retention policies. Implement REV records for task definitions, plan membership and dependency edges, attempts, input manifests, accepted evidence/events, snapshot commits, and conditional head generations. Keep immutable records distinct from mutable indexes and status projections. Add Markdown document/node revisions, ordered containment, typed authored relationships, derived extraction provenance, documentation impact decisions, and retrieval generations. Persist normalized records and source references rather than parser-owned pointers; share REV identities with the C symbol graph. Store LNG pack manifests, namespaced language node kinds, normalized facts, exact source mappings, analysis completeness, and provider/configuration provenance. Cache parser-owned trees outside the durable schema and import only selected normalized facts or versioned artifact references.

Prerequisites: `GO-TDB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Design tables/indexes for immutable objects, head generations, receipts, pins and provider facts.
- [ ] Keep packed AST/source blocks separate from hot predicate indexes.

Acceptance evidence to produce:

- [ ] Full logical granularity does not force one SQL row per scalar field.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TDB-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G25](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).
Inherited theory: P07, P20, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TDB-04

**Integrate database progress with actors.**

Status: **open**. Route: Wrap official Go driver; qualify native payload and alternatives.

C trace: `TDB-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Drive the selected C ABI's asynchronous I/O through bounded broker operations that yield and resume without busy-spinning or blocking unrelated actors. Keep database handles inside the trusted broker, bind results to stable operation IDs, and define cancellation/restart semantics without serializing live statement pointers.

Prerequisites: `GO-TDB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Route database work through bounded admission and short-lived leases.
- [ ] Avoid blocking actor turns on long transactions; return fenced asynchronous completions.

Acceptance evidence to produce:

- [ ] Saturated database work still leaves cancellation and recovery capacity.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TDB-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G25](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).
Inherited theory: P07, P20, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TDB-05

**Implement short optimistic commit transactions.**

Status: **open**. Route: Wrap official Go driver; qualify native payload and alternatives.

C trace: `TDB-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Retain immutable input revisions while models and compilers run outside open database transactions. At publication, atomically revalidate the relevant read/dependency set and write new revisions, operation receipts, and publication intents. Test same-object races, cross-object write skew, stale analysis, conflict retries, and conditional updates under the pinned isolation mode; concurrent writes alone do not establish semantic serializability. For durable message handling, commit the input receipt, accepted local transition, and outbox records together; perform model calls and network delivery outside the transaction. Use REV-05 to publish a plan and its coordinated task revisions together; reject stale completion or policy assumptions as well as stale source reads.

Prerequisites: `GO-TDB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement expected-generation and receipt checks inside short commit transactions.
- [ ] Revalidate authority at publication and expose conflict versus uncertain outcome distinctly.

Acceptance evidence to produce:

- [ ] Concurrent absent-export creators cannot both publish under one scope uniqueness contract.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TDB-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G25](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).
Inherited theory: P07, P20, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TDB-06

**Connect database durability to recovery and artifacts.**

Status: **open**. Route: Wrap official Go driver; qualify native payload and alternatives.

C trace: `TDB-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define commit acknowledgment, journal/checkpoint configuration, schema migrations, and crash recovery for the broker. Use durable publication intents or an equivalent reconciliation protocol for Git trees and external artifact storage; do not assume a SQL transaction atomically commits filesystem writes, network effects, or Git refs. Retain compatible fallback state during schema changes.

Prerequisites: `GO-TDB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Tie engine checkpoint/backup APIs to artifact closure and acknowledged durability policy.
- [ ] Test process death, disk-full and partial-backup behavior on supported filesystems.

Acceptance evidence to produce:

- [ ] A restored store contains all objects referenced by every acknowledged published head.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TDB-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G25](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).
Inherited theory: P07, P20, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TDB-07

**Preserve authority and support both host profiles.**

Status: **open**. Route: Wrap official Go driver; qualify native payload and alternatives.

C trace: `TDB-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Grant models typed broker operations instead of arbitrary SQL or database handles. Keep the database file, journal/sidecars, and writable connections outside candidate authority. Validate native C integration and a separate browser-compatible storage adapter or broker path; do not assume the native ABI is directly interchangeable with a Wasm package.

Prerequisites: `GO-TDB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Keep native Turso and browser persistence implementations behind the same logical port.
- [ ] Advertise actual backend features and enforce authority outside remote sync/import.

Acceptance evidence to produce:

- [ ] Browser mode never attempts unsupported native FFI or silently delegates private data remotely.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TDB-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G25](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).
Inherited theory: P07, P20, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-TDB-08

**Benchmark and validate the integration.**

Status: **open**. Route: Wrap official Go driver; qualify native payload and alternatives.

C trace: `TDB-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Measure cold engine build, incremental harness relink, bundled size, memory/cache use, graph-query latency, write contention, actor responsiveness, snapshot retention, and history growth. Inject interrupted commits and broker restarts. Exercise the pinned WAL/MVCC mode and compare an appropriate baseline; record the result before final backend selection.

Prerequisites: `GO-TDB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Run transaction, cancellation, backup, sync and memory conformance across selected engine profiles.
- [ ] Measure total native/Go RSS, installed payload, write amplification and crash recovery time.

Acceptance evidence to produce:

- [ ] Engine selection is based on retained evidence, not SQLite compatibility claims alone.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-TDB-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G25](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).
Inherited theory: P07, P20, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

