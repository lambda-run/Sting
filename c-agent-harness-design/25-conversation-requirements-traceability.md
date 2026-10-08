# Conversation Requirements and Traceability

Status: requirements ledger consolidated through 7 October 2026 from the visible discussion and the existing implementation backlog. Quoted phrases below are short anchors to the user's intent; the interpretation records how that intent affects the design.

## User requirements in discussion order

| Discussion point | Preserved meaning | Main documents |
| --- | --- | --- |
| C harness with Firecracker or another backend; meeting the founder of “small machines” | C core, sandbox evaluation, provisional company identification; no outreach implied | [Vision](01-vision-and-requirements.md), [security](16-security-and-isolation.md), [references](24-references-and-comparisons.md) |
| “agents running in browsers” | Real browser-executed core with useful work | [Browser profiles](18-browser-and-deployment-profiles.md) |
| Small memory and disk; high concurrency; actor frames; low build times | Explicit resource accounting, scheduling and build requirements | [Actors](05-actors-messages-and-scheduling.md), [C memory](28-c-memory-and-lifetimes.md), [builds](19-builds-dependencies-and-packaging.md), [benchmarks](21-validation-benchmarks-and-demos.md) |
| “self contained 0 dependancy high security” | Packaging ambition with exact dependency/profile definitions and enforced authority | [Requirements](01-vision-and-requirements.md), [security](16-security-and-isolation.md), [packaging](19-builds-dependencies-and-packaging.md) |
| Self-modifiable harness inspired by DeepSeek; detailed C, AST and IR relationships | Version-aware self-inspection, transformation, independent evaluation and activation | [C and IR](08-c-preprocessor-ast-and-ir.md), [self modification](17-self-modification-and-recovery.md) |
| Parallel subagents know about simultaneous editing and resolve conflicts | Shared causal protocol, private snapshots, dependency validation and durable reconciliation | [Actors](05-actors-messages-and-scheduling.md), [queries](12-semantic-query-engine.md), [transformations](13-transformations-and-conflicts.md) |
| Recover even if agents break the core; self-controlled versioning; Git C binding and FUSE | Surviving recovery authority, source/artifact/state history, controlled workspace projections | [Storage](06-storage-turso-and-git.md), [workspaces](04-managed-objects-and-workspaces.md), [recovery](17-self-modification-and-recovery.md) |
| Set todos for everything discussed | Complete preserved task inventory with stable IDs and new audit work | [Roadmap](22-implementation-roadmap.md), [original tasks](sources/original-backlog.md), [additional tasks](27-additional-implementation-backlog.md) |
| Prevent real files for selected state, inspired by Niwa | Typed managed writes and inaccessible backing stores; controlled projections and imports | [Managed objects](04-managed-objects-and-workspaces.md), [security](16-security-and-isolation.md) |
| C bindings for Turso combined with AST information | Prototype a broker-owned persistence integration for revisioned objects and language facts | [Storage](06-storage-turso-and-git.md), [queries](12-semantic-query-engine.md) |
| Elegant subagent message passing relates to conflict management | One causal envelope with distinct typed protocol semantics | [Actors and messages](05-actors-messages-and-scheduling.md), [conflicts](13-transformations-and-conflicts.md) |
| Todos and everything else revision-aware, inspired by Nix and Git | Distinct identities, immutable revisions, exact manifests, attempts and evidence | [Identities](03-identities-revisions-and-provenance.md), [plans](14-plans-tasks-and-completion.md), [builds](19-builds-dependencies-and-packaging.md) |
| Plans, documentation and knowledge in Markdown; enforced through prompts and harness | Rich Markdown structure, class contracts, broker/completion gates and typed links | [Markdown](10-markdown-documentation-and-search.md), [context](11-context-memory-and-trust.md) |
| Everything addressable as nodes with dependencies, supporting semantic search | Rich representations, provenance, query receipts and revision-filtered retrieval | [Language model](07-full-fidelity-language-model.md), [queries](12-semantic-query-engine.md), [search](10-markdown-documentation-and-search.md) |
| AST support for languages beyond C and Markdown | Versioned language packs with complete per-language capability inventories | [Multilanguage tooling](09-multilanguage-tooling.md) |
| Tree-sitter too bare; “atomic” means very detailed; Babel and markdown-it are benchmarks for richness | Complete language-native fields and operations; optional syntax backends cannot define away required richness | [Full fidelity](07-full-fidelity-language-model.md), [providers](09-multilanguage-tooling.md) |
| “full complexity” and no simplification | Staged implementation preserves the complete final contract; missing capabilities remain open | [Requirements](01-vision-and-requirements.md), [roadmap](22-implementation-roadmap.md) |
| “what else is missing” | Audit the interactions and specify absent or underdefined mechanisms | [Context](11-context-memory-and-trust.md), [queries](12-semantic-query-engine.md), [additional tasks](27-additional-implementation-backlog.md) |
| Note everything in detail across many files | Linked portable design set, original backlog preservation and coverage map | [Reading index](README.md) |

## Audit additions mapped to implementation work

| Audit area | Detailed treatment | New task group |
| --- | --- | --- |
| Revisioned context assembly and compaction | Context memory and trust | CTX |
| Incremental queries and absence dependencies | Semantic query engine | QRY |
| Identity across source AST generated forms and IR | Identities; language model; C and IR | IDN |
| Transformation composition and semantic transactions | Transformations and conflicts | XFM |
| Executable plans and evidence-bound goals | Plans tasks and completion | PLN |
| System-wide progress and resource cycles | Actors messages and scheduling | LIV |
| Concrete C ownership and compact storage | C memory; storage | MEM |
| Complete model tool and process lifecycles | Model and tool lifecycles | OPS |
| Compatible upgrades bootstrap and disaster restore | Self modification and recovery | UPG |
| Trust provenance and authenticated human steering | Context; security; plans; observability | HUM |
| Executable combined-system specifications | Validation; protocol examples | SPC |

## Requirement versus proposed mechanism

The C core, browser execution, full language detail, managed writes, revision-aware knowledge, Markdown, concurrent agents, self-modification, recoverability and measured efficiency come from the user's requirements. C17, exact process decomposition, provider choices, physical storage layout, message encoding, scheduler policy and activation ordering are proposed mechanisms requiring decisions.

The backlog's proposed starting choices remain proposals. Neither this documentation set nor the original checklist establishes a repository, implemented runtime, reproduced reported failure, benchmark result or selected backend. The docs preserve the ambition without manufacturing execution history.

## Terminology boundaries

“Atomic AST” means fine granularity; database atomicity is a separate concept. “Everything revision-aware” covers decision-relevant state while allowing ephemeral scratch. “Self-contained” must name its profile and host/model requirements. “Recovery” names a fault model and surviving authority. “Semantic search” requires provenance and validity, not merely embeddings. “Language support” names exact syntax, operations, semantics, extensions and configurations.

These boundaries prevent attractive shorthand from becoming an unsupported implementation claim.
