# Additional Implementation Backlog

Status: 77 open tasks across 11 workstreams, added to specify the missing and underdefined mechanisms identified in the architecture audit. These complement the original 222 tasks; no implementation is marked complete.

Each checkbox names a concrete deliverable. Its scope, acceptance evidence and prerequisites are part of the task definition. Group prerequisites identify integration dependencies; individual specification work can begin before every prerequisite implementation is finished.

## CTX Context assembly memory and compaction

Design: [Context assembly memory and compaction](11-context-memory-and-trust.md). Integration prerequisites: REV-03, HST-08, MD-01 and SEC-02.

- [ ] **CTX-01 Specify the context manifest.** Define exact instruction roles, source revisions, task/plan inputs, tool schemas, ordering, rendering, omissions and model settings for each invocation. **Acceptance evidence:** A stored manifest reconstructs the actual serialized request without consulting mutable current heads.

- [ ] **CTX-02 Implement typed context items.** Represent content references, producer, trust provenance, visibility, validity conditions and selection reasons; keep durable state distinct from selected context. **Acceptance evidence:** Fixtures preserve source identity and authority through retrieval and serialization.

- [ ] **CTX-03 Implement budgeted assembly.** Version the packing policy, reserve mandatory criteria and pending obligations, and record exclusions and truncation. **Acceptance evidence:** Oversized mandatory state yields an explicit failure or authorized restructuring rather than silent constraint loss.

- [ ] **CTX-04 Version memory and summaries.** Separate event history, assertions, accepted knowledge, summaries and working hypotheses; retain evidence and omitted scope. **Acceptance evidence:** An actor can rehydrate a summary's supporting source snapshot and inspect unresolved disagreements.

- [ ] **CTX-05 Enforce compaction invariants.** Preserve criteria, capabilities, pending effects, conflict state, decisions and uncertainty across compaction. **Acceptance evidence:** Adversarial and stale-source fixtures show that compaction neither drops obligations nor promotes tool text into policy.

- [ ] **CTX-06 Handle invalidation during invocation.** Record immutable input context while dependencies advance; define result eligibility and follow-up reassembly. **Acceptance evidence:** A changed API or task criterion invalidates the affected result/context without rewriting the original manifest.

- [ ] **CTX-07 Add context inspection and parity fixtures.** Expose selected items, source paths, omissions and policies on native/browser inspectors with visibility checks. **Acceptance evidence:** A useful task can be explained from exact context provenance on both hosts, including redacted and unavailable inputs.

## QRY Incremental semantic queries and absence dependencies

Design: [Incremental semantic queries and absence dependencies](12-semantic-query-engine.md). Integration prerequisites: REV-06, TDB-03, LNG-04 and TXN-03.

- [ ] **QRY-01 Specify query identities and result states.** Define versioned typed operations, parameters, snapshot/configuration/provider keys and complete/partial/unknown/error/cancelled states. **Acceptance evidence:** An unfinished index cannot produce a complete false or empty-result assertion.

- [ ] **QRY-02 Capture dynamic dependency receipts.** Record source, field, configuration, generated-artifact and subquery reads from trusted execution paths. **Acceptance evidence:** Results and full dependency sets publish together; interrupted analysis cannot publish a prefix receipt.

- [ ] **QRY-03 Implement predicate and membership receipts.** Track dependencies on absence, directory membership, child lists, globs and searched scopes. **Acceptance evidence:** Concurrent insertion after an empty export query is detected at commit even when no source object was returned.

- [ ] **QRY-04 Implement correct incremental reuse.** Separate dirty state, invalidity, value equivalence and provenance renewal; validate authorization scope. **Acceptance evidence:** Cache tests cover changed headers, provider revisions, permissions and unchanged values under changed inputs.

- [ ] **QRY-05 Define recursive analysis behavior.** Classify allowed cycles, fixed-point rules, convergence, iteration limits and incomplete outcomes by analysis. **Acceptance evidence:** Recursive fixtures terminate under the declared policy and never label a budget-limited result exhaustive.

- [ ] **QRY-06 Implement bounded concurrent queries.** Specify shared-job cancellation, worker generations, pagination, snapshot pins and publication. **Acceptance evidence:** One cancelled waiter does not corrupt other waiters, and worker death releases all owned pins.

- [ ] **QRY-07 Integrate query receipts with commits and context.** Make transaction validation and context assembly consume the same receipt semantics. **Acceptance evidence:** Negative-read, stale-context and partial-index scenarios pass with measured invalidation cost.

## IDN Representation identities and correspondence

Design: [Representation identities and correspondence](03-identities-revisions-and-provenance.md). Integration prerequisites: REV-01, LNG-04, CMP-03 and CMP-04.

- [ ] **IDN-01 Specify identity domains.** Separate logical objects, occurrences, symbols, revisions, heads, attempts, providers and evidence; define typed encoding domains. **Acceptance evidence:** Identical copied declarations remain distinguishable and head rewinds cannot hide generation changes.

- [ ] **IDN-02 Specify move copy split and merge lineage.** Define operation-driven identity preservation, new occurrences and ambiguous matching behavior. **Acceptance evidence:** Fixtures retain intended lineage without inferring identity solely from names or nearby offsets.

- [ ] **IDN-03 Implement typed correspondence edges.** Represent source/tokens/macros/syntax/bindings/lowered forms/IR/runtime and document relationships with exact endpoints. **Acceptance evidence:** Many-to-many and missing mappings are explicit and reverse edits fail when no justified source mapping exists.

- [ ] **IDN-04 Bind identity to configuration.** Include target, defines, include paths, dialect, extensions and provider versions in semantic interpretation. **Acceptance evidence:** One header analyzed under two configurations yields distinct valid views and receipts.

- [ ] **IDN-05 Define canonical serialization.** Specify ordering, integer/string/byte encoding, absent/null fields and hash domains separately from source bytes. **Acceptance evidence:** Cross-host fixtures produce stable identities while preserving exact source spelling.

- [ ] **IDN-06 Implement provider and schema lineage migration.** Retain original views and decoders; produce mapped, invalidated or ambiguous identities under upgrades. **Acceptance evidence:** A schema upgrade does not silently redirect pending edits or reinterpret historical evidence.

- [ ] **IDN-07 Validate cross-language and embedded mappings.** Add explicit adapters for generated code, fences, FFI/schema boundaries and virtual files. **Acceptance evidence:** Delimiter changes and generated wrappers invalidate stale maps; spelling similarity alone never creates a verified edge.

## XFM Transformation composition and transaction semantics

Design: [Transformation composition and transaction semantics](13-transformations-and-conflicts.md). Integration prerequisites: LNG-09, CMP-05, TXN-01 through TXN-07 and QRY-03.

- [ ] **XFM-01 Specify transformation records.** Define recipe revisions, targets, preconditions, observed reads, writes, intended effects, invalidation and required evidence. **Acceptance evidence:** Every accepted edit is explainable as a typed operation against exact inputs.

- [ ] **XFM-02 Define composition and commutativity laws.** Specify target rebinding, list position semantics, parent deletion, copy identity and conditions for independent execution. **Acceptance evidence:** Move/rename, scope/capture and disjoint-field fixtures distinguish valid composition from semantic conflict.

- [ ] **XFM-03 Define structural inversion.** Retain preimages and lineage; model undo as a new authorized proposal with intervening-change checks. **Acceptance evidence:** Undo restores intended structure where valid and returns conflicts rather than overwriting unrelated newer work.

- [ ] **XFM-04 Implement combined-candidate validation.** Reparse and validate syntax, source preservation, binding, contracts, builds and documentation on the merged snapshot. **Acceptance evidence:** Two individually valid candidates that violate a combined ownership or ABI contract cannot publish unchecked.

- [ ] **XFM-05 Persist reconciliation protocols.** Store competing intents, common base, revisions, failed assumptions and resolution requirements. **Acceptance evidence:** A new actor resumes reconciliation after context loss without reconstructing intent from prose.

- [ ] **XFM-06 Bound contention and escalation.** Define retry limits, ownership decisions, serialization and authorized goal-conflict escalation. **Acceptance evidence:** A repeated conflict terminates in an inspectable decision rather than unbounded model spending or starvation.

- [ ] **XFM-07 Test publication races and authority changes.** Recheck receipts, heads, policy and grants at the commit boundary; preserve idempotent operation outcomes. **Acceptance evidence:** Late revocation, stale resolution and duplicate publish requests produce allowed durable outcomes.

## PLN Executable planning and goal acceptance

Design: [Executable planning and goal acceptance](14-plans-tasks-and-completion.md). Integration prerequisites: REV-02, REV-04, MSG-04 and MD-03.

- [ ] **PLN-01 Specify goal task plan attempt and acceptance types.** Separate desired outcomes, proposed methods, executions, evidence and authorized decisions. **Acceptance evidence:** Completing plan steps alone cannot mark an unmet parent goal complete.

- [ ] **PLN-02 Define alternatives branches and joins.** Represent all-of/any-of semantics, conditions, speculation and recovery branches tied to observations. **Acceptance evidence:** A plan executes valid branches and preserves evidence from rejected or failed alternatives.

- [ ] **PLN-03 Define resource and budget inheritance.** Carry scope, deadlines, quotas and cancellation through delegated attempts. **Acceptance evidence:** Nested speculation cannot exceed the configured aggregate budget or retain authority after revocation.

- [ ] **PLN-04 Implement replanning semantics.** Version amendments, supersession and merges; classify running attempts as usable, obsolete or requiring revalidation. **Acceptance evidence:** A plan change does not rewrite an attempt's inputs or silently discard its pending effects.

- [ ] **PLN-05 Specify evidence reuse decisions.** Define eligibility by check definition, dependencies, configuration, provider and policy; retain reuse rationale. **Acceptance evidence:** Old native evidence can support a new native/browser task only through an explicit valid acceptance path.

- [ ] **PLN-06 Implement completion and documentation gates.** Check exact criteria, evidence, effect settlement and required Markdown artifacts under current authority. **Acceptance evidence:** Stale criteria, missing docs and unresolved disallowed effects block acceptance with actionable reasons.

- [ ] **PLN-07 Validate historical and current status projections.** Display historical acceptance separately from present validity or supersession; preserve task IDs on import. **Acceptance evidence:** The original checklist imports without fabricated attempts, and later invalidation does not erase history.

## LIV System-wide liveness and resource admission

Design: [System-wide liveness and resource admission](05-actors-messages-and-scheduling.md). Integration prerequisites: ACT-03 through ACT-08, MSG-06, TDB-04 and TXN-08.

- [ ] **LIV-01 Build the resource and wait model.** Inventory mailbox credits, workers, transactions, pins, storage, commit lanes and model budgets. **Acceptance evidence:** A reviewable wait graph identifies possible cycles and release ownership.

- [ ] **LIV-02 Specify admission and acquisition rules.** Define resource order, reservations or rollback for multi-resource operations. **Acceptance evidence:** A task cannot hold scarce resources indefinitely while waiting for a model or a full mailbox.

- [ ] **LIV-03 Reserve control and recovery capacity.** Ensure cancellation, cleanup, failure notification, checkpointing and recovery remain schedulable. **Acceptance evidence:** Saturated ordinary work cannot prevent the operations needed to drain or stop it.

- [ ] **LIV-04 Implement fair work accounting.** Budget expensive parsing/indexing and actor execution by useful work cost, with explicit yield points. **Acceptance evidence:** Load tests report bounded starvation and tail latency across short and long jobs.

- [ ] **LIV-05 Reclaim abandoned ownership.** Tie resources to operation and incarnation; reconcile worker death, actor restart and expired preparation. **Acceptance evidence:** Dead workers release pins and slots exactly once without invalidating live shared users.

- [ ] **LIV-06 Bound restart and conflict loops.** Set supervision, retry, reconciliation and speculative-branch ceilings with inspectable escalation. **Acceptance evidence:** Crash loops and repeated conflicts stop consuming resources after policy limits.

- [ ] **LIV-07 Explore combined saturation scenarios.** Inject full queues, exhausted workers, disk pressure and cancellation at controlled schedule points. **Acceptance evidence:** The system reaches an allowed progress, failure or recovery state without unexplained deadlock.

## MEM C ownership and compact physical representation

Design: [C ownership and compact physical representation](28-c-memory-and-lifetimes.md). Integration prerequisites: BLD-02, CTR-02, ACT-09, REV-08 and TDB-03.

- [ ] **MEM-01 Specify ownership by API and object class.** Document copied, borrowed, transferred, shared and durable values, callback context and yield restrictions. **Acceptance evidence:** Every asynchronous interface has an explicit lifetime and cleanup contract.

- [ ] **MEM-02 Implement generation-checked handles.** Separate ephemeral handles from durable references; define slot reuse, wraparound and stale access errors. **Acceptance evidence:** Late callbacks cannot target a new object in a recycled slot.

- [ ] **MEM-03 Prototype compact source and tree storage.** Compare arenas, chunks, packed nodes, interning and copy-on-write while preserving all required fields. **Acceptance evidence:** Measure allocation overhead, locality, retained bytes and source-to-tree expansion on complete fixtures.

- [ ] **MEM-04 Select concurrency and reclamation mechanisms.** Choose ownership/thread publication and reference/epoch mechanisms per class with a coherent lifetime argument. **Acceptance evidence:** Cancellation/completion and reader/collector races pass stress and relevant sanitizer fixtures.

- [ ] **MEM-05 Implement pin and retention accounting.** Charge shared snapshots, candidate roots, messages and provider results to explicit budgets. **Acceptance evidence:** A small retained handle cannot hide unbounded arena or history retention.

- [ ] **MEM-06 Define portable durable encoding.** Encode values, versions and references without raw pointers, padding or platform assumptions. **Acceptance evidence:** Supported native/browser checkpoints decode consistently and reject incompatible schemas.

- [ ] **MEM-07 Validate memory failure behavior.** Exercise OOM, malformed lengths, cleanup failure, worker death and leak detection. **Acceptance evidence:** Failure preserves the configured recovery path and produces complete resource accounting.

## OPS Model tool and process operation lifecycles

Design: [Model tool and process operation lifecycles](15-model-and-tool-lifecycles.md). Integration prerequisites: HST-01 through HST-08, STA-04, STA-05 and MSG-03.

- [ ] **OPS-01 Specify operation state machines.** Separate receipt, acceptance, dispatch, progress, settlement, cancellation and uncertainty. **Acceptance evidence:** Each state has allowed transitions, durable fields and owner/incarnation rules.

- [ ] **OPS-02 Validate streamed model requests.** Handle partial framing, Unicode and arguments; gate dispatch on complete schema-valid authorized requests. **Acceptance evidence:** Malformed or interrupted streams never execute a partial tool request.

- [ ] **OPS-03 Implement retry and reconciliation policy.** Classify known failures versus unknown outcomes and preserve external correlation/idempotency keys. **Acceptance evidence:** Success-before-acknowledgement does not cause blind duplicate dispatch.

- [ ] **OPS-04 Define PTY and subprocess sessions.** Specify stdin/EOF, stream handling, process groups, working snapshots, descendants and exit status. **Acceptance evidence:** Cancellation settles owned processes and reports any unresolved descendants or effects.

- [ ] **OPS-05 Manage background services and artifacts.** Add owned service/port handles, health, expiry and bounded artifact-backed output. **Acceptance evidence:** Long output and background tools survive inspection without unbounded inline memory or leaked services.

- [ ] **OPS-06 Fence late replies and restored operations.** Validate actor/task generations and reattach resources only under current authority. **Acceptance evidence:** A stale reply is retained as evidence but cannot advance a replacement attempt.

- [ ] **OPS-07 Extend controlled backends and parity tests.** Inject malformed output, timeouts, duplicates, cancellation, cost uncertainty and documentation failures. **Acceptance evidence:** Native/browser adapters expose equivalent supported semantics and explicit host differences.

## UPG Compatible upgrades bootstrap and disaster restore

Design: [Compatible upgrades bootstrap and disaster restore](17-self-modification-and-recovery.md). Integration prerequisites: RCV-01 through RCV-09, STA-07, GIT-07 and REL-05.

- [ ] **UPG-01 Specify compatible version-set manifests.** Cover binaries, ABIs, frames, messages, storage, language/query schemas and governing policies. **Acceptance evidence:** Activation rejects incompatible combinations before overwriting working state.

- [ ] **UPG-02 Define durable activation points.** Write the full transition and crash-state table for prepare/checkpoint/trial/promote/restore. **Acceptance evidence:** Every injected crash reaches a documented allowed outcome on boot.

- [ ] **UPG-03 Implement coexistence and fencing rules.** Choose when old actors may finish and when safe-point migration is required. **Acceptance evidence:** Late messages and old runtimes cannot mutate state under an invalid generation.

- [ ] **UPG-04 Preserve migrations and historical decoders.** Retain original state, conversion identity, lineage mappings and rollback limitations. **Acceptance evidence:** Historical evidence remains interpretable or is explicitly marked unavailable under a documented retention decision.

- [ ] **UPG-05 Build an independent bootstrap path.** Define minimal launcher dependencies, integrity policy and supervisor-upgrade fallback. **Acceptance evidence:** The launcher restores a working runtime when the main binary or database adapter cannot start.

- [ ] **UPG-06 Specify and implement backup closure.** Capture consistent state, blobs, Git objects, schemas, configuration and recovery artifacts across a separate failure domain. **Acceptance evidence:** A backup validation proves that all required referenced objects are present and authorized.

- [ ] **UPG-07 Test clean-host disaster restore.** Restore without the original running harness, re-establish current authority and reconcile pending effects. **Acceptance evidence:** The restored task/history state is usable, revoked grants remain revoked, and loss/time are measured.

## HUM Trust provenance and human control

Design: [Trust provenance and human control](11-context-memory-and-trust.md). Integration prerequisites: SEC-02, SEC-03, MD-09, REV-07, CTX-02 and OBS-02.

- [ ] **HUM-01 Define authority provenance labels.** Separate authenticated governing instructions, user decisions, retrieved data, tool output and model assertions. **Acceptance evidence:** Labels survive parsing, indexing, summaries and handoffs without text-based privilege promotion.

- [ ] **HUM-02 Specify policy promotion operations.** Require explicit scoped authority to turn a document into governing policy or acceptance criteria. **Acceptance evidence:** Editing ordinary Markdown cannot silently change the evaluator or broker authority rules.

- [ ] **HUM-03 Define operator command schemas.** Version pause/resume/cancel, goal amendment, reprioritization, grant revocation and candidate decisions. **Acceptance evidence:** Each command has authenticated provenance, an effective state transition and an inspectable result.

- [ ] **HUM-04 Resolve operator and commit races.** Specify outcomes when steering, revocation or stop competes with publication or external dispatch. **Acceptance evidence:** Fixtures distinguish already committed effects from cancellable pending work without rewriting history.

- [ ] **HUM-05 Implement independent emergency control.** Keep stop/recovery access outside an unresponsive candidate and its model/UI loop. **Acceptance evidence:** A hung runtime can be fenced and stopped while pending effects remain visible for reconciliation.

- [ ] **HUM-06 Build reviewable decision views.** Show exact base/current/candidate changes, criteria, evidence, uncertainty, costs and pending effects. **Acceptance evidence:** An authorized operator can resolve competing intents using concrete revision-bound information.

- [ ] **HUM-07 Validate confidentiality across retrieval and restore.** Enforce visibility at query, context, export and reattachment boundaries; preserve redaction limitations. **Acceptance evidence:** Restricted data and revoked authority do not reappear through cached summaries or restored checkpoints.

## SPC Executable combined-system specifications

Design: [Executable combined-system specifications](21-validation-benchmarks-and-demos.md). Integration prerequisites: VAL-01 through VAL-09 and the relevant protocol tasks above.

- [ ] **SPC-01 Write the shared invariant catalog.** Name authoritative transitions, linearization points, allowed failures and cross-component invariants. **Acceptance evidence:** Each requirement has a testable assertion or an explicitly scoped nonmechanical acceptance method.

- [ ] **SPC-02 Build a deterministic schedule harness.** Control message delivery, callbacks, worker completion, time and host observations. **Acceptance evidence:** A failing interleaving can be replayed without relying on a live model.

- [ ] **SPC-03 Explore bounded protocol states.** Model key inbox/outbox, commit, cancellation, retention and activation interactions with declared abstractions. **Acceptance evidence:** Small-state exploration checks safety/progress assertions and records its limits.

- [ ] **SPC-04 Create a durable-boundary fault matrix.** Inject failure before/after writes, fsync, external dispatch, artifact publication and promotion. **Acceptance evidence:** Every boundary has a fixture and allowed recovery outcome.

- [ ] **SPC-05 Generate language coverage fixtures.** Tie tests to all selected node fields, operations, extensions and configurations in the completeness ledger. **Acceptance evidence:** Missing coverage remains visible and cannot be counted as fully supported language functionality.

- [ ] **SPC-06 Test the audit scenarios end to end.** Cover absence conflicts, stale criteria, compaction trust, ownership conflicts, saturation and schema changes. **Acceptance evidence:** The examples in the protocol document become executable evidence with exact manifests.

- [ ] **SPC-07 Bind benchmark and demo claims to evidence.** Attach raw measurements, workload revisions, profiles, failures and limits to each public claim. **Acceptance evidence:** No footprint, throughput, build-speed, security or recovery claim exceeds its demonstrated configuration.

## Tracking rules

All 77 tasks begin unchecked. Future acceptance must name exact criteria, input revisions and evidence. Refinements preserve identity and history; changed meaning creates a revision. Use the [roadmap](22-implementation-roadmap.md) for integration order and the [original backlog](sources/original-backlog.md) for existing workstream details. This document specifies additional work rather than replacing the original requirements.

