# Complete model and tool operation lifecycles

7 Go counterparts; all implementation work remains open.

## Workstream contract

Operation state is more precise than an error return. Distinguish prepared, dispatched, streaming, completed, cancelled and outcome-unknown, with separate effect settlement. SDK retries, subprocess descendants, background services and artifact handles participate in the same durable ownership protocol. Late results remain attributable without advancing superseded attempts.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-OPS-01

**Specify operation state machines.**

Status: **open**. Route: Custom journal/fences around SDK, process and PTY adapters.

C trace: `OPS-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Separate receipt, acceptance, dispatch, progress, settlement, cancellation and uncertainty. **Acceptance evidence:** Each state has allowed transitions, durable fields and owner/incarnation rules.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define normalized operation transitions and named dispatch/settlement points for models and tools.
- [ ] Store attempt/generation, argument artifact, grant decision and resource reservation.

Acceptance evidence to produce:

- [ ] Timeout, cancellation and provider rejection remain distinct observable states.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OPS-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G42](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md).
Inherited theory: P21, P22, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [OPS-01](../../c-agent-harness-design/research/tasks/OPS-01.md).

## GO-OPS-02

**Validate streamed model requests.**

Status: **open**. Route: Custom journal/fences around SDK, process and PTY adapters.

C trace: `OPS-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Handle partial framing, Unicode and arguments; gate dispatch on complete schema-valid authorized requests. **Acceptance evidence:** Malformed or interrupted streams never execute a partial tool request.

Prerequisites: `GO-OPS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Accumulate bounded stream fragments into complete tool requests with schema validation.
- [ ] Keep raw/normalized correspondence and reject duplicates or malformed argument envelopes.

Acceptance evidence to produce:

- [ ] Partial arguments cannot execute and interrupted responses remain inspectable.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OPS-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G42](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md).
Inherited theory: P04, P21, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [OPS-02](../../c-agent-harness-design/research/tasks/OPS-02.md).

## GO-OPS-03

**Implement retry and reconciliation policy.**

Status: **open**. Route: Custom journal/fences around SDK, process and PTY adapters.

C trace: `OPS-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Classify known failures versus unknown outcomes and preserve external correlation/idempotency keys. **Acceptance evidence:** Success-before-acknowledgement does not cause blind duplicate dispatch.

Prerequisites: `GO-OPS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Inspect SDK retry defaults and classify each retry by idempotency and reconciliation support.
- [ ] Retain provider request IDs and possible duplicate billing/execution uncertainty.

Acceptance evidence to produce:

- [ ] A lost acknowledgement cannot trigger an unqualified exactly-once claim.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OPS-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G42](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md).
Inherited theory: P21, P26 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [OPS-03](../../c-agent-harness-design/research/tasks/OPS-03.md).

## GO-OPS-04

**Define PTY and subprocess sessions.**

Status: **open**. Route: Custom journal/fences around SDK, process and PTY adapters.

C trace: `OPS-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Specify stdin/EOF, stream handling, process groups, working snapshots, descendants and exit status. **Acceptance evidence:** Cancellation settles owned processes and reports any unresolved descendants or effects.

Prerequisites: `GO-OPS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement Unix process groups/PTYs and a separate Windows job/ConPTY adapter plan.
- [ ] Define stdin, resize, signals, output drain limits and descendant cancellation escalation.

Acceptance evidence to produce:

- [ ] A grandchild holding stdout cannot keep the operation unbounded after cancellation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OPS-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G42](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md).
Inherited theory: P16, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [OPS-04](../../c-agent-harness-design/research/tasks/OPS-04.md).

## GO-OPS-05

**Manage background services and artifacts.**

Status: **open**. Route: Custom journal/fences around SDK, process and PTY adapters.

C trace: `OPS-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Add owned service/port handles, health, expiry and bounded artifact-backed output. **Acceptance evidence:** Long output and background tools survive inspection without unbounded inline memory or leaked services.

Prerequisites: `GO-OPS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Give background services and artifacts leases, owners, health states and cleanup policies.
- [ ] Separate output-file completion from process completion and verify artifact manifests.

Acceptance evidence to produce:

- [ ] An abandoned service cannot survive indefinitely with unowned ports or credentials.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OPS-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G42](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md).
Inherited theory: P16, P20, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [OPS-05](../../c-agent-harness-design/research/tasks/OPS-05.md).

## GO-OPS-06

**Fence late replies and restored operations.**

Status: **open**. Route: Custom journal/fences around SDK, process and PTY adapters.

C trace: `OPS-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Validate actor/task generations and reattach resources only under current authority. **Acceptance evidence:** A stale reply is retained as evidence but cannot advance a replacement attempt.

Prerequisites: `GO-OPS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Validate operation and owner generations when accepting every async result.
- [ ] Archive stale replies and require explicit reuse under a new attempt.

Acceptance evidence to produce:

- [ ] Restoring a frame cannot make a pre-cancellation reply advance current state.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OPS-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G42](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md).
Inherited theory: P18, P21, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [OPS-06](../../c-agent-harness-design/research/tasks/OPS-06.md).

## GO-OPS-07

**Extend controlled backends and parity tests.**

Status: **open**. Route: Custom journal/fences around SDK, process and PTY adapters.

C trace: `OPS-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Inject malformed output, timeouts, duplicates, cancellation, cost uncertainty and documentation failures. **Acceptance evidence:** Native/browser adapters expose equivalent supported semantics and explicit host differences.

Prerequisites: `GO-OPS-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Extend fake backends with streaming truncation, execute-then-disconnect and delayed descendant exit.
- [ ] Run the same lifecycle traces on native and browser adapters where supported.

Acceptance evidence to produce:

- [ ] Adapter parity reports include unsupported states and uncertain outcomes explicitly.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-OPS-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G42](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md).
Inherited theory: P22, P27, P28 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [OPS-07](../../c-agent-harness-design/research/tasks/OPS-07.md).

