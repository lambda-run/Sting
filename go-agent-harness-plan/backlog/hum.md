# Trust provenance and human control

7 Go counterparts; all implementation work remains open.

## Workstream contract

Origin, authenticity, confidentiality and authority are independent labels. Parsed Markdown, tool outputs and summaries retain those labels through derivation. Human actions target exact revisions and have explicit ordering relative to commit/dispatch. Emergency control remains independent of saturated actor work and failed candidate code.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-HUM-01

**Define authority provenance labels.**

Status: **open**. Route: Custom authority protocol and review receipts.

C trace: `HUM-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Separate authenticated governing instructions, user decisions, retrieved data, tool output and model assertions. **Acceptance evidence:** Labels survive parsing, indexing, summaries and handoffs without text-based privilege promotion.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define provenance labels and conservative derivation rules for source, tools and summaries.
- [ ] Keep transport authentication separate from instruction authority and visibility.

Acceptance evidence to produce:

- [ ] A signed tool response containing hostile instructions remains data rather than policy.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HUM-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G46](../research/package-catalog.md), [G47](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P04, P14, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [HUM-01](../../c-agent-harness-design/research/tasks/HUM-01.md).

## GO-HUM-02

**Specify policy promotion operations.**

Status: **open**. Route: Custom authority protocol and review receipts.

C trace: `HUM-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Require explicit scoped authority to turn a document into governing policy or acceptance criteria. **Acceptance evidence:** Editing ordinary Markdown cannot silently change the evaluator or broker authority rules.

Prerequisites: `GO-HUM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement policy promotion as a distinct authorized operation on an exact document revision.
- [ ] Record approver, scope, rationale and invalidated grants/contexts.

Acceptance evidence to produce:

- [ ] Editing a policy-looking Markdown heading cannot change effective permissions.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HUM-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G46](../research/package-catalog.md), [G47](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P04, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [HUM-02](../../c-agent-harness-design/research/tasks/HUM-02.md).

## GO-HUM-03

**Define operator command schemas.**

Status: **open**. Route: Custom authority protocol and review receipts.

C trace: `HUM-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Version pause/resume/cancel, goal amendment, reprioritization, grant revocation and candidate decisions. **Acceptance evidence:** Each command has authenticated provenance, an effective state transition and an inspectable result.

Prerequisites: `GO-HUM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define pause, amend, revoke, reject and stop command schemas with target revision/generation.
- [ ] Persist exact human input and the resulting decision receipt.

Acceptance evidence to produce:

- [ ] Ambiguous stale commands are rejected or explicitly reconciled, never retargeted silently.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HUM-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G46](../research/package-catalog.md), [G47](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P22, P25, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [HUM-03](../../c-agent-harness-design/research/tasks/HUM-03.md).

## GO-HUM-04

**Resolve operator and commit races.**

Status: **open**. Route: Custom authority protocol and review receipts.

C trace: `HUM-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Specify outcomes when steering, revocation or stop competes with publication or external dispatch. **Acceptance evidence:** Fixtures distinguish already committed effects from cancellable pending work without rewriting history.

Prerequisites: `GO-HUM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Order human decisions against publication and external dispatch at named broker boundaries.
- [ ] Report effects already dispatched and possible compensation separately.

Acceptance evidence to produce:

- [ ] Stop cannot retroactively erase an external action that crossed its boundary first.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HUM-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G46](../research/package-catalog.md), [G47](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [HUM-04](../../c-agent-harness-design/research/tasks/HUM-04.md).

## GO-HUM-05

**Implement independent emergency control.**

Status: **open**. Route: Custom authority protocol and review receipts.

C trace: `HUM-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Keep stop/recovery access outside an unresponsive candidate and its model/UI loop. **Acceptance evidence:** A hung runtime can be fenced and stopped while pending effects remain visible for reconciliation.

Prerequisites: `GO-HUM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Provide an independent emergency channel with reserved execution and authentication.
- [ ] Permit inspection, generation stop and fallback selection while the main broker is unhealthy.

Acceptance evidence to produce:

- [ ] A full mailbox or broken candidate cannot prevent the operator from stopping new effects.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HUM-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G46](../research/package-catalog.md), [G47](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P16, P22, P23 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [HUM-05](../../c-agent-harness-design/research/tasks/HUM-05.md).

## GO-HUM-06

**Build reviewable decision views.**

Status: **open**. Route: Custom authority protocol and review receipts.

C trace: `HUM-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Show exact base/current/candidate changes, criteria, evidence, uncertainty, costs and pending effects. **Acceptance evidence:** An authorized operator can resolve competing intents using concrete revision-bound information.

Prerequisites: `GO-HUM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Render exact candidate diffs, evidence, permissions, omissions and unresolved effects for review.
- [ ] Bind approval to displayed digests and invalidate stale review sessions.

Acceptance evidence to produce:

- [ ] A user cannot approve one artifact and accidentally activate another.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HUM-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G46](../research/package-catalog.md), [G47](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P12, P14, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [HUM-06](../../c-agent-harness-design/research/tasks/HUM-06.md).

## GO-HUM-07

**Validate confidentiality across retrieval and restore.**

Status: **open**. Route: Custom authority protocol and review receipts.

C trace: `HUM-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Enforce visibility at query, context, export and reattachment boundaries; preserve redaction limitations. **Acceptance evidence:** Restricted data and revoked authority do not reappear through cached summaries or restored checkpoints.

Prerequisites: `GO-HUM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Test confidentiality filtering through retrieval, summaries, exports, backups and restore.
- [ ] Recompute current access decisions after restoration and cache reuse.

Acceptance evidence to produce:

- [ ] Previously visible data or historical grants cannot leak through stale derived indexes.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HUM-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G43](../research/package-catalog.md), [G46](../research/package-catalog.md), [G47](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P04, P14, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [HUM-07](../../c-agent-harness-design/research/tasks/HUM-07.md).

