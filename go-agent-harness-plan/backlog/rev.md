# Revisioned objects, tasks and evidence

10 Go counterparts; all implementation work remains open.

## Workstream contract

Use private immutable Go values with canonical durable encodings. A pointer, Go map iteration order, token.Pos or provider-local handle cannot be a persistent identity. The commit coordinator owns head generations, authority checks and receipt validation. Git and UI state are projections. Evidence reuse compares complete input/configuration manifests and current acceptance policy; historical reproducibility never implies current authorization.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-REV-01

**Specify canonical identities and immutable revisions.**

Status: **open**. Route: Custom Go revision protocol over qualified storage.

C trace: `REV-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define logical object IDs, typed revision references, payload hashes, schema versions, parent/provenance links, snapshot IDs, attempt IDs, and named heads with monotonically changing generations. Specify deterministic encoding, hash algorithm/version tagging, validation, deletion/tombstones, and migration without rewriting old objects. Identical payload blobs may be deduplicated independently of their logical objects and histories; a hash is never an authorization token. Apply the same identities to documents and durable addressable blocks; parser positions and heading slugs are revision-local locations, not logical identity. LNG analysis handles include the source snapshot, grammar/provider identity, analysis generation, and project configuration. Parser node addresses and server-local IDs do not become persistent cross-revision identities.

Prerequisites: `GO-BLD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define typed ObjectID, RevisionID, SnapshotID and generation values; keep constructors and hash domains separate.
- [ ] Write a canonical encoder with explicit absent/null and unknown-field handling; compare C and browser vectors.

Acceptance evidence to produce:

- [ ] Equal payloads may deduplicate without merging logical lineage; a moved object and a copied object remain distinguishable.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REV-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md).
Inherited theory: P06, P09, P14, P20, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REV-02

**Model task definitions and plan snapshots.**

Status: **open**. Route: Custom Go revision protocol over qualified storage.

C trace: `REV-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Version goals, acceptance criteria, scope, semantic dependency requirements, and execution constraints. A plan revision names exact member task revisions and dependency edges; each attempt resolves allowed dependency ranges to pinned revisions. Separate display-only metadata from semantic inputs. Validate missing prerequisites and cycles in the executable dependency graph, and define explicit fork, supersession, reprioritization, cancellation, and plan-merge operations.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Model Goal, TaskDefinition, PlanRevision and Attempt as separate immutable Go records.
- [ ] Store task descriptions as managed Markdown references and acceptance criteria as typed obligations.

Acceptance evidence to produce:

- [ ] Completing an attempt cannot close a goal whose current criteria differ.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REV-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md).
Inherited theory: P06, P09, P14, P20, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REV-03

**Define build and attempt input manifests.**

Status: **open**. Route: Custom Go revision protocol over qualified storage.

C trace: `REV-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Pin task and plan revisions, source/object snapshot, resolved dependency evidence, toolchain/runtime and protocol schemas, model/request configuration, prompt inputs, declared environment, and applicable policy/evaluator versions. Distinguish the execution recipe from realized outputs and later observations. Capture or label clock, randomness, network/service responses, and unavailable model versions; use opaque secret references. Record output hashes and provenance after execution and share the format with BLD and GIT.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build input manifests from resolved module/toolchain/provider configuration and immutable source chunks.
- [ ] Include environment allowlists, generated inputs, renderer versions and missing-dependency markers.

Acceptance evidence to produce:

- [ ] Changing build tags or a local module replacement changes the relevant input identity.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REV-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md).
Inherited theory: P06, P09, P14, P20, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REV-04

**Implement evidence-bound completion.**

Status: **open**. Route: Custom Go revision protocol over qualified storage.

C trace: `REV-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Keep attempts and immutable progress/result events separate from the task definition; derive current status from accepted transitions. Accept completion only for the named task revision, criteria, attempt, inputs, and evaluator decision. If task revision r7 finishes after r8 is published, preserve the r7 result while r8 remains unverified unless explicit compatible evidence is accepted. Represent retries, partial results, failures, and supersession without erasing history; candidate authors cannot self-approve weakened criteria.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement an acceptance decision referencing exact goal, candidate, evaluator and evidence revisions.
- [ ] Require current authority and documentation gates before recording satisfied status.

Acceptance evidence to produce:

- [ ] A successful test of an earlier candidate cannot complete a newer proposal.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REV-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md).
Inherited theory: P06, P09, P14, P20, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REV-05

**Publish coordinated revisions through one commit protocol.**

Status: **open**. Route: Custom Go revision protocol over qualified storage.

C trace: `REV-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Stage immutable records and required artifacts, then atomically check relevant heads, generations, dependencies, and authority before exposing a snapshot and its receipt. Plan edits and affected task definitions publish together when they form one change. Record parents and merge decisions, fence stale writers including a head that moved away and back, and use TDB/GIT publication reconciliation for external storage rather than claiming a cross-system SQL transaction.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement a short conditional publication transaction for coordinated heads and event records.
- [ ] Compare head generations, receipt validity and authority epoch in the same commit boundary.

Acceptance evidence to produce:

- [ ] Concurrent task/document/code publication exposes either the complete accepted set or none of it.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REV-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md).
Inherited theory: P06, P09, P14, P20, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REV-06

**Revalidate dependencies and govern evidence reuse.**

Status: **open**. Route: Custom Go revision protocol over qualified storage.

C trace: `REV-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Track declared, observed, and inferred input edges with their provenance; distinguish a potentially affected result from one proved compatible. On relevant changes, mark dependent results as needing review or rerun, then use precise checks where available. AST/IR facts are revision-bound derived inputs, and unknown dependencies require conservative handling. Cache reuse needs a complete eligible input closure and acceptance policy; identical model settings alone do not guarantee identical responses. Record every carry-forward decision. Include document references, documentation validity decisions, parser/configuration versions, and retrieval context through MD; propagate uncertainty without silently treating stale prose as current.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Add reusable-evidence predicates based on dependency receipts and evaluator compatibility.
- [ ] Return reusable, invalid, incomplete or review-required with reasons rather than a Boolean cache hit.

Acceptance evidence to produce:

- [ ] A source-preserving formatting edit can reuse type evidence but invalidates exact-byte evidence.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REV-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md).
Inherited theory: P06, P09, P14, P20, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REV-07

**Separate historical replay from current authority.**

Status: **open**. Route: Custom Go revision protocol over qualified storage.

C trace: `REV-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Retain versioned policies, capabilities' provenance, and evaluator identities for explanation, while checking current authenticated grants, revocation, and generation fences at action and commit time. Rollback may restore code and compatible task state without resurrecting revoked credentials or permissions. Define replay modes for recorded model/tool observations versus fresh execution; replaying an event must not repeat an external side effect automatically.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Split ReplayReader from LiveAuthorityResolver in the Go interfaces.
- [ ] Prevent restoration of historical capability objects from registering live grants.

Acceptance evidence to produce:

- [ ] Replaying an old approved tool call produces history only and cannot dispatch it again.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REV-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md).
Inherited theory: P06, P09, P14, P20, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REV-08

**Bound history and protect reachable revisions.**

Status: **open**. Route: Custom Go revision protocol over qualified storage.

C trace: `REV-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Share one retention/root registry with GIT and STA for active plan heads, running attempts, message references, retained evidence, user pins, and recovery versions. Prevent garbage collection from racing with publication or an in-flight reader; specify tombstone, compaction, and redaction behavior without silently rewriting retained evidence. Measure metadata, shared blobs, derived caches, logical history, and physical disk growth separately.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Track durable roots for attempts, exports, worker leases, backups and checkpoints.
- [ ] Couple pin creation/removal to owner generation and retention accounting.

Acceptance evidence to produce:

- [ ] GC cannot sweep a revision newly pinned by a checkpoint racing with collection.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REV-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md).
Inherited theory: P06, P09, P14, P20, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REV-09

**Import and expose revision-aware planning views.**

Status: **open**. Route: Custom Go revision protocol over qualified storage.

C trace: `REV-09`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Import this checklist with stable task IDs and recorded import provenance; do not invent per-task history that was never captured. Expose task/plan diffs, head selection, input manifests, attempts, evidence, and causal explanations through bounded C APIs and the browser inspector. Checkbox actions become authenticated revision-checked commands. Exported Markdown, JSON, and file projections name their snapshot and cannot become a second uncontrolled source of truth. Import planning narrative and documentation as MD objects too, with source and import provenance; Markdown task-list marks remain projections of task state.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build Markdown import as a parsed proposal with stable task correspondence and source provenance.
- [ ] Expose historical/current status separately through read-only projections.

Acceptance evidence to produce:

- [ ] Reimporting a reordered checklist preserves identities without accepting its unchecked claims.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REV-09`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md).
Inherited theory: P06, P09, P14, P20, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REV-10

**Validate task races replay and reuse.**

Status: **open**. Route: Custom Go revision protocol over qualified storage.

C trace: `REV-10`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Exercise changed criteria during an attempt, late subagent completion, simultaneous plan edits, dependency-cycle merges, invalid evidence carry-forward, incomplete cache inputs, restart after completion publication, head generations after rollback, revoked grants, and collection concurrent with active readers. Show that title-only metadata changes follow the declared compatibility rule. Include a native/browser demo where old evidence remains inspectable while a newer task revision correctly requires revalidation.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Create a model-driven suite for stale evidence, generation ABA, duplicate completion and restored grants.
- [ ] Run identical revision traces against Go and C contract implementations when available.

Acceptance evidence to produce:

- [ ] Every race has a named allowed outcome and no stale completion advances a current head.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REV-10`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G21](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md).
Inherited theory: P06, P09, P14, P20, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

