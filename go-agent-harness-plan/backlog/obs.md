# Inspection, tracing and replay

6 Go counterparts; all implementation work remains open.

## Workstream contract

The durable event log is authoritative; telemetry is a bounded projection. Correlation includes revision, operation, actor and generation without putting secrets or unbounded IDs into metric labels. Replay displays recorded decisions and does not redispatch live effects. Inspection must work under partial failure and disclose missing/redacted artifacts.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-OBS-01

**Define correlated structured events.**

Status: **open**. Route: Standard Go diagnostics with optional telemetry exporter.

C trace: `OBS-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Include actor, transaction, operation, code, build, schema, and checkpoint IDs without leaking credentials or unlimited payloads. Include message, request, protocol-instance, causation, and actor-incarnation IDs so messaging and edit-conflict timelines are one inspectable causal history. Include task and plan revisions, attempt and manifest IDs, and the authoritative completion decision so a checkbox can be traced to its exact inputs and evidence.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define structured event fields for causal IDs, revisions, generations, resource ownership and outcomes.
- [ ] Separate low-cardinality metrics from detailed access-controlled trace artifacts.

Acceptance evidence to produce:

- [ ] Logs preserve correlation without leaking credentials or exploding metric cardinality.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBS-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G04](../research/package-catalog.md), [G06](../research/package-catalog.md), [G41](../research/package-catalog.md), [G65](../research/package-catalog.md).
Inherited theory: P14, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBS-02

**Build a runtime inspector.**

Status: **open**. Route: Standard Go diagnostics with optional telemetry exporter.

C trace: `OBS-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Expose actor states, mailboxes, dependency/contract relationships, granted capabilities, and current execution versions.

Prerequisites: `GO-OBS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Expose actor frames, mailbox budgets, wait-for edges and pending operations through read-only APIs.
- [ ] Include native workers, database leases and snapshot pins in the same inspector.

Acceptance evidence to produce:

- [ ] A saturated or stuck system can identify which owner holds each scarce resource.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBS-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G04](../research/package-catalog.md), [G06](../research/package-catalog.md), [G41](../research/package-catalog.md), [G65](../research/package-catalog.md).
Inherited theory: P14, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBS-03

**Build an edit and activation timeline.**

Status: **open**. Route: Standard Go diagnostics with optional telemetry exporter.

C trace: `OBS-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Show concurrent proposals, overlap notices, validation outcomes, publication, trial activation, rollback, and repair. Include documentation changes, dependency-based impact decisions, and code/document publication so stale or missing documentation has an inspectable cause.

Prerequisites: `GO-OBS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Render proposal, conflict, evidence, publication and activation events on one revision timeline.
- [ ] Show human decisions and uncertain external effects at their actual ordering points.

Acceptance evidence to produce:

- [ ] A rollback does not erase the fact that an earlier generation dispatched an effect.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBS-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G04](../research/package-catalog.md), [G06](../research/package-catalog.md), [G41](../research/package-catalog.md), [G65](../research/package-catalog.md).
Inherited theory: P14, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBS-04

**Implement bounded trace capture.**

Status: **open**. Route: Standard Go diagnostics with optional telemetry exporter.

C trace: `OBS-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Apply retention, size limits, redaction, and export rules; preserve enough evidence for failure investigation.

Prerequisites: `GO-OBS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Bound trace buffers/export queues and apply visibility/redaction policy before export.
- [ ] Drop or sample diagnostics explicitly while preserving required durable audit events.

Acceptance evidence to produce:

- [ ] Exporter failure cannot block cancellation or publication settlement.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBS-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G04](../research/package-catalog.md), [G06](../research/package-catalog.md), [G41](../research/package-catalog.md), [G65](../research/package-catalog.md).
Inherited theory: P14, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBS-05

**Support controlled replay.**

Status: **open**. Route: Standard Go diagnostics with optional telemetry exporter.

C trace: `OBS-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Replay recorded host responses and scheduling inputs where feasible; flag missing inputs and nondeterministic behavior.

Prerequisites: `GO-OBS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement deterministic event playback against fakes without current host capabilities.
- [ ] Label unavailable payloads and model nondeterminism rather than synthesizing history.

Acceptance evidence to produce:

- [ ] Replay cannot issue network/process effects or claim identical model output from request replay alone.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBS-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G04](../research/package-catalog.md), [G06](../research/package-catalog.md), [G41](../research/package-catalog.md), [G65](../research/package-catalog.md).
Inherited theory: P14, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-OBS-06

**Connect diagnostics to exact source.**

Status: **open**. Route: Standard Go diagnostics with optional telemetry exporter.

C trace: `OBS-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Link crash reports and sanitizer/compiler findings to retained artifacts and the corresponding source/AST context.

Prerequisites: `GO-OBS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Map Go and provider diagnostics through build IDs, native schemas and source correspondences.
- [ ] Retain ambiguous/inlined/generated mappings and exact toolchain context.

Acceptance evidence to produce:

- [ ] A stack frame never becomes unqualified evidence about a different source revision.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OBS-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G04](../research/package-catalog.md), [G06](../research/package-catalog.md), [G41](../research/package-catalog.md), [G65](../research/package-catalog.md).
Inherited theory: P14, P26, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

