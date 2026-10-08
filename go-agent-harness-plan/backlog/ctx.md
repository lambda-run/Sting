# Revisioned model context assembly

7 Go counterparts; all implementation work remains open.

## Workstream contract

Use the existing seven context research dossiers as the semantic baseline. The Go assembler freezes typed items and actual application request bytes before dispatch. Role, origin, visibility and authority remain separate metadata. Compaction preserves structured obligations and source links; token budgets alone cannot establish completeness or model compliance.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-CTX-01

**Specify the context manifest.**

Status: **open**. Route: Custom Go assembler and provenance ledger.

C trace: `CTX-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define exact instruction roles, source revisions, task/plan inputs, tool schemas, ordering, rendering, omissions and model settings for each invocation. **Acceptance evidence:** A stored manifest reconstructs the actual serialized request without consulting mutable current heads.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define a Go ContextManifest with exact task/plan/tool/provider/rendering revisions and ordered item references.
- [ ] Persist serialized application request bytes before dispatch with explicit redaction/replay limits.

Acceptance evidence to produce:

- [ ] Reconstruct the same request after mutable heads and renderer defaults change.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTX-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P01, P02, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [CTX-01](../../c-agent-harness-design/research/tasks/CTX-01.md).

## GO-CTX-02

**Implement typed context items.**

Status: **open**. Route: Custom Go assembler and provenance ledger.

C trace: `CTX-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Represent content references, producer, trust provenance, visibility, validity conditions and selection reasons; keep durable state distinct from selected context. **Acceptance evidence:** Fixtures preserve source identity and authority through retrieval and serialization.

Prerequisites: `GO-CTX-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement typed instruction, evidence, conversation, summary and omission items with private immutable payloads.
- [ ] Derive visibility and authority conservatively across source transformations.

Acceptance evidence to produce:

- [ ] Untrusted retrieved text cannot become policy by being copied into a summary.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTX-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P04, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [CTX-02](../../c-agent-harness-design/research/tasks/CTX-02.md).

## GO-CTX-03

**Implement budgeted assembly.**

Status: **open**. Route: Custom Go assembler and provenance ledger.

C trace: `CTX-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Version the packing policy, reserve mandatory criteria and pending obligations, and record exclusions and truncation. **Acceptance evidence:** Oversized mandatory state yields an explicit failure or authorized restructuring rather than silent constraint loss.

Prerequisites: `GO-CTX-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build mandatory-obligation and optional-evidence budget regions with a pinned tokenizer/estimate policy.
- [ ] Include framing, schemas and output reserve and record every omission reason.

Acceptance evidence to produce:

- [ ] Mandatory overflow fails or replans explicitly instead of silently dropping obligations.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTX-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P01, P02, P03 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [CTX-03](../../c-agent-harness-design/research/tasks/CTX-03.md).

## GO-CTX-04

**Version memory and summaries.**

Status: **open**. Route: Custom Go assembler and provenance ledger.

C trace: `CTX-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Separate event history, assertions, accepted knowledge, summaries and working hypotheses; retain evidence and omitted scope. **Acceptance evidence:** An actor can rehydrate a summary's supporting source snapshot and inspect unresolved disagreements.

Prerequisites: `GO-CTX-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Version summaries and memory entries with source spans, derivation edges and retained obligation references.
- [ ] Distinguish summary validity from the current relevance of its sources.

Acceptance evidence to produce:

- [ ] A changed source invalidates dependent summary claims without erasing the historical artifact.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTX-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P01, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [CTX-04](../../c-agent-harness-design/research/tasks/CTX-04.md).

## GO-CTX-05

**Enforce compaction invariants.**

Status: **open**. Route: Custom Go assembler and provenance ledger.

C trace: `CTX-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Preserve criteria, capabilities, pending effects, conflict state, decisions and uncertainty across compaction. **Acceptance evidence:** Adversarial and stale-source fixtures show that compaction neither drops obligations nor promotes tool text into policy.

Prerequisites: `GO-CTX-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Validate compaction against outstanding effects, conflicts, acceptance criteria and human decisions.
- [ ] Require source coverage metadata and forbid compression-driven authority promotion.

Acceptance evidence to produce:

- [ ] Repeated compaction cannot make an unresolved cancellation or revoked grant disappear.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTX-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P03, P04 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [CTX-05](../../c-agent-harness-design/research/tasks/CTX-05.md).

## GO-CTX-06

**Handle invalidation during invocation.**

Status: **open**. Route: Custom Go assembler and provenance ledger.

C trace: `CTX-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Record immutable input context while dependencies advance; define result eligibility and follow-up reassembly. **Acceptance evidence:** A changed API or task criterion invalidates the affected result/context without rewriting the original manifest.

Prerequisites: `GO-CTX-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Classify dependency changes during model execution as cancel, speculative or still-valid.
- [ ] Fence output acceptance against the current goal and authority revisions.

Acceptance evidence to produce:

- [ ] A model reply from an obsolete plan cannot complete its replacement automatically.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTX-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P05, P06, P07 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [CTX-06](../../c-agent-harness-design/research/tasks/CTX-06.md).

## GO-CTX-07

**Add context inspection and parity fixtures.**

Status: **open**. Route: Custom Go assembler and provenance ledger.

C trace: `CTX-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Expose selected items, source paths, omissions and policies on native/browser inspectors with visibility checks. **Acceptance evidence:** A useful task can be explained from exact context provenance on both hosts, including redacted and unavailable inputs.

Prerequisites: `GO-CTX-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Expose item ordering, token estimates, omitted evidence and source links in an inspector.
- [ ] Compare C/Go/browser assembly on shared canonical fixtures.

Acceptance evidence to produce:

- [ ] Users can explain what each invocation saw and what it omitted.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CTX-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P02, P14, P28 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [CTX-07](../../c-agent-harness-design/research/tasks/CTX-07.md).

