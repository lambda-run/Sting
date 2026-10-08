# Constrained managed objects and Niwa-inspired views

12 Go counterparts; all implementation work remains open.

## Workstream contract

The absence of a writable real file is an enforcement choice, not merely a virtual filesystem convenience. Managed classes expose typed operations to actors. Tools get sealed views or private overlays whose writes become proposals. The authoritative store is inaccessible to candidate processes. Niwa retrieval is currently blocked, so the first task requires an accessible pinned source snapshot before implementation comparisons or code ports.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-OBJ-01

**Pin and inspect Niwa.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Record a concrete secemp9/niwa revision; inspect its node/read/version/edit/conflict/history/export protocol and tests. Distinguish documented hooks from enforced write restrictions. The current design review used the README; code-level enforcement has not yet been verified.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Obtain and pin an accessible Niwa source snapshot with license and architecture notes.
- [ ] Compare actual constrained-resource APIs with the harness object classes; distinguish inspiration from copied code.

Acceptance evidence to produce:

- [ ] The comparison cites inspected source or remains explicitly blocked, with no invented Niwa behavior.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBJ-02

**Classify managed objects and choose authority.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Manage plans, specifications, documentation, decision records, handoffs, and reports as Markdown content under MD, alongside selected contracts and configuration; separately decide which C source regions, actor state, and policy proposals are managed. Specify the authoritative representation, persistence owner, permitted mutations, and whether file views exist. Backing storage may use files internally without granting agents direct access. Treat task definitions, plan dependency graphs, acceptance criteria, and evidence records as first-class managed objects under REV; distinguish semantic inputs from display metadata and disposable projections.

Prerequisites: `GO-OBJ-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Assign each object class an authoritative store and permitted mutation operations.
- [ ] Specify which classes have no writable file projection and which permit candidate overlays.

Acceptance evidence to produce:

- [ ] An actor cannot choose a lower-control write path for the same protected object.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBJ-03

**Define object identities and read receipts.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Give objects durable IDs, revision or snapshot identities, and schemas. Bind read receipts and mutation capabilities to runtime-authenticated actor identities, object scopes, and operations; handle rename/delete/recreate without accepting a stale identity. Use REV's shared identity and canonical revision format; identify movable heads separately and include their generation in optimistic write receipts.

Prerequisites: `GO-OBJ-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define object handles containing logical ID, revision, view authority and generation.
- [ ] Return read receipts for fields, collections and absence predicates through every managed read.

Acceptance evidence to produce:

- [ ] A handle from an expired workspace view fails even if its content hash still exists.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBJ-04

**Implement constrained object operations.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Expose bounded search/read, propose, change, resolve, and materialize operations with discoverable schemas and actionable errors. Validate type, shape, permissions, and expected revisions at the authoritative broker; model-supplied text alone never commits a mutation. Route document creation and updates through MD document-kind, structure, reference, revision, and publication-state checks; raw file projections cannot bypass them.

Prerequisites: `GO-OBJ-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement typed create/edit/delete/relate operations with bounded inputs and explicit preconditions.
- [ ] Resolve references through the tracked reader and retain preimages for inverse proposals.

Acceptance evidence to produce:

- [ ] Invalid cross-class links and unauthorized policy edits fail before publication.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBJ-05

**Make validation and commit atomic.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Compare the relevant object and dependency revisions in the same commit protocol as the update. Specify multi-object transaction semantics, duplicate request handling, crash recovery, and stale conflict-resolution behavior; avoid a check-then-write race.

Prerequisites: `GO-OBJ-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Combine schema, semantic, documentation and authority validation with conditional head publication.
- [ ] Keep long analysis outside the SQL transaction and bind its evidence to the candidate digest.

Acceptance evidence to produce:

- [ ] A concurrent change between analysis and commit triggers revalidation or rejection.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBJ-06

**Enforce the absence of direct write paths.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Run the store/broker outside candidate authority. Give models and their shell/generated-code tools only scoped broker operations plus permitted scratch access; deny writable store mounts, inherited descriptors, and alternative paths to authoritative data.

Prerequisites: `GO-OBJ-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Remove authoritative paths and raw database access from worker mounts and tool capability sets.
- [ ] Audit shell, import, archive extraction, symlink and helper escape routes.

Acceptance evidence to produce:

- [ ] A hostile tool cannot mutate protected planning state through an alternate filesystem path.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBJ-07

**Preserve source fidelity for managed C.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Keep canonical source/token information for macros, comments, preprocessor configurations, and incomplete drafts, with typed AST/IR indexes derived from exact revisions. Define which structural operations can commit and which require additional analysis; a typed operation does not prove behavioral safety. Apply the same source-fidelity and mutation-authority rules to additional languages through LNG adapters; each adapter declares which transformations it can validate.

Prerequisites: `GO-OBJ-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Retain full C token/macro/source representation through the Clang worker in the Go app.
- [ ] Preserve inactive-configuration limits and map object edits back to exact source preimages.

Acceptance evidence to produce:

- [ ] Choosing Go for the broker does not reduce C language fidelity or hide macro ambiguity.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBJ-08

**Materialize controlled build and export views.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Generate immutable or read-only input trees from an object snapshot with object/source hashes and serializer provenance. Keep compiler and tool outputs in separate writable areas and re-import selected changes only through validated transactions.

Prerequisites: `GO-OBJ-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Materialize content-addressed source/build views with explicit writable output areas.
- [ ] Record export manifest, path mapping, permissions and build-tool dependency requests.

Acceptance evidence to produce:

- [ ] A build consumes one frozen snapshot even while live heads advance.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBJ-09

**Integrate filesystem views with object authority.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-09`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Provide read-only FUSE/browser file projections for managed objects where needed, explicit export for users, and writable views for ordinary files. Ensure remounts, caches, symlinks, and tool adapters cannot create a second uncontrolled authoritative copy.

Prerequisites: `GO-OBJ-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Make FUSE, directory overlays and browser views implement one revision-aware workspace port.
- [ ] Define fsync/close/rename import boundaries and generation checks independently of OS callbacks.

Acceptance evidence to produce:

- [ ] A late close from an old view cannot publish into a replacement attempt.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-09`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBJ-10

**Persist actor edit state and conflicts.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-10`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Store each actor's observed revisions, pending proposals, conflicts, and reconciliation evidence so subagents can resume after context loss. Scope access to the actor's grants and require fresh revision checks when resolving a stored conflict.

Prerequisites: `GO-OBJ-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Store actor edit sessions, draft operations and unresolved conflicts in durable frame references.
- [ ] Restore them without reviving ephemeral parser pointers or old grants.

Acceptance evidence to produce:

- [ ] A worker crash leaves a reviewable proposal and conflict state rather than unexplained files.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-10`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBJ-11

**Unify object versions Git history and recovery.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-11`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Choose one authoritative object commit protocol and a recoverable mapping to Git trees, artifacts, actor checkpoints, and activation records. Test interruption between store and Git updates; prototype Turso's C ABI first and compare a minimal SQLite or LMDB baseline when useful, while maintaining one mutation authority.

Prerequisites: `GO-OBJ-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Journal Git projection and recovery relationships from authoritative publication IDs.
- [ ] Reconcile failed projections without duplicating object revisions or activation decisions.

Acceptance evidence to produce:

- [ ] Repair after Git failure produces the intended export while preserving the original commit identity.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-11`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBJ-12

**Validate constraints and usability end to end.**

Status: **open**. Route: Custom object authority and projection adapters.

C trace: `OBJ-12`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Have two actors read one contract, commit one change, reconcile the stale edit after a context reset, and materialize the result. Attempt raw file, shell, generated-code, projection, and forged-identity bypasses within each profile's threat model. Measure conflict rates, rejected stale writes, overhead, and useful task completion.

Prerequisites: `GO-OBJ-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Exercise protected plans/docs/code with real editor and model-tool workflows.
- [ ] Include intentional raw-file bypass attempts and usability diagnostics for rejected operations.

Acceptance evidence to produce:

- [ ] Valid structural work remains possible while forbidden write paths are demonstrably denied.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBJ-12`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G62](../research/package-catalog.md).
Inherited theory: P07, P14, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

