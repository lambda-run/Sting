# Workspace projections and FUSE

6 Go counterparts; all implementation work remains open.

## Workstream contract

A workspace view is a leased projection with declared read/write semantics. Filesystem callbacks never publish authoritative changes directly. FUSE, ordinary directories and browser views implement compatible object protocols but have different OS guarantees. Protected classes may intentionally have no writable real-file representation.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-VFS-01

**Define a backend-neutral workspace API.**

Status: **open**. Route: Custom revision-aware workspace port; optional go-fuse.

C trace: `VFS-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Specify snapshots, private writes, reads, deletes, renames, commit, discard, and revision lookup independently of FUSE. Classify managed objects, their read-only file projections, and ordinary writable scratch content; specify explicit import and materialization operations.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define snapshot read, private overlay write, materialize and import-proposal operations.
- [ ] Include path identity, permissions, source mapping and lease generation.

Acceptance evidence to produce:

- [ ] Backend changes do not alter which object classes may be mutated.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VFS-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VFS-02

**Implement the initial private workspace backend.**

Status: **open**. Route: Custom revision-aware workspace port; optional go-fuse.

C trace: `VFS-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use isolated directories/worktrees or overlays for the first prototype; record whether disk blocks are copied, shared, or allocated on demand. Keep managed authoritative state outside these writable directories; expose only approved projections and separate output/scratch areas.

Prerequisites: `GO-VFS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement sealed input directories and private output/overlay directories for native workers.
- [ ] Record all imported changes as proposed transformations with source preimages.

Acceptance evidence to produce:

- [ ] A tool's successful write cannot bypass acceptance or update a live head.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VFS-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VFS-03

**Prototype the FUSE adapter.**

Status: **open**. Route: Custom revision-aware workspace port; optional go-fuse.

C trace: `VFS-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Expose read-only projections of managed object revisions plus private writable views for ordinary files with predictable inode/path identity and bounded caches.

Prerequisites: `GO-VFS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Prototype go-fuse with explicit platform prerequisites and mount ownership.
- [ ] Map open/read/write/rename/fsync/release to the workspace contract.

Acceptance evidence to produce:

- [ ] Mount teardown and stale file handles cannot publish after view revocation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VFS-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VFS-04

**Handle real editor and compiler behavior.**

Status: **open**. Route: Custom revision-aware workspace port; optional go-fuse.

C trace: `VFS-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Test temporary files, atomic rename patterns, open handles, writes through mappings where supported, and declared durability semantics.

Prerequisites: `GO-VFS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Test editor atomic-save patterns, compiler temp files, mmap and file-watch behavior.
- [ ] Define unsupported operations and cache invalidation responses.

Acceptance evidence to produce:

- [ ] Real tools either work correctly or receive a clear error without corrupting object history.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VFS-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VFS-05

**Enforce view and path boundaries.**

Status: **open**. Route: Custom revision-aware workspace port; optional go-fuse.

C trace: `VFS-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Handle symlinks, traversal, mounts, concurrent renames, and bypass paths so actors cannot mutate peers, managed backing storage, or recovery storage. Include inherited writable handles and access through shell/generated native code in the boundary checks.

Prerequisites: `GO-VFS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Enforce path boundaries against symlink, hardlink, traversal and race attacks.
- [ ] Keep authoritative storage outside worker mounts and use race-resistant host operations.

Acceptance evidence to produce:

- [ ] String-prefix bypasses cannot escape a workspace capability.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VFS-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VFS-06

**Connect writes to explicit edit commits.**

Status: **open**. Route: Custom revision-aware workspace port; optional go-fuse.

C trace: `VFS-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Allow incomplete intermediate files; trigger parsing/building only against a consistent candidate snapshot and clean up aborted views. Managed-object drafts stay inside the broker transaction; imported tool output remains a proposal until it passes that object's validation and revision checks.

Prerequisites: `GO-VFS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Choose an explicit overlay checkpoint/import boundary and attach its manifest to a proposal.
- [ ] Validate current lease, object schema and semantic receipts before publication.

Acceptance evidence to produce:

- [ ] A delayed fsync/close from an obsolete attempt becomes a rejected or archived proposal.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VFS-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G32](../research/package-catalog.md), [G41](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

