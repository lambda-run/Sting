# Component ownership and effect contracts

7 Go counterparts; all implementation work remains open.

## Workstream contract

Descriptors link source declarations to owned resources, effects and lifecycle states. Go's GC removes some manual deallocation hazards but not alias races, native-pointer lifetime errors or leaked pins/processes. Unknown analysis is a first-class outcome; static analysis complements runtime enforcement rather than replacing it.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-CTR-01

**Define component descriptors.**

Status: **open**. Route: Custom descriptors and analyzers; optional Gobra experiments.

C trace: `CTR-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Declare provided/required services, message schemas, owned state, resources, supported code/schema versions, and capability requirements.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define descriptors for actor, provider, store, tool and host components in a versioned schema.
- [ ] Generate Go accessors and link descriptors to exact source declarations.

Acceptance evidence to produce:

- [ ] A descriptor from another source revision cannot certify the running component.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTR-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G27](../research/package-catalog.md), [G57](../research/package-catalog.md).
Inherited theory: P10, P12, P17, P18, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CTR-02

**Define ownership contracts.**

Status: **open**. Route: Custom descriptors and analyzers; optional Gobra experiments.

C trace: `CTR-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Represent copying, borrowing, transfer, lifetime, and retention rules at actor and tool boundaries; choose enforceable conventions for the initial C API.

Prerequisites: `GO-CTR-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Specify immutable values, borrowed views, owned closers and transferred buffers per API.
- [ ] Add targeted analyzers or assertions for escaping aliases and missing Close ownership.

Acceptance evidence to produce:

- [ ] Shared slice mutation or use after lease expiry is caught in representative fixtures.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTR-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G27](../research/package-catalog.md), [G57](../research/package-catalog.md).
Inherited theory: P10, P12, P17, P18, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CTR-03

**Define effect declarations.**

Status: **open**. Route: Custom descriptors and analyzers; optional Gobra experiments.

C trace: `CTR-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Classify pure/local computation, filesystem changes, network requests, and other host-mediated effects; distinguish declared, observed, and inferred behavior.

Prerequisites: `GO-CTR-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Declare filesystem, network, process, database and authority effects separately.
- [ ] Connect static effect estimates with the live capability broker's allowlist.

Acceptance evidence to produce:

- [ ] An unknown effect requires a conservative policy instead of implicit permission.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTR-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G27](../research/package-catalog.md), [G57](../research/package-catalog.md).
Inherited theory: P10, P12, P17, P18, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CTR-04

**Validate reactive dependencies.**

Status: **open**. Route: Custom descriptors and analyzers; optional Gobra experiments.

C trace: `CTR-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Compute activation/deactivation order and detect missing providers, dependency cycles, and incompatible contracts.

Prerequisites: `GO-CTR-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Track reactive reads through the query engine rather than ordinary untracked getters.
- [ ] Reject or mark impure evaluators that read clocks, environment or host files without receipts.

Acceptance evidence to produce:

- [ ] Changing a hidden input cannot leave a supposedly valid memoized result.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTR-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G27](../research/package-catalog.md), [G57](../research/package-catalog.md).
Inherited theory: P10, P12, P17, P18, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CTR-05

**Implement resource lifecycle tracking.**

Status: **open**. Route: Custom descriptors and analyzers; optional Gobra experiments.

C trace: `CTR-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Tie registrations, timers, subscriptions, and handles to an owner; test acquisition failure and cleanup ordering.

Prerequisites: `GO-CTR-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement resource registries for connections, rows, PTYs, workers, pins and subscriptions.
- [ ] Associate each with attempt/generation and idempotent release/expiry behavior.

Acceptance evidence to produce:

- [ ] Fenced owner failure releases or visibly quarantines every owned resource.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTR-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G27](../research/package-catalog.md), [G57](../research/package-catalog.md).
Inherited theory: P10, P12, P17, P18, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CTR-06

**Link descriptors to source and runtime evidence.**

Status: **open**. Route: Custom descriptors and analyzers; optional Gobra experiments.

C trace: `CTR-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Generate or validate metadata against code where possible; record where a declaration still relies on author correctness or runtime checking.

Prerequisites: `GO-CTR-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Bind descriptor checks and runtime traces to build/source/version-set evidence.
- [ ] Preserve differences between inferred, declared and observed effects.

Acceptance evidence to produce:

- [ ] A passing declaration check cannot mask an observed forbidden host effect.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTR-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G27](../research/package-catalog.md), [G57](../research/package-catalog.md).
Inherited theory: P10, P12, P17, P18, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CTR-07

**Define unknown-analysis behavior.**

Status: **open**. Route: Custom descriptors and analyzers; optional Gobra experiments.

C trace: `CTR-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Conservatively expand affected validation or serialize changes when contracts cannot be established; never treat an incomplete graph as a correctness proof.

Prerequisites: `GO-CTR-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define unknown, incomplete, unsupported and failed analysis results in component validation.
- [ ] Require acceptance policy to state when uncertainty is permitted.

Acceptance evidence to produce:

- [ ] An incomplete call graph cannot certify that a dangerous capability is unused.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTR-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G27](../research/package-catalog.md), [G57](../research/package-catalog.md).
Inherited theory: P10, P12, P17, P18, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

