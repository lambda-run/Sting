# Protocol, language and fault validation

9 Go counterparts; all implementation work remains open.

## Workstream contract

Use a shared transition specification with named atomicity points. Go race testing, synctest and property generators cover different risks and do not constitute a whole-system proof. Keep the existing bounded C-contract exploration as prior evidence only; a Go adapter needs its own correspondence and fault tests.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-VAL-01

**Write the invariant checklist.**

Status: **open**. Route: Go fuzz/race/property tests plus shared state models.

C trace: `VAL-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Cover version consistency, mailbox bounds, no stale writer after handoff, retained fallback, effect reconciliation, and capability enforcement.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Write invariants for authority, head generations, receipt validity, actor ownership and retention closure.
- [ ] Map each invariant to transitions, adversarial schedules and observable evidence.

Acceptance evidence to produce:

- [ ] Every claimed guarantee names its assumptions and at least one failing mutant.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VAL-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P07, P12, P22, P26, P27, P28, P29, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VAL-02

**Test actor scheduling and cancellation.**

Status: **open**. Route: Go fuzz/race/property tests plus shared state models.

C trace: `VAL-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Exercise bounded queues, fairness, cancellation races, child failure, stale completion, and shutdown with outstanding work. Validate MSG acceptance/completion distinctions, cancellation-versus-commit races, restart generations, and duplicate or out-of-order delivery.

Prerequisites: `GO-VAL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Test mailbox limits, actor turn ownership, cancellation trees and supervision budgets.
- [ ] Combine race instrumentation, fake clocks and explicit scheduler traces.

Acceptance evidence to produce:

- [ ] Cancellation under saturation settles resources without relying on fortunate goroutine scheduling.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VAL-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P07, P12, P22, P26, P27, P28, P29, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VAL-03

**Test compiler and contract analysis.**

Status: **open**. Route: Go fuzz/race/property tests plus shared state models.

C trace: `VAL-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Cover macros, multiple configurations, generated code, symbol moves, ABI/layout changes, aliases, indirect calls, and analysis timeouts. Use LNG-12 fixtures for additional languages, stale server replies, Unicode coordinates, embedded-language source maps, external-scanner failures, and incomplete semantic coverage.

Prerequisites: `GO-VAL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Test complete native-schema coverage, configuration variants and semantic edit preconditions.
- [ ] Include generated/embedded code, invalid input and ambiguous correspondence.

Acceptance evidence to produce:

- [ ] Unsupported semantics remain explicit rather than passing a reduced test corpus.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VAL-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P07, P12, P22, P26, P27, P28, P29, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VAL-04

**Test transaction serializability claims.**

Status: **open**. Route: Go fuzz/race/property tests plus shared state models.

C trace: `VAL-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Inject interleaved reads/writes, simultaneous publish attempts, stale context, contention, coordinator loss, and abandoned candidate views.

Prerequisites: `GO-VAL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Explore concurrent positive/negative reads and conditional publications against a reference model.
- [ ] Test generation ABA, predicate membership and stale authority races.

Acceptance evidence to produce:

- [ ] No schedule permits two mutually invalid candidates to publish under the stated isolation contract.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VAL-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P07, P12, P22, P26, P27, P28, P29, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VAL-05

**Inject persistence and activation faults.**

Status: **open**. Route: Go fuzz/race/property tests plus shared state models.

C trace: `VAL-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Crash at journal/checkpoint/ref/activation boundaries; test disk-full, corrupted inputs, hangs, OOM, and failed migrations without losing retained evidence.

Prerequisites: `GO-VAL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Inject faults around append, head commit, checkpoint pin, migration and activation records.
- [ ] Exercise disk-full and lost acknowledgements as well as process crashes.

Acceptance evidence to produce:

- [ ] Recovery reaches a specified allowed state with no missing acknowledged object closure.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VAL-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P07, P12, P22, P26, P27, P28, P29, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VAL-06

**Fuzz high-risk interfaces.**

Status: **open**. Route: Go fuzz/race/property tests plus shared state models.

C trace: `VAL-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Target parsers, serialization, message schemas, structural edit inputs, path handling, and capability brokers with reproducible corpora.

Prerequisites: `GO-VAL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Fuzz canonical decoders, stream parsers, path adapters, schema exporters and transformation selectors.
- [ ] Bound inputs and retain minimized cases with versioned provider configuration.

Acceptance evidence to produce:

- [ ] Malformed data cannot produce unchecked allocations, hangs or unauthorized operations.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VAL-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P07, P12, P22, P26, P27, P28, P29, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VAL-07

**Test effect recovery with a fake external service.**

Status: **open**. Route: Go fuzz/race/property tests plus shared state models.

C trace: `VAL-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Exercise success-before-acknowledgment, duplicate delivery, lost acknowledgments, and unsupported idempotency; measure repeated or uncertain effects.

Prerequisites: `GO-VAL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Use a fake external service that can execute then lose the response or duplicate replies.
- [ ] Test idempotency expiry, late settlement and cancelled attempts.

Acceptance evidence to produce:

- [ ] Recovery does not confuse transport failure with nonexecution.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VAL-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P07, P12, P22, P26, P27, P28, P29, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VAL-08

**Test the actual isolation profiles.**

Status: **open**. Route: Go fuzz/race/property tests plus shared state models.

C trace: `VAL-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Attempt prohibited file/network access, excessive allocation/spawn, recovery-store writes, and cross-actor view access within the chosen threat model. Include direct backing-store access, write-through projections, inherited handles, forged actor labels, and stale conflict-resolution attempts.

Prerequisites: `GO-VAL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Run containment tests on actual supported host kernels and backend versions.
- [ ] Probe mount/network/process limits and cleanup after partial startup.

Acceptance evidence to produce:

- [ ] Passing interface mocks is never reported as proof of real isolation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VAL-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P07, P12, P22, P26, P27, P28, P29, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VAL-09

**Run the end-to-end recovery and repair scenario.**

Status: **open**. Route: Go fuzz/race/property tests plus shared state models.

C trace: `VAL-09`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Combine parallel edits, a semantic conflict, candidate failure, fallback, diagnosis, corrected activation, and continued useful work.

Prerequisites: `GO-VAL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Run a complete failed self-edit, rejected candidate, fallback and clean-host restore scenario.
- [ ] Verify current authority, evidence links and unsettled effects after recovery.

Acceptance evidence to produce:

- [ ] The recovered harness remains inspectable and cannot revive historical permissions.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VAL-09`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G55](../research/package-catalog.md), [G56](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).
Inherited theory: P07, P12, P22, P26, P27, P28, P29, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

