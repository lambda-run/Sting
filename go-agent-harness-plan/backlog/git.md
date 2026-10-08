# Git projection and history interoperability

7 Go counterparts; all implementation work remains open.

## Workstream contract

Git is a derived representation of accepted snapshots and exchangeable source history. The harness journal owns coordinated publication and evidence. Test the exact required Git behavior rather than assuming feature parity. Git operations are bounded, authorized tools with their own native/process closure where applicable.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-GIT-01

**Qualify Go Git integration behind a narrow projection interface.**

Status: **open**. Route: go-git candidate; git2go or controlled CLI alternatives.

C trace: `GIT-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Implement repository initialization, object reads/writes, commits, branches, diffs, and revision resolution with explicit error handling.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Wrap go-git plumbing behind a Go projection interface and benchmark against libgit2/CLI alternatives.
- [ ] Inspect required feature compatibility and exact module/license closure.

Acceptance evidence to produce:

- [ ] Selected operations pass reference Git fixtures or advertise an explicit unsupported result.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-GIT-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G29](../research/package-catalog.md), [G30](../research/package-catalog.md), [G31](../research/package-catalog.md).
Inherited theory: P20, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-GIT-02

**Define version namespaces and lifecycle.**

Status: **open**. Route: go-git candidate; git2go or controlled CLI alternatives.

C trace: `GIT-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Represent draft, built, validated, trial, active, failed, and retired candidates; distinguish accepted source from active execution.

Prerequisites: `GO-GIT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define candidate, accepted, release and recovery namespaces with independent generation semantics.
- [ ] Prevent mutable branch names from serving as immutable source identities.

Acceptance evidence to produce:

- [ ] Force-updating an export ref cannot rewrite authoritative harness history.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-GIT-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G29](../research/package-catalog.md), [G30](../research/package-catalog.md), [G31](../research/package-catalog.md).
Inherited theory: P20, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-GIT-03

**Create immutable candidate snapshots.**

Status: **open**. Route: go-git candidate; git2go or controlled CLI alternatives.

C trace: `GIT-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Store complete source trees and manifests before compilation; build against a stable view and retain the parent revision. Derive managed source files from exact object revisions and record the projection manifest; define one authoritative commit point for object state and Git publication.

Prerequisites: `GO-GIT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Create Git trees/commits from immutable candidate source manifests.
- [ ] Include deterministic path/mode/content mapping and excluded-artifact policy.

Acceptance evidence to produce:

- [ ] A changing worktree cannot alter the candidate being evaluated.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-GIT-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G29](../research/package-catalog.md), [G30](../research/package-catalog.md), [G31](../research/package-catalog.md).
Inherited theory: P20, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-GIT-04

**Implement conditional publication.**

Status: **open**. Route: go-git candidate; git2go or controlled CLI alternatives.

C trace: `GIT-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Update the intended reference only if its expected parent still matches; use a coordinator and document the exact atomicity and crash guarantees.

Prerequisites: `GO-GIT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Journal intended ref updates after authoritative publication and apply conditional ref changes.
- [ ] Detect concurrent external Git edits and reconcile rather than overwriting them blindly.

Acceptance evidence to produce:

- [ ] Projection failure is repairable without repeating accepted semantic work.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-GIT-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G29](../research/package-catalog.md), [G30](../research/package-catalog.md), [G31](../research/package-catalog.md).
Inherited theory: P20, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-GIT-05

**Version artifacts and evidence.**

Status: **open**. Route: go-git candidate; git2go or controlled CLI alternatives.

C trace: `GIT-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Keep binary/Wasm hashes, build manifests, contracts, migrations, test-suite identity, and results associated with each candidate. Link each materialized source tree to its object snapshot, serializer version, and any structural transformation recipe. Map task/plan snapshots and run manifests to the associated candidate and evidence; share REV identifiers across database and Git exports without creating competing writable authorities.

Prerequisites: `GO-GIT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Link build/evaluation artifacts by digest and manifests rather than stuffing every binary into Git.
- [ ] Define export/import of evidence references and unavailable artifact markers.

Acceptance evidence to produce:

- [ ] A cloned source repository does not falsely claim complete replay evidence.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-GIT-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G29](../research/package-catalog.md), [G30](../research/package-catalog.md), [G31](../research/package-catalog.md).
Inherited theory: P20, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-GIT-06

**Preserve fallback history.**

Status: **open**. Route: go-git candidate; git2go or controlled CLI alternatives.

C trace: `GIT-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Keep known-working artifacts and checkpoints outside candidate write authority; prevent candidate edits or garbage collection from deleting required recovery objects.

Prerequisites: `GO-GIT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Retain known-good release refs alongside independent backup roots and decoder tools.
- [ ] Treat Git reachability and harness retention as coordinated but distinct policies.

Acceptance evidence to produce:

- [ ] Git pruning cannot delete the only usable fallback closure.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-GIT-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G29](../research/package-catalog.md), [G30](../research/package-catalog.md), [G31](../research/package-catalog.md).
Inherited theory: P20, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-GIT-07

**Design storage retention and maintenance.**

Status: **open**. Route: go-git candidate; git2go or controlled CLI alternatives.

C trace: `GIT-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Track reachable versions and shared blobs, protect active/trial/fallback references, and measure physical as well as logical storage growth. Use the shared REV-08 root and pin registry so active tasks, in-flight messages, validation evidence, and recovery generations remain reachable.

Prerequisites: `GO-GIT-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Measure pack growth, object dedup, maintenance pauses and projected-history lag.
- [ ] Run maintenance with pin-aware scheduling and bounded resources.

Acceptance evidence to produce:

- [ ] History cleanup preserves every retained snapshot and does not stall cancellation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-GIT-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G29](../research/package-catalog.md), [G30](../research/package-catalog.md), [G31](../research/package-catalog.md).
Inherited theory: P20, P26, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

