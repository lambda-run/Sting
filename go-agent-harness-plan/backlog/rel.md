# Packaging, operations and contributor docs

6 Go counterparts; all implementation work remains open.

## Workstream contract

Release profiles state their entire runtime/development closure and compatibility set. Installation and repair must work from explicit manifests, including offline cases. Documentation is managed Markdown with revisioned examples and recovery evidence. Publishing a package or release remains a separate future action, not performed by this planning task.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-REL-01

**Package distinct execution and development profiles.**

Status: **open**. Route: Profile manifests, small CLI and independent repair distribution.

C trace: `REL-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Keep the small runnable agent separate from optional compiler/indexing, Git/FUSE management, and sandbox tooling; publish full dependency accounting for each. Publish a capability matrix per language/profile and ship optional pinned language packs; account for semantic-worker dependencies and their resource usage separately from the C core.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Package broker-only, development, isolated Linux, browser-local and browser-client profiles separately.
- [ ] Include exact provider/native/UI artifacts and supported capability manifests.

Acceptance evidence to produce:

- [ ] Users can tell which operations work offline and which require external runtimes.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REL-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G51](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P20, P24, P29, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REL-02

**Build a minimal operational CLI.**

Status: **open**. Route: Profile manifests, small CLI and independent repair distribution.

C trace: `REL-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Support run, inspect, candidate status, validate, activate, rollback, history, and export through the same version/capability interfaces.

Prerequisites: `GO-REL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Design CLI commands for run, inspect, pause, cancel, proposals, versions, backup and repair.
- [ ] Make destructive/authority-changing operations target exact IDs and return decision receipts.

Acceptance evidence to produce:

- [ ] Stale CLI views cannot approve or activate a different candidate implicitly.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REL-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G51](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P20, P24, P29, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REL-03

**Document installation and compatibility.**

Status: **open**. Route: Profile manifests, small CLI and independent repair distribution.

C trace: `REL-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> List supported platforms, host prerequisites, model access, credentials, build requirements, and browser restrictions. Author and publish this documentation through the MD contract, bound to the supported release and platform revisions.

Prerequisites: `GO-REL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Write installation and compatibility tables with toolchain/kernel/browser prerequisites.
- [ ] Distinguish optional accelerators from mandatory runtime dependencies.

Acceptance evidence to produce:

- [ ] A clean-host installation follows declared inputs without hidden downloads.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REL-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G51](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P20, P24, P29, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REL-04

**Publish the recovery runbook.**

Status: **open**. Route: Profile manifests, small CLI and independent repair distribution.

C trace: `REL-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Explain startup selection, fallback retention, storage failures, external-effect uncertainty, manual repair, and safe history cleanup. Keep the runbook revision linked to compatible runtime/schema and recovery versions, with a retained Markdown export available during repair.

Prerequisites: `GO-REL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Publish an offline recovery runbook and include independent verification/restore tools.
- [ ] Exercise missing database, corrupt current binary and incomplete backup cases.

Acceptance evidence to produce:

- [ ] The documented repair path works without starting the failed harness.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REL-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G51](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P20, P24, P29, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REL-05

**Define release provenance and updates.**

Status: **open**. Route: Profile manifests, small CLI and independent repair distribution.

C trace: `REL-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Attach manifests and compatibility information to artifacts, decide integrity/signing policy, and test upgrades and rollback across supported releases.

Prerequisites: `GO-REL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define signed release metadata, SBOM/native provenance and upgrade/rollback eligibility.
- [ ] Separate distribution authenticity from harness acceptance authority.

Acceptance evidence to produce:

- [ ] A correctly signed but incompatible version set is rejected before activation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REL-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G51](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P20, P24, P29, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-REL-06

**Prepare contributor and architecture documentation.**

Status: **open**. Route: Profile manifests, small CLI and independent repair distribution.

C trace: `REL-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Explain interfaces, invariants, ownership, semantic-edit workflow, test evidence, benchmark reproduction, and outstanding limitations.

Prerequisites: `GO-REL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Document module boundaries, ownership, provider schemas and contribution qualification gates.
- [ ] Generate API/schema examples from pinned fixtures and require documentation impact review.

Acceptance evidence to produce:

- [ ] A contributor can add a provider without weakening full-fidelity or authority contracts.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-REL-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G51](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P20, P24, P29, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

