# Self-modification and experiments

7 Go counterparts; all implementation work remains open.

## Workstream contract

Self-modification uses the same revisioned proposal and evidence contracts as ordinary edits. Candidate authors do not gain evaluator or activation authority. The core is modifiable, while an independent bootstrap and retained closure make specified failures recoverable. Experiments are bounded and preserve failed evidence.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-EVO-01

**Expose version-aware self inspection.**

Status: **open**. Route: Go semantic edits plus independent evaluator and activation.

C trace: `EVO-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Let agents query their active code, source snapshot, contracts, traces, capabilities, and pending edit transactions through bounded tools. Expose the task revision, plan snapshot, run manifest, accepted evidence, and revision diffs as well as the executing code.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Expose exact runtime/source/build/version-set inspection through read-only provider APIs.
- [ ] Map diagnostics and actor transitions to retained source revisions.

Acceptance evidence to produce:

- [ ] The agent can identify its running build without trusting mutable source paths.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-EVO-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G41](../research/package-catalog.md), [G59](../research/package-catalog.md).
Inherited theory: P12, P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-EVO-02

**Implement failure diagnosis to edit proposals.**

Status: **open**. Route: Go semantic edits plus independent evaluator and activation.

C trace: `EVO-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Attach each proposed change to an observed failure or measured opportunity and record its intended behavior and affected components.

Prerequisites: `GO-EVO-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Turn failure evidence into a typed diagnosis and edit proposal against a pinned snapshot.
- [ ] Preserve uncertainty and alternative explanations rather than rewriting the failure record.

Acceptance evidence to produce:

- [ ] Proposed repairs reference the exact reproducer and affected contract.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-EVO-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G41](../research/package-catalog.md), [G59](../research/package-catalog.md).
Inherited theory: P12, P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-EVO-03

**Run bounded parallel candidate experiments.**

Status: **open**. Route: Go semantic edits plus independent evaluator and activation.

C trace: `EVO-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Give subagents independent snapshots, budgets, and evaluation tasks; collect results without enabling uncontrolled recursive spawning.

Prerequisites: `GO-EVO-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Admit parallel candidates under shared CPU/memory/model/effect budgets.
- [ ] Isolate candidate stores and forbid live-authority inheritance.

Acceptance evidence to produce:

- [ ] Speculative runs cannot publish or exceed parent reservations by branching.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-EVO-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G41](../research/package-catalog.md), [G59](../research/package-catalog.md).
Inherited theory: P12, P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-EVO-04

**Separate candidate authorship from evaluation authority.**

Status: **open**. Route: Go semantic edits plus independent evaluator and activation.

C trace: `EVO-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Keep the active acceptance policy and baseline tests outside the candidate's write authority; version proposed evaluator changes through a separate controlled process. Apply the same separation to task acceptance criteria: a candidate may propose changes but cannot weaken the criteria governing its own evaluation.

Prerequisites: `GO-EVO-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Separate author, evaluator, policy owner and activator principals/capabilities.
- [ ] Bind evaluation to candidate digest and immutable criteria.

Acceptance evidence to produce:

- [ ] A candidate that edits its own tests or policy cannot automatically certify itself.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-EVO-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G41](../research/package-catalog.md), [G59](../research/package-catalog.md).
Inherited theory: P12, P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-EVO-05

**Measure regressions and improvements.**

Status: **open**. Route: Go semantic edits plus independent evaluator and activation.

C trace: `EVO-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use a fixed development suite and held-out checks; compare task correctness, resource use, latency, cost, and stability with retained baselines.

Prerequisites: `GO-EVO-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Measure functional regressions, resource cost and supported-profile coverage on fixed workloads.
- [ ] Retain failed and inconclusive results with evaluator version.

Acceptance evidence to produce:

- [ ] A faster candidate with reduced AST coverage cannot count as an improvement.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-EVO-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G41](../research/package-catalog.md), [G59](../research/package-catalog.md).
Inherited theory: P12, P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-EVO-06

**Add staged activation and stop rules.**

Status: **open**. Route: Go semantic edits plus independent evaluator and activation.

C trace: `EVO-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Require bounded trials, explicit promotion criteria, rollback triggers, and cost/iteration ceilings for autonomous improvement.

Prerequisites: `GO-EVO-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Use staged activation with stop rules for errors, resource regression and ambiguous effects.
- [ ] Preserve fallback closure until the acceptance window is satisfied.

Acceptance evidence to produce:

- [ ] Repeated unhealthy candidates exhaust a budget instead of causing endless self-restarts.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-EVO-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G41](../research/package-catalog.md), [G59](../research/package-catalog.md).
Inherited theory: P12, P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-EVO-07

**Preserve the experiment history.**

Status: **open**. Route: Go semantic edits plus independent evaluator and activation.

C trace: `EVO-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Record rejected changes, failing traces, test identities, decisions, and successful repairs so subsequent agents can use actual evidence.

Prerequisites: `GO-EVO-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Store experiment lineage, hypotheses, candidate revisions and acceptance/rejection reasons.
- [ ] Link reused evidence to its dependency receipts and current evaluation decision.

Acceptance evidence to produce:

- [ ] Historical successful experiments remain distinguishable from the currently active version.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-EVO-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G41](../research/package-catalog.md), [G59](../research/package-catalog.md).
Inherited theory: P12, P23, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

