# C Agent Harness Implementation Backlog

This is the implementation checklist for a small C agent harness that runs natively and in browsers, coordinates concurrent agents through explicit actor frames, understands its C source and compiler representations, and can version, validate, activate, and recover from changes to its own implementation. Plans, documentation, decisions, and other persisted human-readable knowledge are part of the same revision-aware system, with a C-facing Markdown editing API, granular structural operations, typed relationships, and searchable provenance.

The backlog covers all requirements and proposals visible in this conversation through 3 October 2026. Earlier-chat retrieval was unavailable because Personal Context is disabled. No unseen decision, existing repository, reproduced failure, benchmark result, or completed implementation is assumed.

There are **222 open tasks across 27 workstreams**. All implementation checkboxes start unchecked. The immediate objective is a useful native/browser actor loop with constrained revision-aware task, plan, and Markdown document writes, followed by a recoverable self-update; compiler-aware concurrency, filesystem integration, isolation backends, and measured scale build on those foundations.

## Requirements and proposed choices

**Required fidelity:** Preserve the full complexity of each target language and its tooling contract, including detailed syntax, lexical/source information, language-specific semantics, transformations, extensions, and their revision/dependency relationships. Shared graph projections and C interfaces must not erase detail. Smaller footprints must come from efficient implementation and storage. Partial implementations remain partial; backend convenience and early demos do not lower the final requirements.

| Requirement from the discussion | Planned evidence | Workstreams |
| --- | --- | --- |
| Agent harness written in C | Shared C execution core with explicit interfaces and build provenance | FND BLD ACT HST |
| Agents executing in browsers | Real Wasm actor loop in a worker with a useful tool operation | WEB DEM |
| Small memory and disk footprint | Per-state and per-actor memory, complete runtime size, physical disk and history growth | ACT GIT VFS PRF |
| High concurrency and throughput | Bounded mailboxes, backpressure, fairness, completed task throughput and tail latency | ACT TXN PRF |
| Very low build times | Clean and incremental builds, packaging and startup measured separately | BLD CMP PRF |
| Self-contained distribution and strong security | Clean-host install, full dependency accounting, enforced capabilities and tested containment | HST SEC VM REL |
| Self-modification inspired by DeepSeek Harness and Cordis | Pinned comparison, version-aware inspection, candidate evaluation and staged activation | REF CTR EVO RCV |
| Detailed C AST and IR awareness | Revision-bound source, macros, typed symbols, flow analysis, IR and trace mappings | CMP CTR OBS |
| Parallel subagents that know about overlapping edits | Private snapshots, edit intent, dependency checks, semantic conflict reports and reconciliation | ACT TXN |
| Self-controlled source and runtime versioning | Git history, artifact manifests, frame schemas, checkpoint and activation records | GIT STA RCV |
| Git through C APIs and FUSE | Narrow libgit2 interface and a transactional workspace with optional FUSE adapter | GIT VFS |
| Firecracker Podman or smol machines | Common backend contract and a measured comparison before selecting defaults | SEC VM |
| Ability to recover after breaking the harness | Retained working versions and fault-tested recovery with stated assumptions | STA RCV VAL DEM |
| Selected state has no direct model-writable file representation | Typed object operations, atomic revision checks, private backing storage, and controlled materialization inspired by Niwa | OBJ HST TXN VFS SEC |
| Turso through a C interface combined with compiler facts | A broker-owned Turso prototype storing revision-bound objects, code relationships, transaction dependencies and recovery records | TDB OBJ CMP TXN STA |
| Elegant subagent messaging integrated with conflict management | A typed causal protocol linking requests, object versions, outcomes, cancellation and durable reconciliation | MSG ACT TXN STA TDB | 
| Revision-aware tasks and all decision-relevant state inspired by Git and Nix | Immutable task and plan revisions, pinned execution inputs, evidence-bound completion, conditional heads, dependency invalidation and bounded history | REV OBJ MSG TDB GIT TXN |
| Markdown planning documentation and knowledge enforced by the harness | Versioned Markdown source and node identities, document contracts, typed links to code/tasks/evidence, documentation completion checks and revision-filtered retrieval | MD REV OBJ TDB CMP TXN HST |
| Structural and semantic support for languages beyond C and Markdown | Versioned language packs, C syntax parsing, optional semantic workers, explicit capabilities, mixed-language source maps and validated edits | LNG CMP MD REV TDB TXN WEB |

**Proposed starting choices, still to be recorded as decisions:** C17; native Linux x86_64 and browser Wasm first; explicit frames and a simple event-driven scheduler; isolated workspace directories before FUSE; compiler analysis in separate workers; one concrete model adapter plus a controlled backend; process-level recovery before full VM integration. Selected plans, contracts, and runtime configuration will use versioned object operations. Managed C edits will retain lossless source plus compiler indexes. Real files for these objects will be controlled projections; ordinary scratch files can remain writable. Turso Database through its native C ABI is the first persistent backend to prototype; adoption depends on the pinned interface, correctness, footprint, and platform results. Subagent communication and edit/conflict coordination will share a versioned message envelope, authenticated routing, and durable operation identities; each message class will declare its own delivery and state-transition semantics. Tasks, plans, acceptance criteria, policies, code, schemas, messages, checkpoints, and artifacts will share explicit revision/provenance references. Stable logical IDs, immutable revisions, execution attempts, and movable heads remain distinct. Git-style history and Nix-style declared input manifests inform the design; adopting Nix itself is not required. Persist human-readable plans, specifications, documentation, decisions, handoffs, and reports as Markdown payloads in managed revisioned objects. Use one pinned CommonMark-based dialect, rich tooling exposed through C, lossless source retention, and typed relationship metadata; AST and search indexes derive from exact snapshots. Versioned prompts guide authors, while broker and completion checks enforce document obligations. Machine messages, runtime frames, C source, and binary artifacts keep their appropriate typed representations and participate in the same reference graph.

**Choices still open:** the first useful task, project name/repository, supported secondary platforms, model provider, numerical budgets, compiler tooling split, Markdown provider/dialect, C-facing SDK and source-map strategy, Turso version/ABI and storage schema, remaining managed-object classes, document contracts and retrieval backend, default sandbox backend, actor-to-sandbox placement, and the depth of browser-local compilation. The smol machines identification is provisional because the user said “small machines.” LNG requires a granular typed syntax and transformation API through C. Babel and markdown-it are reference ecosystems; evaluate actual JS tooling in an isolated QuickJS-backed worker and native provider adapters. Tree-sitter remains an optional syntax backend whose tree alone does not satisfy the rich editing requirement. The first additional language set, grammar revisions, rich syntax and semantic providers, strict all-C versus C-ABI packaging, resource budgets, and browser packaging remain to be selected after a prototype.

**Claim boundaries:** self-contained means that a documented execution profile does not require separately installed language packages; host and model requirements remain explicit. AST analysis has incomplete cases. Recovery is defined for a stated fault model and surviving supervisor/storage. External effects may require reconciliation. C, Git history, and a VM do not by themselves prove correctness or universal security. Revision identity establishes which inputs were used, not whether they are correct. A complete manifest supports reproducibility only to the extent that inputs and external observations are captured and execution is deterministic. Markdown parsing establishes syntax structure; semantic dependency edges need declarations, verified extraction, or explicitly uncertain inference. Document presence and schema validity alone cannot prove that prose accurately describes behavior. A concrete syntax tree supplies structure, while resolved names, types, effects, and IR require language-specific evidence. Language support is reported per capability, project configuration, and execution profile; syntax coverage never implies safe semantic refactoring.

## Milestone sequence

| Milestone | Scope | Exit evidence |
| --- | --- | --- |
| M0 | Requirements, task choice, interfaces, threat model and pinned comparison | Versioned decisions and a runnable baseline scenario |
| M1 | Native/browser C loop, actor frames, revision-aware task/document broker, granular Markdown tooling, host I/O and basic inspection | The same useful task completes on both hosts with bounded queues, pinned task inputs, enforced Markdown document contracts, and managed-object writes |
| M2 | Git source/artifact history, durable task/plan/object history, state and external recovery supervisor | A failed candidate restores the retained version, preserves task evidence and reconciles pending work |
| M3 | Compiler and language workers, Markdown/code graph queries, structural edits and declared contracts | Revision-bound edits with correct invalidation and explicit uncertainty |
| M4 | Parallel transactions, conflict reconciliation and self-improvement loop | Concurrent changes are reconciled; a failed self-edit is repaired and activated |
| M5 | FUSE and isolated execution backend evaluation | Filesystem and sandbox adapters pass common lifecycle and boundary checks |
| M6 | Footprint/throughput optimization, packaging and operational documentation | Reproducible benchmark evidence and clean-host operation |
| M7 | Complete demonstrations | Every headline claim is paired with a repeatable demo and stated limits |

Security, correctness validation, basic metrics, and documentation begin with the relevant component and continue through each milestone. A later workstream's exit gate does not postpone the basic checks needed earlier. Workstream prerequisites describe major integration dependencies; individual tasks can start once their own inputs exist. No performance threshold or calendar estimate is invented here.

## First implementation queue

Execute this queue in order until the first native/browser task works. These references point to the canonical checkboxes below.

1. **FND-01 through FND-05 and SEC-01 through SEC-02:** settle the minimum architecture, first task, version identities, and authority boundaries. Include **OBJ-02 and OBJ-03** to choose managed object classes, trusted actor identity, and revision-bound mutation authority. Include **REV-01 and REV-02** to settle identity, immutable revisions, task definitions, and plan snapshots before implementing their representations. Specify **MD-01** document classes, mandatory Markdown content, and the initial format contract.

2. **REF-01 through REF-03:** pin the DeepSeek/Cordis comparison and preserve a representative failure fixture; keep the user's exact failure unverified until its details are available. Run **OBJ-01** to pin Niwa's documented workflow and verify its implementation boundaries.

3. **BLD-01 through BLD-04:** create the repository, C interfaces, native/Wasm build targets, and debug profile. Then start **TDB-01 and TDB-02** as a small native C integration prototype. Run **MD-02** against explicit markdown-it-inspired editing and extension requirements, including AST construction and source fidelity costs. Specify **LNG-01 and LNG-02** interfaces and pack identities now; a bounded **LNG-03** rich editing prototype can follow the baseline C/Markdown broker without making broad language coverage a prerequisite for the first useful loop.

4. **HST-01 and HST-06:** define the async host interface and implement controlled model/tool responses. Add the minimum **OBJ-04 and OBJ-06** broker path: models can request typed changes, while the backing store is inaccessible to their direct writes. Connect the broker to the initial **TDB-03** object schema and **TDB-04** asynchronous database operations. Implement the minimal **REV-03 and REV-04** run manifest and evidence-bound completion path with this first task broker. Add **MD-03 and MD-05** for a revisioned Markdown document, stable addressable blocks, and enforced document requirements.

5. **ACT-01 through ACT-05:** implement explicit frames, bounded mailboxes, scheduling, and completion correlation. Specify **MSG-01 and MSG-02** alongside the actor frame so envelopes, protocol states, sender generations, and object revision references agree.

6. **ACT-06 through ACT-08 and HST-04:** add cancellation, budgets, supervised subagents, and guarded tool dispatch. Use **MSG-04 and MSG-06** for child-task lifecycle, cancellation races, bounded subscriptions, and backpressure.

7. **HST-02, HST-03, HST-05, and HST-08:** connect a real model with bounded parsing, credentials, and usage limits.

8. **OBS-01, OBS-02, WEB-01 through WEB-03, and WEB-06:** make the same loop visible and useful inside a browser worker. Use **MD-09** to inspect and export the same document snapshot on both hosts.

9. **VAL-01 and VAL-02, followed by the first native/browser parity fixture:** establish the first milestone evidence and baseline measurements. Include **OBJ-12** checks for stale revisions and attempts to bypass the broker through raw file operations. Include the **REV-10** stale-completion fixture: change a task's criteria while an older attempt runs, and verify that its result cannot complete the new revision. Run the initial **MD-10** checks for contract violations, stale node writes, and native/browser parser parity.

10. **GIT, STA, and RCV:** build the next vertical slice around a candidate that crashes and recovers before adding autonomous structural rewrites. Use **TDB-05 and TDB-06** to establish short commit transactions and recoverable database/artifact publication. Integrate **MSG-03** durable inbox/outbox processing and **MSG-05** conflict exchanges with the same commit and recovery boundary. Integrate **REV-05 through REV-09** for atomic snapshots, evidence reuse, current authority checks, bounded retention, and import of this checklist.

The first visual demo needs a useful loop and basic actor inspection. The final demo additionally needs durable versioning, semantic conflict handling, containment, and measured recovery. AST-generated frames, arbitrary IR transformations, and browser-local compiler packaging are later experiments. Start documentation enforcement with one required plan and result document. Add **MD-04, MD-06, MD-07, and MD-08** as semantic references, concurrent structural edits, documentation impact checks, and retrieval become available; vector retrieval is optional and follows the lexical/graph baseline. Broader language analysis proceeds as a separate slice: **LNG-11** starts with detailed Markdown and TypeScript editing fixtures using the actual reference libraries, then compares embedded/native implementations before expanding coverage. JSON is an inexpensive schema fixture; Python follows with a rich refactoring provider. The first milestone needs the interface and an honest unsupported result, not every compiler or language server. Milestone scope records sequencing only. A reduced demonstration does not fulfill the complete language/tooling contract or remove deferred capabilities from the backlog.

## Task tracking and completion

This Page currently records human planning status; it is not an implemented revision-aware task service. A checkbox is complete only when its described deliverable and applicable validation evidence exist. Record exact task criteria, implementation revision, artifacts, and test or decision evidence beside completed work. Preserve stable task IDs when importing this backlog through REV-09.

Use **pending**, **active**, **blocked with reason**, or **done with evidence** for planning notes. In the runtime, these are projections of revision-bound attempts and accepted events. Changing a task definition creates a new revision; prior completion remains evidence for its original revision and carries forward only after an explicit compatibility or revalidation decision. Owners and dates remain unassigned until committed. Implementation and benchmarking are still pending.

Every workstream below has major prerequisites and an exit gate. Validation tasks run as their components become available; the cross-cutting validation workstream is not a separate permission gate.

## REV Revision-aware tasks plans and execution

**Milestone:** M0 identity and task semantics, M1 pinned attempts and completion, M2 durable history and retention, and M4 semantic reconciliation. **Major prerequisites:** FND, OBJ, and SEC interface decisions; implement persistence through TDB and STA, then integrate GIT, MSG, CMP, TXN, and RCV. These are shared contracts, not additional independent stores.

**Completion gate:** A running attempt can always identify the task, criteria, plan, code, and dependency revisions it used. Changing any decision-relevant input cannot silently reuse an incompatible result or complete a different task revision. Concurrent publication, recovery, and retention preserve these guarantees within the stated durability policy.

The common model separates a stable logical object ID, immutable revision content, a snapshot commit grouping related revisions, and a movable named head with an update generation. A task definition describes desired work; an execution attempt pins its resolved inputs; completion is an accepted decision supported by evidence for that definition. UI checkboxes, current status tables, AST indexes, and file views are projections with explicit source revisions. Ephemeral scheduler counters and display state need bounded storage and versioned schemas where relevant, not a durable revision for every observation.

Git supplies inspiration for content-addressed objects and parent-linked history. Nix derivations supply inspiration for declared build inputs and execution recipes. Here, Turso would hold the object graph, event records, and conditional publication metadata; Git would carry source history and exports; actors would submit revision-bound operations; AST/IR analysis would contribute derived dependency facts. None of these components alone establishes semantic correctness.

- [ ] **REV-01 Specify canonical identities and immutable revisions.** Define logical object IDs, typed revision references, payload hashes, schema versions, parent/provenance links, snapshot IDs, attempt IDs, and named heads with monotonically changing generations. Specify deterministic encoding, hash algorithm/version tagging, validation, deletion/tombstones, and migration without rewriting old objects. Identical payload blobs may be deduplicated independently of their logical objects and histories; a hash is never an authorization token. Apply the same identities to documents and durable addressable blocks; parser positions and heading slugs are revision-local locations, not logical identity. LNG analysis handles include the source snapshot, grammar/provider identity, analysis generation, and project configuration. Parser node addresses and server-local IDs do not become persistent cross-revision identities.

- [ ] **REV-02 Model task definitions and plan snapshots.** Version goals, acceptance criteria, scope, semantic dependency requirements, and execution constraints. A plan revision names exact member task revisions and dependency edges; each attempt resolves allowed dependency ranges to pinned revisions. Separate display-only metadata from semantic inputs. Validate missing prerequisites and cycles in the executable dependency graph, and define explicit fork, supersession, reprioritization, cancellation, and plan-merge operations.

- [ ] **REV-03 Define build and attempt input manifests.** Pin task and plan revisions, source/object snapshot, resolved dependency evidence, toolchain/runtime and protocol schemas, model/request configuration, prompt inputs, declared environment, and applicable policy/evaluator versions. Distinguish the execution recipe from realized outputs and later observations. Capture or label clock, randomness, network/service responses, and unavailable model versions; use opaque secret references. Record output hashes and provenance after execution and share the format with BLD and GIT.

- [ ] **REV-04 Implement evidence-bound completion.** Keep attempts and immutable progress/result events separate from the task definition; derive current status from accepted transitions. Accept completion only for the named task revision, criteria, attempt, inputs, and evaluator decision. If task revision r7 finishes after r8 is published, preserve the r7 result while r8 remains unverified unless explicit compatible evidence is accepted. Represent retries, partial results, failures, and supersession without erasing history; candidate authors cannot self-approve weakened criteria.

- [ ] **REV-05 Publish coordinated revisions through one commit protocol.** Stage immutable records and required artifacts, then atomically check relevant heads, generations, dependencies, and authority before exposing a snapshot and its receipt. Plan edits and affected task definitions publish together when they form one change. Record parents and merge decisions, fence stale writers including a head that moved away and back, and use TDB/GIT publication reconciliation for external storage rather than claiming a cross-system SQL transaction.

- [ ] **REV-06 Revalidate dependencies and govern evidence reuse.** Track declared, observed, and inferred input edges with their provenance; distinguish a potentially affected result from one proved compatible. On relevant changes, mark dependent results as needing review or rerun, then use precise checks where available. AST/IR facts are revision-bound derived inputs, and unknown dependencies require conservative handling. Cache reuse needs a complete eligible input closure and acceptance policy; identical model settings alone do not guarantee identical responses. Record every carry-forward decision. Include document references, documentation validity decisions, parser/configuration versions, and retrieval context through MD; propagate uncertainty without silently treating stale prose as current.

- [ ] **REV-07 Separate historical replay from current authority.** Retain versioned policies, capabilities' provenance, and evaluator identities for explanation, while checking current authenticated grants, revocation, and generation fences at action and commit time. Rollback may restore code and compatible task state without resurrecting revoked credentials or permissions. Define replay modes for recorded model/tool observations versus fresh execution; replaying an event must not repeat an external side effect automatically.

- [ ] **REV-08 Bound history and protect reachable revisions.** Share one retention/root registry with GIT and STA for active plan heads, running attempts, message references, retained evidence, user pins, and recovery versions. Prevent garbage collection from racing with publication or an in-flight reader; specify tombstone, compaction, and redaction behavior without silently rewriting retained evidence. Measure metadata, shared blobs, derived caches, logical history, and physical disk growth separately.

- [ ] **REV-09 Import and expose revision-aware planning views.** Import this checklist with stable task IDs and recorded import provenance; do not invent per-task history that was never captured. Expose task/plan diffs, head selection, input manifests, attempts, evidence, and causal explanations through bounded C APIs and the browser inspector. Checkbox actions become authenticated revision-checked commands. Exported Markdown, JSON, and file projections name their snapshot and cannot become a second uncontrolled source of truth. Import planning narrative and documentation as MD objects too, with source and import provenance; Markdown task-list marks remain projections of task state.

- [ ] **REV-10 Validate task races replay and reuse.** Exercise changed criteria during an attempt, late subagent completion, simultaneous plan edits, dependency-cycle merges, invalid evidence carry-forward, incomplete cache inputs, restart after completion publication, head generations after rollback, revoked grants, and collection concurrent with active readers. Show that title-only metadata changes follow the declared compatibility rule. Include a native/browser demo where old evidence remains inspectable while a newer task revision correctly requires revalidation.

## MD Markdown planning documentation and knowledge

**Milestone:** M0 document contract, M1 C parser and enforced plan/report path, M2 durable node history, M3 linked code/document queries, and M4 concurrent edits and documentation impact checks. **Major prerequisites:** REV, OBJ, and HST interfaces; integrate TDB, MSG, CMP, TXN, WEB, and SEC as their inputs become available.

**Completion gate:** Required plans and documentation are committed as revisioned Markdown objects through the broker. Agents can address and edit document nodes, link them to task/code/evidence revisions, and retrieve exact supporting nodes. Required documentation omissions and stale references prevent the applicable completion or publication transition. Changes to code and prose remain traceable across concurrent edits and recovery.

The source of truth is a managed document revision containing Markdown source and its authoritative typed metadata. ASTs, relationship indexes, search chunks, and rendered/exported files are derived views with parser and snapshot provenance. Every document has a node representation; persistent block identities are assigned where references and edits require them. Inline tokens can remain compact revision-local nodes. This preserves small-footprint goals without requiring a database revision or embedding for every word.

Markdown supplies containment and syntax. Relationships such as documents, depends_on, implements, validates, supersedes, and cites have declared types and exact target revisions. A generic hyperlink is a reference, not automatically an execution dependency or a verified factual claim. Explicit, extracted, and inferred relationships retain distinct provenance and validation states. Reference graphs may contain cycles; only dependency types whose semantics require a DAG reject them.

- [ ] **MD-01 Define Markdown document classes and dialect.** Require Markdown for persisted human-readable plans, task descriptions, specifications, API and architecture documentation, decisions, runbooks, handoffs, memory summaries, and result reports. Define concise per-kind contracts and a pinned CommonMark-based dialect with explicitly selected table/task-list extensions. Specify UTF-8, link/anchor conventions, fences, raw HTML policy, and where typed metadata lives. Keep C, machine envelopes, and binary payloads in their native representations with graph references.

- [ ] **MD-02 Evaluate Markdown tooling against the rich editing contract.** Inventory the full pinned markdown-it core and the required extension/plugin APIs as the functional reference for block/inline inspection, attributes, links, rule ordering, extension nodes, and transformations. Compare actual markdown-it in a controlled JS worker, an embedded QuickJS profile, and MD4C/cmark plus a harness-owned typed layer. A C parser alone does not establish equivalent tooling. Pin versions/licenses and measure the whole adapter's native/browser size, parse/edit time, memory, node fidelity, and source preservation; Track every required extension/operation and its evidence; a backend with gaps remains incomplete against the contract.

- [ ] **MD-03 Preserve source and establish node identity.** Retain exact source bytes alongside a typed parsed tree with ordered children and verified source ranges where supported; parser output alone need not preserve original formatting. Distinguish document ID, document revision, logical block ID, node revision, and parser-local node location. Define move/copy/split/merge/delete identity rules, duplicate headings, and ambiguous matches. Structured edits preserve unaffected bytes and reparse the resulting document; full reparsing is the correctness baseline before incremental optimization. Make inline constructs and their named fields addressable as well as blocks: link label/destination/title, emphasis contents, list-item metadata, fence info and body, and plugin-defined nodes where supported. Use generation-checked handles for fine-grained access and durable identities where referenced; distinguish that granularity from the persistence cost of independently storing every token. Preserve full block, inline, attribute, delimiter, source-spelling, and extension detail in the document representation. Compact or lazy views must retain lossless access; a simplified document outline is only a derived index.

- [ ] **MD-04 Build the typed knowledge and code graph.** Connect Markdown sections, task items, decisions, examples, and claims to REV tasks/plans, C symbols/contracts, artifacts, tests, and evidence. Specify edge type, source/target revision, author/extractor, extraction version, and validation state; unresolved links remain explicit. Resolve convenient live references to pinned targets for attempts and publication. Separate containment/reference graphs from execution dependencies, and expose bounded forward/reverse impact queries through the broker. Use LNG's shared facts and exact source maps to extend links beyond C, including fenced examples and generated bindings. Preserve language-specific node kinds and distinguish a snippet from a complete compilable module.

- [ ] **MD-05 Enforce documentation through prompts tools and transitions.** Version prompts and templates that request the appropriate Markdown document kind and concise change rationale. Tool schemas require Markdown content and revision references; broker validation checks required sections, metadata, supported constructs, resolvable typed references, permissions, and limits. CommonMark accepts arbitrary character sequences, so parse success alone cannot enforce a useful document. Keep incomplete drafts private, return targeted diagnostics with bounded repair attempts, and reject the applicable completion/publication request when required documentation evidence is absent.

- [ ] **MD-06 Implement structural document editing and conflict handling.** Provide read_node, insert, replace, move, delete, and link operations carrying expected node/document revisions and authenticated authority. Publish through REV/OBJ transactions and MSG replies. Detect interactions through list structure, fences, shared reference definitions, heading context, and typed links; reparse and validate the combined candidate before accepting concurrent edits. Whole-document import is an explicit proposal, and task-checkbox edits invoke task-state operations rather than forging completion evidence.

- [ ] **MD-07 Require documentation maintenance for relevant changes.** Define which API, contract, architecture, configuration, behavior, and task-criteria changes require an update, regeneration, or recorded no-impact decision under a versioned policy. Use declared links and compiler evidence to locate potentially affected prose, while acknowledging incomplete coverage. Bind documentation validity to the code/task/evaluator snapshot; publish coupled changes together where required. Evaluate content and examples against evidence instead of rewarding extra words or merely touching a file. Documentation exceptions and policy changes follow their existing authority rules.

- [ ] **MD-08 Implement revision-aware retrieval over nodes.** Establish a lexical and typed graph-query baseline, then evaluate optional embeddings and reranking with measured relevance and footprint. Chunk by meaningful blocks/sections, carrying heading context, source ranges, node identity, document revision, and parser/chunker/index versions. Pin embedding model and input context if enabled; changes to inherited headings or links can invalidate a chunk even when its body is unchanged. Apply access and snapshot filters throughout candidate retrieval and graph expansion, bound traversal, and return exact supporting nodes with freshness/provenance. Publish complete index generations and surface lag or use a correct fallback. Include supported language structure and provider provenance in code retrieval; results retain whether a relationship is syntactic, semantically resolved, inferred, or stale.

- [ ] **MD-09 Expose portable document views and safe rendering.** Use the same dialect and parser contract for native and browser workflows; expose outline, node diff, dependencies, documentation status, and search evidence. Export valid Markdown tied to a snapshot and import edits through the broker, preserving source fidelity and identity rules. Keep rendered HTML, Markdown file projections, and search indexes nonauthoritative. Disable or sanitize executable HTML/unsafe URLs, treat retrieved text as data, and require separate capability-checked actions to fetch resources or run fenced examples.

- [ ] **MD-10 Validate document correctness search and footprint.** Run dialect conformance and native/Wasm parity fixtures, source-preservation checks, malformed-contract and missing-documentation cases, node-move/copy and concurrent-edit races, deleted/stale links, changed reference definitions, parser upgrades, and interrupted index publication. Bound hostile nesting and resource use; verify retrieval permissions and snapshot consistency. Measure retrieval quality on representative questions plus parse/index/update latency and memory/disk growth. Demonstrate a code change that identifies affected prose, requires its review/update, and retrieves the exact accepted evidence.

## OBJ Managed objects and constrained writes

**Milestone:** M0 design, M1 minimal broker, and integration through M5. **Major prerequisites:** FND and SEC design decisions; later integration with CMP, TXN, GIT, STA, and VFS.

**Completion gate:** Selected objects can change only through authorized, revision-checked operations. Ordinary tools can consume controlled file projections, and direct writes cannot bypass object validation within the supported threat model.

Niwa's README documents section nodes, per-node revisions, agent read tracking, stored conflicts, history/rollback, and Markdown export. Its documented hooks warn about conflicts and suggest synchronization. This harness will extend that workflow with enforced mutation authority; this is a proposed extension, not a claim that Niwa already blocks all filesystem writes. [Niwa reference](https://github.com/secemp9/niwa)

The model may generate arbitrary text or code proposals. The broker decides which operations alter managed state. The restriction applies to chosen object classes; ordinary working files remain available where explicitly granted. Underlying persistence can be file-backed while remaining outside the agent's writable namespace.

- [ ] **OBJ-01 Pin and inspect Niwa.** Record a concrete secemp9/niwa revision; inspect its node/read/version/edit/conflict/history/export protocol and tests. Distinguish documented hooks from enforced write restrictions. The current design review used the README; code-level enforcement has not yet been verified.

- [ ] **OBJ-02 Classify managed objects and choose authority.** Manage plans, specifications, documentation, decision records, handoffs, and reports as Markdown content under MD, alongside selected contracts and configuration; separately decide which C source regions, actor state, and policy proposals are managed. Specify the authoritative representation, persistence owner, permitted mutations, and whether file views exist. Backing storage may use files internally without granting agents direct access. Treat task definitions, plan dependency graphs, acceptance criteria, and evidence records as first-class managed objects under REV; distinguish semantic inputs from display metadata and disposable projections.

- [ ] **OBJ-03 Define object identities and read receipts.** Give objects durable IDs, revision or snapshot identities, and schemas. Bind read receipts and mutation capabilities to runtime-authenticated actor identities, object scopes, and operations; handle rename/delete/recreate without accepting a stale identity. Use REV's shared identity and canonical revision format; identify movable heads separately and include their generation in optimistic write receipts.

- [ ] **OBJ-04 Implement constrained object operations.** Expose bounded search/read, propose, change, resolve, and materialize operations with discoverable schemas and actionable errors. Validate type, shape, permissions, and expected revisions at the authoritative broker; model-supplied text alone never commits a mutation. Route document creation and updates through MD document-kind, structure, reference, revision, and publication-state checks; raw file projections cannot bypass them.

- [ ] **OBJ-05 Make validation and commit atomic.** Compare the relevant object and dependency revisions in the same commit protocol as the update. Specify multi-object transaction semantics, duplicate request handling, crash recovery, and stale conflict-resolution behavior; avoid a check-then-write race.

- [ ] **OBJ-06 Enforce the absence of direct write paths.** Run the store/broker outside candidate authority. Give models and their shell/generated-code tools only scoped broker operations plus permitted scratch access; deny writable store mounts, inherited descriptors, and alternative paths to authoritative data.

- [ ] **OBJ-07 Preserve source fidelity for managed C.** Keep canonical source/token information for macros, comments, preprocessor configurations, and incomplete drafts, with typed AST/IR indexes derived from exact revisions. Define which structural operations can commit and which require additional analysis; a typed operation does not prove behavioral safety. Apply the same source-fidelity and mutation-authority rules to additional languages through LNG adapters; each adapter declares which transformations it can validate.

- [ ] **OBJ-08 Materialize controlled build and export views.** Generate immutable or read-only input trees from an object snapshot with object/source hashes and serializer provenance. Keep compiler and tool outputs in separate writable areas and re-import selected changes only through validated transactions.

- [ ] **OBJ-09 Integrate filesystem views with object authority.** Provide read-only FUSE/browser file projections for managed objects where needed, explicit export for users, and writable views for ordinary files. Ensure remounts, caches, symlinks, and tool adapters cannot create a second uncontrolled authoritative copy.

- [ ] **OBJ-10 Persist actor edit state and conflicts.** Store each actor's observed revisions, pending proposals, conflicts, and reconciliation evidence so subagents can resume after context loss. Scope access to the actor's grants and require fresh revision checks when resolving a stored conflict.

- [ ] **OBJ-11 Unify object versions Git history and recovery.** Choose one authoritative object commit protocol and a recoverable mapping to Git trees, artifacts, actor checkpoints, and activation records. Test interruption between store and Git updates; prototype Turso's C ABI first and compare a minimal SQLite or LMDB baseline when useful, while maintaining one mutation authority.

- [ ] **OBJ-12 Validate constraints and usability end to end.** Have two actors read one contract, commit one change, reconcile the stale edit after a context reset, and materialize the result. Attempt raw file, shell, generated-code, projection, and forged-identity bypasses within each profile's threat model. Measure conflict rates, rejected stale writes, overhead, and useful task completion.

## FND Project scope and architecture decisions

**Milestone:** M0. **Major prerequisites:** None.

**Completion gate:** A versioned scope and decision record distinguish requirements, proposed defaults, and unresolved choices.

- [ ] **FND-01 Capture the product requirements.** Map browser execution, small memory and disk, concurrency, fast builds, self-contained delivery, security, self-modification, AST awareness, parallel edits, Git, FUSE, constrained managed-object writes, and recovery to backlog IDs. Treat full representational fidelity and rich manipulation as explicit product requirements across source, documentation, plans, revisions, and dependency graphs. Stage implementation without silently narrowing the target to what an available backend happens to expose.

- [ ] **FND-02 Choose the first useful agent task.** Specify one bounded task involving a model response and a tool operation that can run through native and browser hosts; keep controlled-response and live-model variants.

- [ ] **FND-03 Write the runtime and tooling boundary.** Define the C execution core, host adapters, compiler workers, object broker, version coordinator, effect broker, and recovery supervisor; identify which process owns each responsibility.

- [ ] **FND-04 Record supported platforms and C dialect.** Proposed starting point: C17, Linux x86_64, and wasm32 browser builds. Decide subsequent Linux ARM64 and macOS scope from actual backend support.

- [ ] **FND-05 Define the versioned identities.** Specify IDs for actors, managed objects, read receipts, revisions, builds, artifacts, transactions, operations, checkpoints, schemas, contracts, and traces; document their relationships. Include stable task IDs, task/plan revisions, attempt IDs, input manifests, evidence revisions, and head generations from REV without introducing a second identity scheme.

- [ ] **FND-06 Set measurable budgets.** After the first baseline, set hardware-specific budgets for artifact size, actor memory, build time, scheduling latency, throughput, and recovery time. Keep targets separate from measured results.

- [ ] **FND-07 Keep an architecture decision log.** Record alternatives and selection evidence for compiler integration, Git storage, filesystem views, sandbox backend, state persistence, and activation semantics.

- [ ] **FND-08 Set project tracking conventions.** Use stable task IDs, explicit prerequisites, pending/active/blocked/done states, and evidence links. Assign owners when contributors exist; do not invent dates or completion.

## REF DeepSeek and Cordis comparison

**Milestone:** M0. **Major prerequisites:** FND.

**Completion gate:** A reproducible baseline explains which failure this project is intended to improve.

- [ ] **REF-01 Pin the comparison materials.** Record exact DeepSeek Harness and Cordis revisions, the linked paper version, runtime configuration, model, and platform before making behavioral comparisons.

- [ ] **REF-02 Map the component lifecycle.** Document registration, activation, dependency changes, cleanup ordering, reload, persistence, and the boundary of managed effects in the pinned implementation.

- [ ] **REF-03 Reproduce the reported core failure.** Capture the user's failure scenario when available; otherwise build a separately labeled representative scenario. Retain commands and traces without claiming the user's issue was reproduced.

- [ ] **REF-04 Write a capability comparison.** Compare plugin replacement, structural code edits, concurrent conflict handling, state migration, recovery, and footprint using observed behavior and documented scope.

- [ ] **REF-05 Define comparison workloads.** Run equivalent useful tasks and failure scenarios with matched model settings, tools, resources, and accounting; separate implementation defects from architectural limitations.

## BLD C project foundation and build pipeline

**Milestone:** M1. **Major prerequisites:** FND.

**Completion gate:** A clean checkout builds native and browser execution artifacts with recorded provenance.

- [ ] **BLD-01 Create the source repository and modules.** Establish core, host, tools, protocol, tests, and examples boundaries; add build/run instructions and repository guidance before parallel coding begins.

- [ ] **BLD-02 Create small explicit C interfaces.** Specify error handling, ownership, allocation, cancellation, and thread assumptions; keep platform APIs behind adapters.

- [ ] **BLD-03 Implement native and Wasm build targets.** Build the shared execution core for native and browser hosts; expose a small stable host ABI and make unsupported operations explicit.

- [ ] **BLD-04 Set compiler diagnostics and debug profiles.** Enable useful warnings and separate debug, sanitizer, and release profiles; make optimization and debug-symbol choices inspectable.

- [ ] **BLD-05 Record the dependency and license inventory.** Distinguish execution dependencies, bundled libraries, optional tooling, compiler requirements, and model services; decide static linking where supported. Account separately for the Tree-sitter C runtime, each grammar and external scanner, parser-generation tools, optional language runtimes/servers, and browser loaders. For rich tooling, distinguish JS libraries embedded via a C engine, native Rust libraries behind a C ABI, isolated external runtimes, and any strict all-C implementation. A C interface or self-contained executable does not eliminate bundled dependencies.

- [ ] **BLD-06 Emit the build manifest.** Record all source and generated inputs, compiler and linker versions, target, flags, dependency hashes, ABI/schema versions, and output hashes. Include the exact Turso engine/ABI build and distinguish its dependency build from ordinary C harness rebuilds. Use the REV-03 declared-input manifest format and record unavailable or non-hermetic inputs; a cache hit requires the applicable REV-06 eligibility checks.

- [ ] **BLD-07 Make rebuilds incremental and reproducible.** Cache by complete build inputs, invalidate changed headers and flags, and verify artifact reproducibility or record unavoidable differences.

- [ ] **BLD-08 Add continuous build checks.** Run meaningful native/Wasm compatibility and artifact checks on supported targets; keep compiler-tooling builds separate from fast runtime rebuilds.

## ACT Actor runtime and explicit frames

**Milestone:** M1. **Major prerequisites:** BLD.

**Completion gate:** Bounded actors execute, yield, cancel, and exchange messages without unbounded queues or persisted pointers.

- [ ] **ACT-01 Specify the actor state machine.** Define creation, runnable, waiting, suspended, cancelling, failed, and completed states plus legal transitions and supervision behavior.

- [ ] **ACT-02 Define resumable actor frames.** Store code version, schema version, continuation state, mailbox position, pending operation IDs, and capability handles as explicit data. Pin the task definition, plan snapshot, attempt, and resolved input manifest; use an explicit transition when adopting newer task or code revisions.

- [ ] **ACT-03 Implement bounded mailboxes.** Set count and byte limits, ordering rules, overflow behavior, and backpressure for producers. Reuse MSG delivery classes and bounded control/progress handling; make acceptance and overflow visible without silently dropping required commands.

- [ ] **ACT-04 Build the scheduler.** Start with a simple event-driven scheduler; define fairness, work budgets, wakeups, and yield points before adding worker threads. Route language analysis as bounded cancellable jobs through LNG-05 worker ownership and cache rules; expensive parsing or project indexing must not monopolize the agent scheduler.

- [ ] **ACT-05 Handle asynchronous completions.** Correlate model/tool results with operation IDs and actor generations; reject stale or duplicate completions according to explicit rules. Use MSG correlation and causal identifiers, revocable reply routes, and distinct accepted versus completed outcomes.

- [ ] **ACT-06 Implement deadlines and cancellation.** Propagate cancellation through child actors and host operations; release owned resources and settle pending work consistently.

- [ ] **ACT-07 Account for memory and resources.** Track frames, mailboxes, context, buffers, and active operations per actor and per execution group; enforce quotas through the appropriate host.

- [ ] **ACT-08 Add actor supervision and subagents.** Support parent-child relationships, bounded spawn, restart policies, failure propagation, result collection, and parent cancellation. Express delegation and task/result joins through MSG lifecycle contracts with explicit deadline and stale-generation behavior.

- [ ] **ACT-09 Validate concurrency boundaries.** Make shared-memory access explicit if threads are introduced; document that logical actors do not isolate arbitrary native C memory corruption.

## MSG Subagent messages and conflict coordination

**Milestone:** M1 envelope and lifecycle, M2 durable delivery, and M4 conflict integration. **Major prerequisites:** FND, ACT, OBJ, and SEC interface decisions; persistence integrates through STA and TDB.

**Completion gate:** Subagents delegate work, exchange results, and resolve stale or conflicting proposals through one typed protocol whose authority, causality, delivery, cancellation, and recovery rules are observable and tested.

This workstream defines shared protocol semantics. Mailbox scheduling stays in ACT, persistent transitions and effects stay in STA/TDB, and semantic reconciliation stays in TXN. Queries, work requests, facts, and proposals can share an envelope while retaining different guarantees. Reliable delivery alone does not establish that a proposal is compatible with current code.

Each state-changing request names the relevant versions and expected state. The authoritative receiver validates the operation and records its outcome; peers exchange proposals and evidence within their granted scope. An event claiming a commit is valid only from the authority that owns that commit. Natural-language explanations can accompany typed payloads without changing their privileges.

A useful initial scenario has two subagents working from one contract revision: one candidate commits a change, affected work receives an invalidation notice, and a stale proposal receives a durable conflict result. A resolver uses the retained evidence and submits a new proposal against the current revision. The same exchange remains understandable after a restart or context reset; commit checks cover missing notifications.

- [ ] **MSG-01 Specify the shared message vocabulary and envelope.** Define query, command, and fact/event classes plus protocol-specific payloads such as delegate, propose edit, resolve conflict, result, and cancel. Carry message/request identity, protocol/schema version, causation/reply links, task/transaction IDs, and object snapshot or revision references. Specify received, accepted, running, completed, rejected, cancelled, and unknown outcomes where applicable; a delivery receipt never substitutes for a commit result. Task-related messages must carry the task definition revision and attempt ID; replies identify their input snapshot and result evidence rather than targeting an unqualified current task. LNG requests and replies include analysis capability, workspace snapshot, provider/configuration revision, worker generation, and completeness so late or partial facts cannot silently become current.

- [ ] **MSG-02 Define routing authority identity and causal order.** Use runtime-authenticated actor references with incarnation/generation and scoped send/reply capabilities. Keep payload text separate from authority metadata, validate fact publishers, and use revocable reply routes for timed-out requests. Specify per-sender/per-conversation ordering within an incarnation, explicit causal links across senders, and commit ordering at the object/transaction authority; avoid relying on a global arrival order.

- [ ] **MSG-03 Implement durable inbox transition and outbox processing.** For durable commands, atomically record the input/deduplication receipt, the permitted actor/object/protocol transition, and outgoing message intents in the chosen local transaction. Dispatch from the outbox with retry and stable operation IDs. Retain receipts through the supported retry horizon and reject stale generations after expiration. Scope the guarantee to local state; reconcile external effects separately. Ephemeral progress messages have explicit weaker guarantees.

- [ ] **MSG-04 Specify subagent request and cancellation lifecycles.** Define bounded task delegation, acceptance, progress, result, failure, parent-child supervision, deadline handling, and result joins. Model timeout as potentially unknown completion until reconciled; specify which transition wins when cancellation races with commit. Prevent a restarted or cancelled actor's late result from silently replacing current work, and preserve durable task status for a fresh context. Apply REV-04 completion semantics to child joins: each accepted result must satisfy the revision and criteria requested by that parent attempt.

- [ ] **MSG-05 Express edit conflicts through the same protocol.** Send edit proposals with exact read sets and versioned evidence; return accepted, stale, rejected, conflict, or committed outcomes from the authority that owns the transition. Store a conflict as an inspectable object referencing base/current/proposed versions, dispatch reconciliation as a normal task, and revalidate the resolution before commit. Define separately how contradictory task goals, ownership disputes, and code-semantic conflicts are decided.

- [ ] **MSG-06 Implement bounded subscriptions and model wakeups.** Route changes by object, task, or contract dependency rather than broadcasting all conversations. Give progress coalescing, durable commands, and cancellation/control bounded policies and fairness; prevent blocking sends from holding transaction locks. Let deterministic runtime handlers process receipts, retries, and invalidations, invoking a model only when reasoning is needed. Measure context/token cost and handle delayed or missed notifications through authoritative revalidation.

- [ ] **MSG-07 Generate C message types and protocol validators.** Define a versioned schema that can generate C payload types, encoders/decoders, validation code, and allowed protocol-transition tables. Keep portable wire representations independent of native pointers, padding, or compiler-owned objects. Link message contract changes into the AST/dependency index, define compatibility/migration rules, and reject unsupported protocol versions during actor handoff.

- [ ] **MSG-08 Validate transports failures and coordination cost.** Run the same protocol fixtures over in-process/native IPC, browser worker, and VM bridges as each becomes available. Inject duplicate/lost/delayed/out-of-order deliveries, receiver crashes, slow consumers, revoked reply routes, stale object revisions, and cancellation races. Verify bounded memory, single accepted local transitions per operation, recoverable conflicts, and traceable outcomes; measure end-to-end useful throughput and model wakeups. Keep distributed cross-host transport as a later extension unless a concrete use case requires it.

Design precedents to examine are [Erlang process ordering and scoped reply aliases](https://www.erlang.org/doc/system/ref_man_processes.html) and [Temporal queries signals and updates](https://docs.temporal.io/encyclopedia/workflow-message-passing). They inform the protocol; they are not required runtime dependencies or proof that this harness provides the same guarantees.

## HST Host capabilities and model tools

**Milestone:** M1. **Major prerequisites:** BLD.

**Completion gate:** The same core completes the selected useful task through explicit asynchronous host capabilities.

- [ ] **HST-01 Specify the host capability interface.** Define async network, storage, time, randomness, tool execution, logging, and cancellation contracts for native and browser hosts.

- [ ] **HST-02 Implement one model adapter.** Support streaming, structured tool requests, failures, retry limits, and usage accounting; keep model-provider specifics outside the actor scheduler.

- [ ] **HST-03 Harden stream and message parsing.** Handle partial input, oversized frames, malformed JSON or protocol data, invalid Unicode where relevant, and disconnects with bounded memory.

- [ ] **HST-04 Build tool dispatch and validation.** Validate request schemas and granted capabilities before dispatch; give every request a durable identity and structured result. Expose MD document tools with revisioned prompt/schema contracts and actionable validation failures. Completion requests must include the documentation evidence required for their task or change class. Dispatch structural queries and edit proposals according to LNG capability declarations. Language-server edits and commands must cross the same broker validation and authority boundary as model tools.

- [ ] **HST-05 Implement authenticated transport.** Use maintained TLS/HTTP facilities and explicit credential routing; document bundled dependencies and avoid embedding provider secrets in browser artifacts.

- [ ] **HST-06 Create a controlled model and tool backend.** Supply reproducible responses, delays, errors, and timeouts for scheduler, replay, recovery, and throughput experiments. Add controlled outputs that omit required sections, cite stale nodes, or request completion with missing documentation to verify enforcement independently of model cooperation.

- [ ] **HST-07 Define capability revocation and cleanup.** Track resource owners, revoke access when required, and specify what cancellation or component unloading can actually undo.

- [ ] **HST-08 Set context and cost budgets.** Bound retained context, tool output, retries, parallel model requests, and child-agent spending; expose truncation and compaction decisions.

## STA Durable state and effect journal

**Milestone:** M2. **Major prerequisites:** ACT, HST.

**Completion gate:** A checkpoint plus journal restores a compatible actor state and reconciles in-flight effects without blind retries.

- [ ] **STA-01 Specify the event and checkpoint formats.** Version actor events, messages, operation records, and checkpoints; define validation, compatibility, and maximum sizes. Include MSG protocol versions, message identity, sender incarnation, causal/reply links, and the durability class. Pin the task/plan/code/schema and input manifest needed to interpret a checkpoint; replay retains original evidence and does not confer present-day authority.

- [ ] **STA-02 Implement durable append and recovery.** Choose commit/fsync semantics; recover interrupted tails, detect corruption, and test process loss at write boundaries.

- [ ] **STA-03 Serialize frames and mailboxes.** Use stable IDs and values rather than raw pointers, native stack frames, file descriptors, or compiler-owned AST objects.

- [ ] **STA-04 Record effect intent and settlement.** Journal requested, dispatched, completed, failed, and uncertain outcomes so recovery can distinguish what is known. Persist inbox deduplication, the applicable actor/object transition, and outgoing message intent in one supported local transaction; delivery and external effects retain their own receipts.

- [ ] **STA-05 Implement duplicate suppression and reconciliation.** Use idempotency keys when external systems support them; reconcile uncertain outcomes and require an explicit policy for non-idempotent operations.

- [ ] **STA-06 Capture consistent checkpoints.** Coordinate frames, mailbox positions, code versions, journal offsets, and capability references at defined safe points.

- [ ] **STA-07 Implement schema migrations.** Validate migration input/output, retain the original state, and specify whether rollback uses an old checkpoint or a reversible migration.

- [ ] **STA-08 Define retention and replay boundaries.** Separate reproducible local computation from external effects and model nondeterminism; retain needed artifacts and cap history growth.

## TDB Turso C integration and compiler fact storage

**Milestone:** M1 integration prototype, M2 persistence and recovery, and M3 through M4 compiler/transaction integration. **Major prerequisites:** BLD and OBJ authority/schema decisions; integrate with ACT, HST, STA, CMP, TXN, and SEC as those components become available.

**Completion gate:** The C broker can query a consistent code/object snapshot, commit validated changes without stale dependency acceptance, and recover acknowledged state under the stated durability policy. Runtime footprint, asynchronous behavior, and supported host profiles are measured.

Turso's SDK kit documents a C ABI with explicit ownership and caller-driven I/O. The database engine is implemented in Rust. This plan uses the C interface from the harness and measures the linked engine as a dependency. Turso Database and libSQL are separate projects; pinning the selected engine and interface is part of TDB-01. [Turso SDK kit](https://github.com/tursodatabase/turso/blob/main/sdk-kit/README.md) · [Turso Database](https://github.com/tursodatabase/turso)

The compiler produces C semantic facts; the database stores their revision and configuration provenance and supports bounded relationship queries. Code edits still pass compiler/contract checks and the object broker. A database row or transaction cannot by itself establish that a C change preserves behavior.

The first useful queries should answer which candidates read a replaced contract, which known callers or layout consumers need revalidation, and which running actors/builds/checkpoints refer to an affected code version. Results must carry their analysis coverage and snapshot identity.

- [ ] **TDB-01 Pin the Turso engine and C interface.** Select an exact tursodatabase/turso revision and supported C ABI route, starting with sdk-kit/turso.h. Distinguish Turso Database from libSQL and its C bindings. Record API/ABI, transaction mode, platform, build, linking, and stability requirements before adopting features.

- [ ] **TDB-02 Implement a narrow C storage adapter.** Wrap open/connect/prepare/bind/step/finalize/close and status ownership behind the harness storage interface. Verify borrowed row-value lifetimes, error cleanup, thread/connection ownership, cancellation, and shutdown; copy data before the underlying statement invalidates it.

- [ ] **TDB-03 Design the versioned object and compiler schema.** Store immutable object revisions and source payload references, analysis generations, symbols/types/edges/contracts, observed dependencies, edit proposals, actor/event records, and activation/artifact references. Key compiler facts by source snapshot, build configuration, compiler version, and analysis version. Publish only complete analysis generations and preserve explicit unknown relationships; raw Clang AST memory is not a durable schema. Add inbox/outbox records, protocol-instance state, reply/correlation links, subscriptions, and deduplication receipts with retention policies. Implement REV records for task definitions, plan membership and dependency edges, attempts, input manifests, accepted evidence/events, snapshot commits, and conditional head generations. Keep immutable records distinct from mutable indexes and status projections. Add Markdown document/node revisions, ordered containment, typed authored relationships, derived extraction provenance, documentation impact decisions, and retrieval generations. Persist normalized records and source references rather than parser-owned pointers; share REV identities with the C symbol graph. Store LNG pack manifests, namespaced language node kinds, normalized facts, exact source mappings, analysis completeness, and provider/configuration provenance. Cache parser-owned trees outside the durable schema and import only selected normalized facts or versioned artifact references.

- [ ] **TDB-04 Integrate database progress with actors.** Drive the selected C ABI's asynchronous I/O through bounded broker operations that yield and resume without busy-spinning or blocking unrelated actors. Keep database handles inside the trusted broker, bind results to stable operation IDs, and define cancellation/restart semantics without serializing live statement pointers.

- [ ] **TDB-05 Implement short optimistic commit transactions.** Retain immutable input revisions while models and compilers run outside open database transactions. At publication, atomically revalidate the relevant read/dependency set and write new revisions, operation receipts, and publication intents. Test same-object races, cross-object write skew, stale analysis, conflict retries, and conditional updates under the pinned isolation mode; concurrent writes alone do not establish semantic serializability. For durable message handling, commit the input receipt, accepted local transition, and outbox records together; perform model calls and network delivery outside the transaction. Use REV-05 to publish a plan and its coordinated task revisions together; reject stale completion or policy assumptions as well as stale source reads.

- [ ] **TDB-06 Connect database durability to recovery and artifacts.** Define commit acknowledgment, journal/checkpoint configuration, schema migrations, and crash recovery for the broker. Use durable publication intents or an equivalent reconciliation protocol for Git trees and external artifact storage; do not assume a SQL transaction atomically commits filesystem writes, network effects, or Git refs. Retain compatible fallback state during schema changes.

- [ ] **TDB-07 Preserve authority and support both host profiles.** Grant models typed broker operations instead of arbitrary SQL or database handles. Keep the database file, journal/sidecars, and writable connections outside candidate authority. Validate native C integration and a separate browser-compatible storage adapter or broker path; do not assume the native ABI is directly interchangeable with a Wasm package.

- [ ] **TDB-08 Benchmark and validate the integration.** Measure cold engine build, incremental harness relink, bundled size, memory/cache use, graph-query latency, write contention, actor responsiveness, snapshot retention, and history growth. Inject interrupted commits and broker restarts. Exercise the pinned WAL/MVCC mode and compare an appropriate baseline; record the result before final backend selection.

## LNG Additional languages and analysis adapters

**Milestone:** M0 interfaces and support policy, a bounded M1 syntax prototype after the base loop, M3 semantic workers and graph integration, M4 validated concurrent edits, and M6 measured language profiles. **Major prerequisites:** BLD, REV, OBJ, HST, and MSG contracts; integrate CMP, MD, TDB, TXN, SEC, and WEB. C and Markdown remain the initial supported design targets; all additional languages below are proposed, unimplemented coverage.

**Completion gate:** For every language/version and tooling surface included in the target contract, the adapter provides the complete inventoried representation and operations through the C interface: granular named fields, lexical detail, builders, traversal/paths, transformations, source mappings, emission, and required semantic services. All omissions remain visible implementation gaps; preserving an unsupported node opaquely prevents data loss but does not satisfy its inspection/editing requirement. Representative Markdown/JS/TS edits are milestone evidence, not proof of complete coverage. Require inventory-wide conformance, round-trip/edit checks, revision/conflict checks, and resource evidence before marking the contract complete. Semantic uncertainty remains explicit where the underlying problem cannot be fully resolved.

The required product is a granular typed syntax and transformation SDK exposed through C, backed by language-specific trees and providers. The C broker owns identities, revisions, capabilities, scheduling, facts, and commit decisions. Babel's node schemas/builders/traversal and markdown-it's extensibility are reference capabilities to evaluate. Tree-sitter can expose fine syntax and remains useful as an optional backend, but its presence alone does not meet this SDK contract. Compiler APIs, language servers, and imported indexes contribute additional semantic evidence. Preserve exact source separately from semantic and abstract syntax representations.

| Capability | Proposed implementation | Permitted conclusion |
| --- | --- | --- |
| Preserve source | Exact bytes and token/trivia or source-map substrate | Unchanged source can remain byte-identical when the edit path supports it |
| Inspect granular syntax | Versioned language-specific node schemas and named fields | Each supported construct and field can be queried with explicit unknown cases |
| Construct and traverse | Generated C accessors/builders/visitors plus provider path adapters | Typed structural manipulation within the declared schema and ownership rules |
| Resolve and analyze | Scope/binding services and compiler or checker adapters | Provider-specific reference/type facts for the named project configuration |
| Transform and emit | Validated recipes, source patches or explicit code generation | A candidate source change with preserved or explicitly regenerated regions |
| Validate | Parse/schema/type/build/test/contract checks selected by policy | Evidence for the checks actually executed |
| Inspect IR | Optional language/toolchain adapter | Namespaced IR artifacts and available source mappings |

Each request names workspace/source snapshot, language and dialect, pack/provider/configuration revisions, capability, resource budget, and request identity. Replies carry analysis generation, source mappings, diagnostics, completeness, unresolved regions, and immutable fact or change-set references. Proposed operations include parse, inspect_schema, get_field, visit, build_node, resolve_binding, propose_edit, emit, and validate. Field roles, optional versus absent values, lists, and language-specific variants remain explicit. Batch operations and selected subtrees cross provider boundaries rather than copying the entire tree per actor. This is an interface sketch, not an implemented API.

**Proposed rollout:** Define the complete target-language and reference-tooling contract first, with an inventory of node variants, fields, tokens/trivia, extensions, traversal, builders, scopes, transformations, emission, and semantic services. Use concrete Markdown and JS/TS operations with pinned markdown-it and Babel implementations to start differential fixtures, then expand them across that inventory. Prototype embedded JS and native implementations behind the same C contract. Generate schema/accessor/visitor support toward the complete contract; early subsets remain explicitly incomplete milestones. Add project-aware TypeScript checks and other languages in sequence without reducing their final requirements to simplify implementation.

| Language family | First syntax or structural path | Deeper adapter to evaluate |
| --- | --- | --- |
| JavaScript TypeScript TSX | Babel parser/types/traverse/generator reference; evaluate embedded JS and native Oxc adapter | TypeScript compiler or checker for project-level type evidence; no assumption that Babel-compatible shapes imply plugin compatibility |
| Python | LibCST-style typed, formatting-aware refactoring adapter | Checker/provider such as Pyright plus project environment; dynamic behavior remains qualified |
| Rust | Evaluate syn for typed construction/visitors/folds and Rowan-based lossless syntax infrastructure | Optional rust-analyzer/compiler facts for resolution and validation; syn and Rowan alone do not provide full project semantics |
| Go | Grammar and module/import extraction | gopls with pinned workspace and build configuration |
| C++ | Grammar where useful plus the existing compiler boundary | Extend the Clang worker for templates, configuration and C++ semantics |
| JSON TOML YAML | Exact dialect parser and structured keys/values | Schema and application configuration validation, with dialect-specific meaning |
| HTML CSS and templates | Multiple syntax trees with host/embedded source mappings | Framework-specific resolution where needed |
| SQL shell and Nix | Dialect-specific syntax packs | Schema, expansion or evaluation inputs and explicitly authorized validators |

- [ ] **LNG-01 Define the shared C analysis contract.** Specify opaque generation-checked handles, ownership, allocation, errors, cancellation, budgets, asynchronous replies, source spans, and capability discovery. Distinguish syntax, structural extraction, symbol resolution, types, effects, transformations, validation, and IR. Let adapters expose namespaced extensions without flattening language semantics. Unsupported, partial, stale, and failed analysis are distinct results; no capability flag alone proves a specific analysis complete. Specify per-language node/field schemas, discriminants, optionality, list invariants, builders, visitors, parent/path navigation, and scope/binding hooks. Generate repetitive C interfaces and validation tables from versioned schema inputs where feasible; this does not generate parsing, semantic analysis, or correct printing automatically. Make a complete field-by-field and operation-by-operation inventory for each target language/version, including uncommon constructs, error nodes, syntax extensions, and mixed-language forms. Keep syntax completeness, source fidelity, tooling behavior, and semantic knowledge as separate dimensions. Every deliberate abstraction must retain access to the underlying detail.

- [ ] **LNG-02 Specify versioned language packs.** Include language/dialect identity, grammar ABI and source revision, external scanner, query and extraction recipes, edit recipes, source-map rules, licenses, compatible hosts, provider dependencies, and fixture versions. Keep parser-generation tooling separate from shipped parser runtime requirements. Pin and verify pack provenance; candidate-supplied native code does not load into the authoritative broker. Pack updates invalidate affected analyses and follow the existing staged validation process. Include the rich node schema, supported visitor/transform APIs, plugin compatibility surface, emitter behavior, and reference fixtures. Unknown fields/variants must be retained opaquely or rejected explicitly, never silently dropped during conversion. Maintain a versioned completeness ledger linking every required construct and operation to implementation, tests, current gaps, and upstream changes. Backend limitations create pending work; they do not automatically redefine the contract.

- [ ] **LNG-03 Prototype rich JS tooling behind the C interface.** Pin the needed markdown-it and Babel parser/types/traverse/generator packages and chosen plugins. Establish behavior in a reference worker, then test a bundled QuickJS embedding with a narrow host API, per-worker ownership, memory/time limits, and no broker-write access. QuickJS's distributed Babel build establishes feasibility of the route, not compatibility of these exact packages. Measure package/runtime/AST/bridge cost and bytecode portability constraints; isolate faults and account for all bundled code. Compare a bounded Tree-sitter syntax backend only against the capabilities it actually provides.

- [ ] **LNG-04 Define shared graph facts and identity mappings.** Normalize only useful concepts such as file, declaration, reference, import, call site, contract, generated artifact, and documentation link; retain language-native node kind and provider payload. Record source/target revisions, configuration, producer, coverage, and whether a fact is syntactic, resolved, observed, or inferred. Names and byte ranges alone do not establish durable symbol identity. Represent FFI, schema-generated clients, and RPC relationships through explicit adapters/evidence rather than spelling matches. Keep the complete supported typed tree available behind the adapter; normalized graph facts are an index, not a replacement that discards operators, arguments, annotations, or extension fields. Named-field revisions can narrow edit conflicts, while semantic read/dependency sets still govern whether changes commute.

- [ ] **LNG-05 Schedule isolated reusable analysis workers.** Reuse bounded worker pools and caches keyed by compatible workspace, snapshot, language, and configuration; avoid one heavyweight language server per agent. Provide read-only input projections, controlled dependency access, request generation fences, deadlines, and restart recovery through ACT/MSG. Keep analysis outside open database transactions and isolate grammar scanners, plugins, macros, and build scripts as required by SEC. Denied project execution must produce explicit loss of analysis capability.

- [ ] **LNG-06 Build the language-server adapter.** Negotiate and pin the protocol/capabilities, map document identities and versions to harness revisions, and convert byte positions to the negotiated character encoding correctly. Bind requests to a consistent workspace/overlay generation; verify provider readiness and reject replies whose source context cannot be established. Convert returned edits into broker proposals, including file operations; server commands and apply-edit requests never bypass authority. Standard LSP operations supply only the information they expose, so full typed trees or IR need other adapters.

- [ ] **LNG-07 Evaluate native rich syntax and semantic providers.** Compare Oxc's JS/TS AST, generated builders/visitors, and scope information through a purpose-built C ABI wrapper against the Babel reference operations. Treat schema conversion and plugin compatibility as separate work; no existing drop-in C binding is assumed. Evaluate syn/Rowan for distinct Rust syntax needs and LibCST for Python refactoring as workloads require. Keep ownership, arenas, exception/panic boundaries, provider dependencies, and unsupported nodes explicit. Use TypeScript or other compilers for deeper project semantics and optional SCIP indexes for navigation. Invalidate on configuration and dependency changes as well as source edits.

- [ ] **LNG-08 Support embedded languages and generated source.** Model Markdown fences, HTML scripts/styles, template regions, and selected embedded SQL as child analysis units with pinned host revisions and exact bidirectional mappings where possible. Handle indentation stripping, escapes, discontinuous ranges, and synthetic wrappers explicitly. A snippet may be syntactically useful but semantically incomplete. Map proposed edits back only when unambiguous; parse outer and inner documents again, and preserve generator provenance instead of editing derived output as its source of truth.

- [ ] **LNG-09 Implement language-specific edit recipes and validation.** Begin with bounded structural operations and provider-assisted renames where supported. Each proposal carries exact source preconditions, observed dependencies, intended effects, recipe/provider revisions, and required checks. Reparse and run the applicable schema/type/build/test/contract validation on the combined candidate, then use TXN publication checks. Handle shadowing, overloads, macros, reflection, dynamic dispatch, and unknown dependencies conservatively; a successful parse does not prove the edit preserves behavior. Operate on named fields and validated language-specific structures. Preserve comments, whitespace, literal spelling, delimiters, and precedence where the chosen source-edit path promises it; code generation that reformats content must report that behavior. Invalidate or rebuild scope/binding metadata after transformations. AST-schema validity, source fidelity, and program behavior are distinct checks. Lossless inspection and unchanged-region preservation are required final capabilities. An explicit full-regeneration operation may reformat source, but its existence does not substitute for precise source-preserving edits.

- [ ] **LNG-10 Compare rich native and browser execution profiles.** Evaluate actual JS tooling in a native QuickJS-backed worker and a browser JS Worker reached through the C/Wasm host bridge; compare a same-engine Wasm profile or native C-ABI provider only when useful. Verify exact package, module, plugin, and host-API compatibility. Keep the C core and revision protocol stable across profiles; expose reduced capability when a provider is absent. Measure the entire bundle, runtime heap, live ASTs, bridge copies, startup, and concurrent workloads. If every implementation must be pure C, record the required port/development scope instead of relabeling an embedded JS or Rust dependency.

- [ ] **LNG-11 Define complete rich tooling acceptance coverage.** Inventory the full target Markdown and JS/TS syntax, fields, extensions, builders, visitors, path/scope APIs, transformations, and emission behaviors against pinned reference versions. Seed fixtures with links, fences, imports, destructuring, optional chaining, JSX, types, and binding-aware renames, then cover every inventory entry and meaningful interaction. Test lexical fidelity and semantics separately from tree equivalence. Report partial milestones accurately and keep missing capabilities open until implemented; apply the same complete-contract process to subsequent languages.

- [ ] **LNG-12 Validate correctness concurrency and resource cost.** Test incremental/full-parse equivalence, syntax errors, Unicode coordinate conversion, language and configuration changes, grammar upgrades, embedded mappings, stale server results, partial indexes, rename ambiguity, worker crashes, and cancellation. Verify semantic edits and concurrent conflicts against meaningful language fixtures; include AST/schema uncertainty in expected outcomes. Measure cold/warm parsing and semantic analysis, peak memory, disk/cache growth, rebuild time, and multi-agent contention on native and browser profiles. Compare pinned reference and candidate outputs for supported constructs without requiring unrelated AST formats to be byte-identical. Add unknown-node preservation, plugin/rule-order changes, invalid builder fields, stale visitor/path handles, shadowed names after transformation, minimal source edits, and cancellation inside hosted tooling. Measure end-to-end edits and AST bridge traffic, not parser speed alone. Tie validation to the completeness ledger: detect silently dropped fields, lossy adapter conversions, unsupported constructs disguised as complete support, and changed behavior across backend upgrades. Extend fixtures and differential checks across the full inventoried contract; a few successful demos cannot close coverage gaps.

## CMP C source AST and compiler IR

**Milestone:** M3. **Major prerequisites:** BLD.

**Completion gate:** Every semantic query and structural edit names a source revision and build configuration, with explicit analysis limits.

- [ ] **CMP-01 Choose the compiler integration boundary.** Prototype libclang inspection and a separate LibTooling worker where deeper C++ APIs are needed; compare capabilities, size, startup, and maintenance cost. Implement the C compiler adapter behind LNG's common query, provenance, edit-proposal, and validation contracts while retaining its richer C-specific results.

- [ ] **CMP-02 Ingest compilation configuration.** Track compile commands, include paths, defines, generated headers, target ABI, and supported conditional configurations.

- [ ] **CMP-03 Index tokens macros and source locations.** Preserve source text, comments, spelling versus expansion locations, include relationships, and inactive-configuration limitations.

- [ ] **CMP-04 Build the typed symbol index.** Index declarations, definitions, references, types, linkage, and layouts across translation units; define identities and rename/move tracking. Persist selected stable compiler facts in TDB-03, keyed by source revision and analysis configuration; retain compiler-owned AST pointers only inside their owning process.

- [ ] **CMP-05 Implement structural edit operations.** Start with explicit operations such as replace function body, rename symbol, and change declaration; enforce revision and content preconditions and preserve unrelated text. Submit mutations of managed C objects through the object broker and validate a lossless source representation plus its revision-specific compiler view.

- [ ] **CMP-06 Build dependency and impact queries.** Track callers, callees, type/layout consumers, includes, and generated inputs; mark unresolved indirect calls and alias relationships. Resolve typed links between C symbols/contracts and Markdown documentation or plan nodes through MD-04, keyed to the same source/build snapshot. Symbol mentions alone do not establish a dependency.

- [ ] **CMP-07 Connect AST analysis to control flow and IR.** Expose selected control/data-flow and LLVM IR analyses with provenance; document optimization effects and incomplete source mappings.

- [ ] **CMP-08 Link executable failures to source versions.** Resolve debug information and build IDs into the exact source snapshot, symbol, and available IR context for a failure.

- [ ] **CMP-09 Implement incremental invalidation.** Reparse affected translation units after source, header, flag, or generated-input changes; prevent cross-revision cache contamination. Publish each completed analysis generation atomically and make queries name the matching source and configuration snapshot. Expose precise analysis provenance and conservative impact edges to REV-06; incomplete AST or IR knowledge must not authorize evidence reuse. Share source/configuration invalidation rules with LNG; syntactic changed ranges alone are insufficient to bound semantic impact.

- [ ] **CMP-10 Sandbox compiler workers and bound analysis.** Treat source, plugins, and build scripts as untrusted when appropriate; apply limits and expose timeouts or incomplete analysis rather than invented certainty. Apply the same worker boundary to language servers, grammar external scanners, compiler plugins, and project-triggered code generation; report capability loss when required execution is disallowed.

- [ ] **CMP-11 Prototype AST generated actor frames.** After the explicit frame API works, evaluate lowering selected C functions at declared yield points into resumable frames. Preserve stable continuation/schema identities and reject unsupported live pointers or resources; keep this experiment outside the first demo.

- [ ] **CMP-12 Define controlled IR transformations.** Version transformation recipes and compiler inputs alongside source; validate ABI, state, and behavior after a pass change. Treat optimized IR as a derived artifact rather than assuming it can round-trip to the original C.

## CTR Contracts effects and component lifecycle

**Milestone:** M3. **Major prerequisites:** ACT, HST, CMP.

**Completion gate:** The harness can inspect and validate declared component dependencies, message schemas, and resource ownership.

- [ ] **CTR-01 Define component descriptors.** Declare provided/required services, message schemas, owned state, resources, supported code/schema versions, and capability requirements.

- [ ] **CTR-02 Define ownership contracts.** Represent copying, borrowing, transfer, lifetime, and retention rules at actor and tool boundaries; choose enforceable conventions for the initial C API.

- [ ] **CTR-03 Define effect declarations.** Classify pure/local computation, filesystem changes, network requests, and other host-mediated effects; distinguish declared, observed, and inferred behavior.

- [ ] **CTR-04 Validate reactive dependencies.** Compute activation/deactivation order and detect missing providers, dependency cycles, and incompatible contracts.

- [ ] **CTR-05 Implement resource lifecycle tracking.** Tie registrations, timers, subscriptions, and handles to an owner; test acquisition failure and cleanup ordering.

- [ ] **CTR-06 Link descriptors to source and runtime evidence.** Generate or validate metadata against code where possible; record where a declaration still relies on author correctness or runtime checking.

- [ ] **CTR-07 Define unknown-analysis behavior.** Conservatively expand affected validation or serialize changes when contracts cannot be established; never treat an incomplete graph as a correctness proof.

## GIT Source history and artifact versioning

**Milestone:** M2. **Major prerequisites:** BLD.

**Completion gate:** A candidate and each activated version resolve to retained source, build inputs, artifacts, and validation evidence.

- [ ] **GIT-01 Integrate libgit2 behind a narrow interface.** Implement repository initialization, object reads/writes, commits, branches, diffs, and revision resolution with explicit error handling.

- [ ] **GIT-02 Define version namespaces and lifecycle.** Represent draft, built, validated, trial, active, failed, and retired candidates; distinguish accepted source from active execution.

- [ ] **GIT-03 Create immutable candidate snapshots.** Store complete source trees and manifests before compilation; build against a stable view and retain the parent revision. Derive managed source files from exact object revisions and record the projection manifest; define one authoritative commit point for object state and Git publication.

- [ ] **GIT-04 Implement conditional publication.** Update the intended reference only if its expected parent still matches; use a coordinator and document the exact atomicity and crash guarantees.

- [ ] **GIT-05 Version artifacts and evidence.** Keep binary/Wasm hashes, build manifests, contracts, migrations, test-suite identity, and results associated with each candidate. Link each materialized source tree to its object snapshot, serializer version, and any structural transformation recipe. Map task/plan snapshots and run manifests to the associated candidate and evidence; share REV identifiers across database and Git exports without creating competing writable authorities.

- [ ] **GIT-06 Preserve fallback history.** Keep known-working artifacts and checkpoints outside candidate write authority; prevent candidate edits or garbage collection from deleting required recovery objects.

- [ ] **GIT-07 Design storage retention and maintenance.** Track reachable versions and shared blobs, protect active/trial/fallback references, and measure physical as well as logical storage growth. Use the shared REV-08 root and pin registry so active tasks, in-flight messages, validation evidence, and recovery generations remain reachable.

## TXN Concurrent edits and conflict management

**Milestone:** M4. **Major prerequisites:** GIT, CMP, CTR.

**Completion gate:** Parallel edits are either validated against current dependencies and published, or returned with a concrete conflict or stale-assumption report.

- [ ] **TXN-01 Define the edit transaction protocol.** Include base revision, observed inputs, intended changes, contracts, candidate artifacts, validation evidence, and transaction state. Carry broker-issued read receipts and authenticated actor scope; recheck revisions atomically when committing, including during conflict resolution. Carry edit proposals and decisions as MSG protocol messages referring to immutable transaction objects and the exact observed dependency revisions.

- [ ] **TXN-02 Give each actor a stable working snapshot.** Keep private writes separate; prevent actors from reading partially published peer changes or mutating each other's candidate trees.

- [ ] **TXN-03 Track observed and inferred dependencies.** Record revision-bound object reads, approved file reads, semantic queries, contract reads, and inferred impact; invalidate cached agent context when its source assumptions change.

- [ ] **TXN-04 Expose edit intent and overlap notifications.** Publish intended symbols/contracts and notify affected actors early; define advisory leases without making declarations the sole correctness mechanism. Publish targeted invalidation events through MSG subscriptions; final commit validation remains authoritative if notifications are delayed or absent.

- [ ] **TXN-05 Detect textual structural and contract conflicts.** Separate overlapping text, symbol/layout changes, stale dependency reads, and incompatible ownership/message/effect assumptions. Include Markdown node edits, moves, reference-definition changes, and stale documentation assumptions; disjoint byte ranges can still affect the same parsed structure or dependency. For additional languages, attach LNG capability and completeness to conflict reports; unresolved names, generated code, dynamic dispatch, or unsupported cross-language edges remain explicit uncertainty.

- [ ] **TXN-06 Build optimistic validation and rebase.** Recheck changed dependencies, rebuild combined candidates, rerun affected validation, and retry publication against the current parent. Revalidate the combined Markdown parse, typed links, and MD documentation obligations; coupled code/document revisions publish as one intended snapshot when consistency requires it. LNG edit recipes and server-proposed changes must be revalidated against the combined project snapshot, applicable language checks, generated artifacts, and documentation obligations.

- [ ] **TXN-07 Create reconciliation tasks.** Provide both intents, base/current/candidate diffs, impacted symbols, and failing evidence to a resolving actor; preserve rejected proposals and provenance. Use the same request/reply and durable task protocol as other subagent work, and require a resolving result to pass a fresh commit check. Version the reconciliation task's own inputs and acceptance criteria. A plan merge must validate dependency edges and cycles, and cannot transfer a completed checkbox between incompatible task revisions.

- [ ] **TXN-08 Handle contention and failures.** Bound retries, avoid starvation, recover abandoned transactions, and serialize high-contention or uncertain changes.

- [ ] **TXN-09 Validate semantic conflict fixtures.** Include header-layout versus serializer changes and enqueue copy-versus-borrow changes; show which conflicts are detected statically and which need runtime evidence.

## VFS Workspace views and FUSE

**Milestone:** M5. **Major prerequisites:** GIT, TXN.

**Completion gate:** Existing tools operate on isolated revision views, and filesystem writes become active only through explicit transaction publication.

- [ ] **VFS-01 Define a backend-neutral workspace API.** Specify snapshots, private writes, reads, deletes, renames, commit, discard, and revision lookup independently of FUSE. Classify managed objects, their read-only file projections, and ordinary writable scratch content; specify explicit import and materialization operations.

- [ ] **VFS-02 Implement the initial private workspace backend.** Use isolated directories/worktrees or overlays for the first prototype; record whether disk blocks are copied, shared, or allocated on demand. Keep managed authoritative state outside these writable directories; expose only approved projections and separate output/scratch areas.

- [ ] **VFS-03 Prototype the FUSE adapter.** Expose read-only projections of managed object revisions plus private writable views for ordinary files with predictable inode/path identity and bounded caches.

- [ ] **VFS-04 Handle real editor and compiler behavior.** Test temporary files, atomic rename patterns, open handles, writes through mappings where supported, and declared durability semantics.

- [ ] **VFS-05 Enforce view and path boundaries.** Handle symlinks, traversal, mounts, concurrent renames, and bypass paths so actors cannot mutate peers, managed backing storage, or recovery storage. Include inherited writable handles and access through shell/generated native code in the boundary checks.

- [ ] **VFS-06 Connect writes to explicit edit commits.** Allow incomplete intermediate files; trigger parsing/building only against a consistent candidate snapshot and clean up aborted views. Managed-object drafts stay inside the broker transaction; imported tool output remains a proposal until it passes that object's validation and revision checks.

## RCV Activation recovery and self upgrades

**Milestone:** M2. **Major prerequisites:** STA, GIT.

**Completion gate:** Specified candidate failures preserve the last working runtime, durable work, and a usable recovery path.

- [ ] **RCV-01 Implement the external supervisor.** Own launch, termination, resource limits, activation records, fallback selection, and candidate health checks outside the candidate process.

- [ ] **RCV-02 Specify the activation transaction.** Order artifact verification, checkpoint capture, trial launch, health validation, traffic/message handoff, and active-version publication.

- [ ] **RCV-03 Use generation fences for operation ownership.** Prevent old and replacement runtimes from both acting as the current writer or issuing the same pending effect.

- [ ] **RCV-04 Implement safe-point handoff.** Drain or checkpoint supported work at yield points; keep old actors on their code version when migration is unsupported. Retain the original task/plan/input revisions with a restored attempt; joining it to newer work requires the same compatibility checks used during normal execution.

- [ ] **RCV-05 Validate state and protocol compatibility.** Check message, ABI, frame, and capability contracts before launch; reject incompatible migrations without overwriting the original state.

- [ ] **RCV-06 Implement failure detection and rollback.** Exercise crashes, hangs, resource exhaustion, invalid migrations, and activation interruption; restore the retained artifact/checkpoint and reconcile effects.

- [ ] **RCV-07 Make boot and repair idempotent.** Recover from an interrupted supervisor or machine restart by reading durable activation state; select a known usable version without depending on the broken candidate.

- [ ] **RCV-08 Design supervisor upgrades.** Allow edits to supervisor source through a separate candidate upgrade, retaining a working external launcher and fallback authority.

- [ ] **RCV-09 State the recovery guarantee and limits.** Name the fault model, storage/supervisor assumptions, data-loss window, external-effect limitations, and manual recovery steps.

## EVO Self modification and evaluation loop

**Milestone:** M4. **Major prerequisites:** TXN, RCV, OBS.

**Completion gate:** An agent proposes and validates a change to its own harness, learns from a failed candidate, and activates a measured improvement.

- [ ] **EVO-01 Expose version-aware self inspection.** Let agents query their active code, source snapshot, contracts, traces, capabilities, and pending edit transactions through bounded tools. Expose the task revision, plan snapshot, run manifest, accepted evidence, and revision diffs as well as the executing code.

- [ ] **EVO-02 Implement failure diagnosis to edit proposals.** Attach each proposed change to an observed failure or measured opportunity and record its intended behavior and affected components.

- [ ] **EVO-03 Run bounded parallel candidate experiments.** Give subagents independent snapshots, budgets, and evaluation tasks; collect results without enabling uncontrolled recursive spawning.

- [ ] **EVO-04 Separate candidate authorship from evaluation authority.** Keep the active acceptance policy and baseline tests outside the candidate's write authority; version proposed evaluator changes through a separate controlled process. Apply the same separation to task acceptance criteria: a candidate may propose changes but cannot weaken the criteria governing its own evaluation.

- [ ] **EVO-05 Measure regressions and improvements.** Use a fixed development suite and held-out checks; compare task correctness, resource use, latency, cost, and stability with retained baselines.

- [ ] **EVO-06 Add staged activation and stop rules.** Require bounded trials, explicit promotion criteria, rollback triggers, and cost/iteration ceilings for autonomous improvement.

- [ ] **EVO-07 Preserve the experiment history.** Record rejected changes, failing traces, test identities, decisions, and successful repairs so subsequent agents can use actual evidence.

## SEC Security and trust boundaries

**Milestone:** Across milestones. **Major prerequisites:** FND.

**Completion gate:** Each execution profile has an explicit threat model and enforced limits matching the security claims made for it.

- [ ] **SEC-01 Define the threat model.** Cover buggy generated C, untrusted tools/build inputs, tenant boundaries, credential exposure, unauthorized effects, and resource exhaustion.

- [ ] **SEC-02 Specify capability enforcement ownership.** Place permission decisions and effect authorization outside candidate-controlled code; define revocation and scoped delegation to subagents. Bind operation capabilities to authenticated runtime identities, object scopes, and permitted actions rather than model-supplied agent names.

- [ ] **SEC-03 Design secret and network handling.** Use least-privilege credentials, explicit egress policy, redacted logs/checkpoints, and revocable references where feasible. Historical manifests use opaque credential references and redacted observations; restoring history must not restore revoked authority, and low-entropy secrets must not be exposed through public content hashes.

- [ ] **SEC-04 Contain candidate code and build tools.** Choose process, container, Wasm, or VM isolation by profile; document shared-kernel and shared-process boundaries without treating the profiles as equivalent. Deny direct access to managed backing stores through mount, process, descriptor, and broker boundaries appropriate to each profile.

- [ ] **SEC-05 Protect the recovery and version stores.** Separate authority to propose code from authority to corrupt retained history, activation records, acceptance rules, or fallback artifacts.

- [ ] **SEC-06 Apply C memory-safety verification.** Use sanitizers, fuzzing, bounded parsing, ownership conventions, and targeted static analysis for critical native paths; track unresolved findings.

- [ ] **SEC-07 Define runtime and supply-chain maintenance.** Pin dependencies, record artifact provenance, review update compatibility, and maintain a practical patch/rebuild process for bundled components.

## VM Firecracker Podman and smol machines

**Milestone:** M5. **Major prerequisites:** SEC, RCV.

**Completion gate:** At least one isolated native execution backend passes the same launch, lifecycle, fault, and accounting suite.

- [ ] **VM-01 Define the sandbox backend contract.** Standardize create, launch, exec, stop, resource accounting, filesystem attachment, network policy, cleanup, and optional snapshot/restore.

- [ ] **VM-02 Check platform prerequisites.** Document KVM and host requirements for Firecracker, container/runtime requirements for Podman, and supported smol machines configurations.

- [ ] **VM-03 Build a Firecracker evaluation backend.** Create a minimal guest image, configure appropriate jailer/host controls, broker I/O, enforce limits, and measure total guest plus VMM costs.

- [ ] **VM-04 Build a Podman comparison backend.** Choose rootless operation where viable, constrain mounts/network/resources, and document the host-kernel trust boundary.

- [ ] **VM-05 Evaluate smol machines.** Measure branching, checkpoint/restore, incremental memory/disk, pauses, and platform constraints on the same workload. Prepare questions for the founder without sending messages.

- [ ] **VM-06 Choose actor placement policies.** Compare many actors per trust boundary with stronger per-workload isolation; bound scheduling density and noisy-neighbor impact.

- [ ] **VM-07 Validate cleanup and snapshot assumptions.** Remove abandoned guests/views, reconcile external connections on restore, protect secrets in snapshots, and record version/CPU/OS compatibility requirements.

## WEB Browser execution and portability

**Milestone:** M1. **Major prerequisites:** ACT, HST.

**Completion gate:** A browser worker executes the real C agent loop, with visible host capabilities and measured resource use.

- [ ] **WEB-01 Run the C core in a Web Worker.** Load the Wasm artifact and implement the host bridge with bounded message passing and explicit startup/shutdown.

- [ ] **WEB-02 Implement browser asynchronous I/O.** Map model networking, cancellation, timers, and storage to supported browser APIs; expose origin and capability restrictions.

- [ ] **WEB-03 Choose browser authentication routing.** Use a suitable backend broker, ephemeral credentials, or supported user-provided setup; keep permanent service keys out of distributed code.

- [ ] **WEB-04 Implement browser persistence and workspace views.** Map version/state storage to supported browser facilities with quota and eviction handling; use the workspace API without requiring FUSE or a Linux VM.

- [ ] **WEB-05 Handle worker and tab lifecycle.** Test reload, termination, suspension, loss of connectivity, and storage failure; state what durable progress survives.

- [ ] **WEB-06 Show actor and version state in a small UI.** Display running/waiting actors, code versions, pending effects, memory accounting limits, and a useful task result. Display the Markdown outline, node/revision identity, linked tasks and C symbols, documentation validity, and search-result provenance through MD-09.

- [ ] **WEB-07 Define the browser self-modification profile.** Choose remote compiler workers or an optional local compiler package; expose that dependency and keep portable agent-state migration distinct from VM snapshots. LNG-10 distinguishes local Wasm syntax analysis from optional local or brokered semantic providers. Verify the chosen grammar ABI, loader, and worker contract instead of assuming native language servers run unchanged in a browser.

- [ ] **WEB-08 Run native/browser parity fixtures.** Use the same task, contracts, and controlled responses; document unavoidable host differences and verify checkpoint portability only for supported schemas.

## OBS Inspection traces and debugging

**Milestone:** M1. **Major prerequisites:** ACT, HST.

**Completion gate:** A failed task or candidate can be traced across actors, operations, source revisions, builds, and activation events.

- [ ] **OBS-01 Define correlated structured events.** Include actor, transaction, operation, code, build, schema, and checkpoint IDs without leaking credentials or unlimited payloads. Include message, request, protocol-instance, causation, and actor-incarnation IDs so messaging and edit-conflict timelines are one inspectable causal history. Include task and plan revisions, attempt and manifest IDs, and the authoritative completion decision so a checkbox can be traced to its exact inputs and evidence.

- [ ] **OBS-02 Build a runtime inspector.** Expose actor states, mailboxes, dependency/contract relationships, granted capabilities, and current execution versions.

- [ ] **OBS-03 Build an edit and activation timeline.** Show concurrent proposals, overlap notices, validation outcomes, publication, trial activation, rollback, and repair. Include documentation changes, dependency-based impact decisions, and code/document publication so stale or missing documentation has an inspectable cause.

- [ ] **OBS-04 Implement bounded trace capture.** Apply retention, size limits, redaction, and export rules; preserve enough evidence for failure investigation.

- [ ] **OBS-05 Support controlled replay.** Replay recorded host responses and scheduling inputs where feasible; flag missing inputs and nondeterministic behavior.

- [ ] **OBS-06 Connect diagnostics to exact source.** Link crash reports and sanitizer/compiler findings to retained artifacts and the corresponding source/AST context.

## PRF Performance and footprint evidence

**Milestone:** M6. **Major prerequisites:** BLD, ACT, WEB, OBS.

**Completion gate:** Reproducible measurements support each public performance claim and expose the costs of optional tooling and isolation.

- [ ] **PRF-01 Define the benchmark protocol.** Record hardware, OS, compiler flags, versions, warm/cold state, workload, repetitions, uncertainty, and failure counts.

- [ ] **PRF-02 Measure execution artifact size.** Report native and Wasm sizes, stripped/unstripped and compressed/uncompressed where relevant, plus total installed runtime and optional compiler tooling. Account for the linked Turso engine and broker process separately from actor frames and compiler workers; measure native and browser distributions independently.

- [ ] **PRF-03 Measure memory by workload state.** Report idle, waiting, active, peak, and incremental actor costs, including context/mailboxes; distinguish RSS/PSS, browser attribution limits, guest memory, and VMM overhead.

- [ ] **PRF-04 Measure disk and version-history growth.** Separate logical file sizes from physical allocation, shared blobs, private writes, snapshots, caches, and garbage-collection effects.

- [ ] **PRF-05 Measure build and startup latency.** Report cold clean build, incremental edit/rebuild, packaging, compiler-service startup, native/Wasm startup, and VM boot/restore separately.

- [ ] **PRF-06 Measure concurrency and useful throughput.** Sweep actor counts and work mixes; report completed tasks/sec, p50/p95/p99 latency, CPU use, memory, fairness, and saturation under backpressure.

- [ ] **PRF-07 Separate runtime from model limits.** Use controlled responses for harness overhead and live models for end-to-end results; report provider limits, tokens, failures, and cost.

- [ ] **PRF-08 Measure edit and self-upgrade costs.** Track semantic query latency, impact-analysis breadth, conflict/retry rate, merged validation time, activation pause, recovery time, and lost work.

- [ ] **PRF-09 Compare backend and baseline configurations.** Use equivalent tasks and resource accounting for native, browser, container, microVM, and the pinned DeepSeek baseline where comparable.

- [ ] **PRF-10 Set regression budgets from evidence.** Publish raw results and repeatable commands; gate material regressions without inventing universal performance guarantees. Optimize allocation, sharing, serialization, caching, and scheduling while preserving the complete representation and operation semantics. Measure the complete tooling profile; removing required capabilities is not a performance optimization.

## VAL Correctness and fault validation

**Milestone:** Across milestones. **Major prerequisites:** FND.

**Completion gate:** Milestone-specific evidence demonstrates the stated invariants under relevant concurrent and failure scenarios.

- [ ] **VAL-01 Write the invariant checklist.** Cover version consistency, mailbox bounds, no stale writer after handoff, retained fallback, effect reconciliation, and capability enforcement.

- [ ] **VAL-02 Test actor scheduling and cancellation.** Exercise bounded queues, fairness, cancellation races, child failure, stale completion, and shutdown with outstanding work. Validate MSG acceptance/completion distinctions, cancellation-versus-commit races, restart generations, and duplicate or out-of-order delivery.

- [ ] **VAL-03 Test compiler and contract analysis.** Cover macros, multiple configurations, generated code, symbol moves, ABI/layout changes, aliases, indirect calls, and analysis timeouts. Use LNG-12 fixtures for additional languages, stale server replies, Unicode coordinates, embedded-language source maps, external-scanner failures, and incomplete semantic coverage.

- [ ] **VAL-04 Test transaction serializability claims.** Inject interleaved reads/writes, simultaneous publish attempts, stale context, contention, coordinator loss, and abandoned candidate views.

- [ ] **VAL-05 Inject persistence and activation faults.** Crash at journal/checkpoint/ref/activation boundaries; test disk-full, corrupted inputs, hangs, OOM, and failed migrations without losing retained evidence.

- [ ] **VAL-06 Fuzz high-risk interfaces.** Target parsers, serialization, message schemas, structural edit inputs, path handling, and capability brokers with reproducible corpora.

- [ ] **VAL-07 Test effect recovery with a fake external service.** Exercise success-before-acknowledgment, duplicate delivery, lost acknowledgments, and unsupported idempotency; measure repeated or uncertain effects.

- [ ] **VAL-08 Test the actual isolation profiles.** Attempt prohibited file/network access, excessive allocation/spawn, recovery-store writes, and cross-actor view access within the chosen threat model. Include direct backing-store access, write-through projections, inherited handles, forged actor labels, and stale conflict-resolution attempts.

- [ ] **VAL-09 Run the end-to-end recovery and repair scenario.** Combine parallel edits, a semantic conflict, candidate failure, fallback, diagnosis, corrected activation, and continued useful work.

## REL Packaging operation and release

**Milestone:** M6. **Major prerequisites:** GIT, RCV, SEC, PRF.

**Completion gate:** A new user can run the documented profiles on a compatible clean host and reproduce the demos and benchmark reports.

- [ ] **REL-01 Package distinct execution and development profiles.** Keep the small runnable agent separate from optional compiler/indexing, Git/FUSE management, and sandbox tooling; publish full dependency accounting for each. Publish a capability matrix per language/profile and ship optional pinned language packs; account for semantic-worker dependencies and their resource usage separately from the C core.

- [ ] **REL-02 Build a minimal operational CLI.** Support run, inspect, candidate status, validate, activate, rollback, history, and export through the same version/capability interfaces.

- [ ] **REL-03 Document installation and compatibility.** List supported platforms, host prerequisites, model access, credentials, build requirements, and browser restrictions. Author and publish this documentation through the MD contract, bound to the supported release and platform revisions.

- [ ] **REL-04 Publish the recovery runbook.** Explain startup selection, fallback retention, storage failures, external-effect uncertainty, manual repair, and safe history cleanup. Keep the runbook revision linked to compatible runtime/schema and recovery versions, with a retained Markdown export available during repair.

- [ ] **REL-05 Define release provenance and updates.** Attach manifests and compatibility information to artifacts, decide integrity/signing policy, and test upgrades and rollback across supported releases.

- [ ] **REL-06 Prepare contributor and architecture documentation.** Explain interfaces, invariants, ownership, semantic-edit workflow, test evidence, benchmark reproduction, and outstanding limitations.

## DEM Final demonstrations

**Milestone:** M7. **Major prerequisites:** EVO, VFS, VM, WEB, PRF, VAL, REL.

**Completion gate:** Every headline claim is paired with a reproducible demo and measured or explicitly bounded evidence.

- [ ] **DEM-01 Demonstrate real browser agents.** Show the C loop executing in Wasm with a tool call and inspectable actor state; identify the model and compiler services involved.

- [ ] **DEM-02 Demonstrate small deployment and fast rebuilds.** Start from the documented compatible host, show artifact/install sizes, time a clean build and an edit/rebuild, and disclose optional tooling costs.

- [ ] **DEM-03 Demonstrate high actor concurrency.** Run a bounded workload sweep with live throughput, latency, memory, and backpressure; show completed work rather than actor count alone.

- [ ] **DEM-04 Demonstrate concurrent semantic edits.** Have subagents modify related code, detect the changed contract, reconcile proposals, and validate the resulting combined candidate. Show version-bound object reads and conflict resolution surviving a subagent context reset. Present the proposal, invalidation, conflict, reconciliation, and commit as one typed exchange; inject a duplicate delivery and a stale reply without duplicating a committed transition.

- [ ] **DEM-05 Demonstrate failed self modification and recovery.** Activate a crashing or hanging candidate in its failure domain, recover the retained version and durable work, then use the trace to repair and activate a successor.

- [ ] **DEM-06 Demonstrate containment and version history.** Show denied capabilities, enforced limits, retained source/artifact/state identities, and rollback behavior with the guarantee's stated assumptions. Attempt raw file writes to a managed contract, show the denial, then apply the authorized object operation and inspect the generated file projection. Edit a task's acceptance criteria while an older attempt runs; inspect both histories and show that the old result cannot silently mark the new task revision done. Change a documented API, inspect affected plan/document nodes, and show the documentation requirement blocking acceptance until an authorized update or no-impact decision is validated. Search the accepted snapshot and open the exact supporting nodes.

## Definition of the finished demonstration

The project is ready for its initial public technical demonstration when the browser and native hosts complete the selected task, resource and build measurements are reproducible, parallel semantic edits produce inspectable decisions, a candidate failure preserves recoverable work, the corrected successor activates successfully, and the chosen isolation profile enforces its stated boundaries. Task and plan history must identify the exact criteria and input snapshot behind each accepted result, including after concurrent edits and recovery.

Retain raw benchmark data, source and artifact hashes, test identities, a deterministic demonstration recipe where possible, and a short account of limitations. Demonstrate external-effect handling with a controlled service before making broader retry or recovery claims. A growing actor count, a clean compile, or a successful Git merge alone is insufficient evidence of useful throughput or semantic correctness.

The first release can support one selected isolation backend. Firecracker, Podman, and smol machines remain comparison candidates until the evidence supports a choice. Optional tooling and experimental compiler features can ship as separate profiles without changing the small runtime's accounting.

## Reference material already discussed

These references inform the baseline and tooling evaluation. They do not establish that the proposed system is implemented or that its performance or recovery claims are already proven. Pin exact revisions and versions during REF-01 and BLD-06.

- [Turso SDK kit and native C ABI](https://github.com/tursodatabase/turso/blob/main/sdk-kit/README.md)

- [Turso Database engine and compatibility scope](https://github.com/tursodatabase/turso)

- [Niwa collaborative planning and conflict workflow](https://github.com/secemp9/niwa)

- [DeepSeek Harness architecture](https://github.com/deepseek-ai/deepseek-harness/blob/master/docs/architecture.md)

- [Cordis paper A Programming Paradigm for Spatiotemporal Composability](https://arxiv.org/abs/2608.25512)

- [Cordis component lifecycle and effects](https://github.com/deepseek-ai/deepseek-harness/blob/master/docs/cordis-tutorial/02-lifecycle-and-effects.md)

- [Clang tooling interface choices](https://clang.llvm.org/docs/Tooling.html)

- [libclang C interface](https://clang.llvm.org/docs/LibClang.html)

- [Clang AST introduction](https://clang.llvm.org/docs/IntroductionToTheClangAST.html)

- [LLVM source level debugging](https://llvm.org/docs/SourceLevelDebugging.html)

- [libgit2](https://libgit2.org/)

- [libgit2 reference transactions](https://libgit2.org/docs/reference/main/transaction/index.html)

- [libfuse API](https://libfuse.github.io/doxygen/)

- [Firecracker](https://github.com/firecracker-microvm/firecracker)

- [Firecracker performance specification](https://github.com/firecracker-microvm/firecracker/blob/main/SPECIFICATION.md)

- [Podman documentation](https://docs.podman.io/en/latest/markdown/podman.1.html)

- [smol machines agent quickstart](https://smolmachines.com/docs/guides/agent-quickstart)

- [Emscripten runtime environment](https://emscripten.org/docs/porting/emscripten-runtime-environment.html)

- [WebAssembly security model](https://webassembly.org/docs/security/)

- [Git object model and history](https://git-scm.com/book/en/v2/Git-Internals-Git-Objects)

- [Nix derivations and declared build inputs](https://nix.dev/manual/nix/2.35/store/derivation/)

- [CommonMark specification 0.31.2](https://spec.commonmark.org/0.31.2/)

- [cmark C parser and AST](https://github.com/commonmark/cmark)

- [MD4C C parser and callbacks](https://github.com/mity/md4c)

- [markdown-it parser architecture](https://github.com/markdown-it/markdown-it/blob/master/docs/architecture.md)

- [Tree-sitter C runtime and syntax model](https://tree-sitter.github.io/tree-sitter/index.html)

- [Tree-sitter edits embedded languages and concurrency](https://tree-sitter.github.io/tree-sitter/using-parsers/3-advanced-parsing.html)

- [Tree-sitter browser bindings and grammar compatibility](https://github.com/tree-sitter/tree-sitter/blob/master/lib/binding_web/README.md)

- [Language Server Protocol](https://microsoft.github.io/language-server-protocol/)

- [TypeScript compiler API](https://github.com/microsoft/TypeScript/wiki/Using-the-Compiler-API)

- [Pyright Python type checker](https://github.com/microsoft/pyright)

- [rust-analyzer](https://github.com/rust-lang/rust-analyzer)

- [gopls Go language server](https://go.dev/gopls/)

- [SCIP code intelligence protocol](https://github.com/scip-code/scip)

- [Babel typed node schemas and builders](https://babeljs.io/docs/babel-types)

- [Babel traversal](https://babeljs.io/docs/babel-traverse)

- [Babel code generation and formatting limits](https://babeljs.io/docs/babel-generator)

- [QuickJS embedded engine and packaged compiler examples](https://bellard.org/quickjs/)

- [QuickJS C API and runtime controls](https://bellard.org/quickjs/quickjs.html)

- [Oxc typed AST builders and visitors](https://oxc.rs/docs/contribute/parser/ast)

- [syn Rust syntax construction traversal and folds](https://docs.rs/syn/latest/syn/)

- [Rowan lossless syntax trees](https://docs.rs/rowan/latest/rowan/)

- [LibCST Python refactoring model](https://libcst.readthedocs.io/en/latest/)
