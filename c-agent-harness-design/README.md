# C Agent Harness Design Index

**New research pass:** [Research and component contracts](research/README.md) — 31 primary papers, 77 individual task notes, eleven integration dossiers, and bounded executable protocol models. Implementation remains open.

Detailed requirements, architecture, protocol proposals and implementation planning consolidated through 7 October 2026. The goal is a C agent harness with browser execution, small complete-profile resource costs, high useful concurrency, rich language tooling, revision-aware knowledge, constrained writes, semantic conflict handling and recoverable self-modification.

This set preserves the complete intended scope. The baseline contains 28 topic documents, this reading index, the original implementation backlog and its structured source snapshot. The added research directory contains 95 Markdown files plus machine-readable records and executable specification sketches. There are **299 open implementation tasks**: the original 222 across 27 workstreams and 77 audit additions across 11 workstreams. The research includes bounded abstract model results and deliberate counterexamples; no production harness implementation or performance benchmark is claimed.

## Reading order

Start with [vision and requirements](01-vision-and-requirements.md), [system architecture](02-system-architecture.md) and [identities](03-identities-revisions-and-provenance.md). Then read [context](11-context-memory-and-trust.md), [queries](12-semantic-query-engine.md) and [transformations](13-transformations-and-conflicts.md) together: they define what an agent knew, what its changes depend on and when those changes remain valid.

For implementation planning, use the [roadmap](22-implementation-roadmap.md), [decision register](23-open-decisions-and-risks.md), [original backlog](sources/original-backlog.md) and [additional backlog](27-additional-implementation-backlog.md). The [traceability ledger](25-conversation-requirements-traceability.md) maps the discussion to these documents.

## Documents

| File | Contents |
| --- | --- |
| [01 Vision and requirements](01-vision-and-requirements.md) | Product goals, full fidelity, self-contained deployment and claim boundaries |
| [02 System architecture](02-system-architecture.md) | Components, authority placement, state classes and execution flow |
| [03 Identities revisions and provenance](03-identities-revisions-and-provenance.md) | Logical IDs, revisions, snapshots, semantic identity, correspondence and retention |
| [04 Managed objects and workspaces](04-managed-objects-and-workspaces.md) | Broker-only mutation, private candidates, projections, imports and FUSE |
| [05 Actors messages and scheduling](05-actors-messages-and-scheduling.md) | Frames, causal envelopes, delivery, supervision, conflict messages and liveness |
| [06 Storage Turso and Git](06-storage-turso-and-git.md) | C database boundary, logical records, commits, artifacts, checkpoints and backups |
| [07 Full fidelity language model](07-full-fidelity-language-model.md) | Complete representation layers, typed SDK, source preservation and capability inventory |
| [08 C preprocessor AST and IR](08-c-preprocessor-ast-and-ir.md) | Compilation contexts, macros, bindings, effects, generated frames and runtime maps |
| [09 Multilanguage tooling](09-multilanguage-tooling.md) | Babel/markdown-it reference capabilities, QuickJS and native provider evaluation, Rust/Python/Go and LSP |
| [10 Markdown documentation and search](10-markdown-documentation-and-search.md) | Granular Markdown, enforced contracts, typed links, change impact and retrieval |
| [11 Context memory and trust](11-context-memory-and-trust.md) | Invocation manifests, assembly, compaction, invalidation and authority provenance |
| [12 Semantic query engine](12-semantic-query-engine.md) | Dynamic dependencies, negative reads, recursion, caching, concurrency and query receipts |
| [13 Transformations and conflicts](13-transformations-and-conflicts.md) | Operation contracts, composition, semantic conflicts, rebasing, reconciliation and undo |
| [14 Plans tasks and completion](14-plans-tasks-and-completion.md) | Goals, methods, attempts, branches, joins, evidence reuse and human steering |
| [15 Model and tool lifecycles](15-model-and-tool-lifecycles.md) | Streaming, retries, uncertain effects, terminal sessions, services and artifacts |
| [16 Security and isolation](16-security-and-isolation.md) | Threat model, capabilities, sandbox placement, secrets and recovery authority |
| [17 Self modification and recovery](17-self-modification-and-recovery.md) | Experiments, version sets, activation, migrations, bootstrap and disaster restore |
| [18 Browser and deployment profiles](18-browser-and-deployment-profiles.md) | Wasm workers, host bridge, persistence, authentication, tooling and parity |
| [19 Builds dependencies and packaging](19-builds-dependencies-and-packaging.md) | Reproducible inputs, incremental builds, ABI rules, dependency inventory and releases |
| [20 Observability and debugging](20-observability-and-debugging.md) | Causal events, inspectors, controlled replay, source correlation and operator control |
| [21 Validation benchmarks and demos](21-validation-benchmarks-and-demos.md) | Invariants, fault exploration, language coverage, resource accounting and public evidence |
| [22 Implementation roadmap](22-implementation-roadmap.md) | Existing workstream map, milestone exits, immediate dependency order and tracking |
| [23 Open decisions and risks](23-open-decisions-and-risks.md) | Unsettled technology/protocol choices, engineering tensions and evidence needed |
| [24 References and comparisons](24-references-and-comparisons.md) | Inherited primary reference register and fair comparison procedure |
| [25 Conversation traceability](25-conversation-requirements-traceability.md) | Every major user requirement and each audit gap mapped to documents/workstreams |
| [26 Protocol examples](26-protocol-examples-and-failure-cases.md) | Ten concrete race/failure cases and illustrative envelopes |
| [27 Additional implementation backlog](27-additional-implementation-backlog.md) | 77 new unchecked tasks with scope, prerequisites and acceptance evidence |
| [28 C memory and lifetimes](28-c-memory-and-lifetimes.md) | Ownership, handles, borrowing, compact layouts, reclamation and resource accounting |

## Preserved source material

- [Original implementation backlog](sources/original-backlog.md): all 222 existing unchecked tasks and their surrounding requirements, milestones and references.
- [Structured backlog snapshot](sources/original-backlog-snapshot.json): source Page identity, sequence and observed block IDs/hashes/content for provenance.
- [Package manifest](manifest.json): file sizes and SHA-256 digests for the documentation payload.

The source backlog is a preserved snapshot of [C Agent Harness Implementation Backlog](https://chatgpt.com/space/page_afe93ffb08208191b57804680914f5c2). New design elaborations and the audit additions live in the topic documents and additional backlog; the preserved snapshot is not presented as having contained them already.

## Status conventions

Requirements preserve the user's intended outcome. Proposed mechanisms describe a concrete design direction that still needs decisions and tests. Candidate technologies are evaluation options. Open decisions name unresolved choices. Acceptance evidence describes what future implementation must demonstrate.

Full language detail remains required. Early prototypes and staged milestones do not remove unsupported fields, extensions, transformations or semantics from the target. A C ABI does not imply an all-C dependency stack. A revision ID does not prove correctness. A local rollback does not undo external effects or replace disaster recovery.

## Using the files

Extract the ZIP to keep relative links intact and open this index in a Markdown viewer. The files can also become repository documentation once a project repository is selected. Keep task IDs and provenance when importing them into the future harness; initial checkboxes are planning state, not fabricated execution history.
