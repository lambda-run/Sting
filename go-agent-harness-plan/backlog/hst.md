# Host interfaces and model adapters

8 Go counterparts; all implementation work remains open.

## Workstream contract

The host is the only route to processes, network, secrets and external effects. A context controls cooperative execution; durable authorization and generation fencing are separate. SDKs normalize transport, while the harness owns parsing, retries, budgets, tool execution and evidence. Fakes must exercise ambiguous outcomes rather than always returning clean failures.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-HST-01

**Specify the host capability interface.**

Status: **open**. Route: Narrow Go ports wrapping official SDKs and transports.

C trace: `HST-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define async network, storage, time, randomness, tool execution, logging, and cancellation contracts for native and browser hosts.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define Go ports for model streams, tool effects, secrets, workspace views and process sessions.
- [ ] Require request/attempt IDs, current grant and resource reservation on dispatch.

Acceptance evidence to produce:

- [ ] No adapter receives ambient unrestricted broker credentials or writable store access.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HST-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-HST-02

**Implement one model adapter.**

Status: **open**. Route: Narrow Go ports wrapping official SDKs and transports.

C trace: `HST-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Support streaming, structured tool requests, failures, retry limits, and usage accounting; keep model-provider specifics outside the actor scheduler.

Prerequisites: `GO-HST-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Wrap one official model SDK behind normalized streaming and terminal-state events.
- [ ] Capture exact request artifact, provider request ID and usage settlement without live secrets.

Acceptance evidence to produce:

- [ ] Interrupted responses and tool fragments remain inspectable and cannot execute prematurely.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HST-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-HST-03

**Harden stream and message parsing.**

Status: **open**. Route: Narrow Go ports wrapping official SDKs and transports.

C trace: `HST-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Handle partial input, oversized frames, malformed JSON or protocol data, invalid Unicode where relevant, and disconnects with bounded memory.

Prerequisites: `GO-HST-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement bounded event/JSON decoding with explicit duplicate-key and argument-completion rules.
- [ ] Retain raw-to-normalized event correspondence and reject malformed tool envelopes.

Acceptance evidence to produce:

- [ ] Truncated or reordered arguments never become a valid tool request by accident.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HST-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-HST-04

**Build tool dispatch and validation.**

Status: **open**. Route: Narrow Go ports wrapping official SDKs and transports.

C trace: `HST-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Validate request schemas and granted capabilities before dispatch; give every request a durable identity and structured result. Expose MD document tools with revisioned prompt/schema contracts and actionable validation failures. Completion requests must include the documentation evidence required for their task or change class. Dispatch structural queries and edit proposals according to LNG capability declarations. Language-server edits and commands must cross the same broker validation and authority boundary as model tools.

Prerequisites: `GO-HST-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Validate tool schemas, authority, target snapshot and budget before recording effect intent.
- [ ] Route filesystem mutations to managed operations and external effects to the journal.

Acceptance evidence to produce:

- [ ] An SDK-provided convenience runner cannot bypass the broker's validators.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HST-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-HST-05

**Implement authenticated transport.**

Status: **open**. Route: Narrow Go ports wrapping official SDKs and transports.

C trace: `HST-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use maintained TLS/HTTP facilities and explicit credential routing; document bundled dependencies and avoid embedding provider secrets in browser artifacts.

Prerequisites: `GO-HST-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement TLS/authenticated transport and browser origin/session policy at the host edge.
- [ ] Separate connection identity, content provenance and per-operation permission.

Acceptance evidence to produce:

- [ ] Reconnecting an authenticated client does not restore expired grants.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HST-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-HST-06

**Create a controlled model and tool backend.**

Status: **open**. Route: Narrow Go ports wrapping official SDKs and transports.

C trace: `HST-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Supply reproducible responses, delays, errors, and timeouts for scheduler, replay, recovery, and throughput experiments. Add controlled outputs that omit required sections, cite stale nodes, or request completion with missing documentation to verify enforcement independently of model cooperation.

Prerequisites: `GO-HST-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build a fake provider/tool service with lost acknowledgements, duplicate requests and delayed replies.
- [ ] Log controllable transport and execution boundaries for deterministic schedules.

Acceptance evidence to produce:

- [ ] The test backend can represent executed-but-response-lost rather than only success/failure.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HST-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-HST-07

**Define capability revocation and cleanup.**

Status: **open**. Route: Narrow Go ports wrapping official SDKs and transports.

C trace: `HST-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Track resource owners, revoke access when required, and specify what cancellation or component unloading can actually undo.

Prerequisites: `GO-HST-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement revocation epochs, descendant cancellation and resource/secret cleanup.
- [ ] Fence queued and late dispatch at the last host boundary.

Acceptance evidence to produce:

- [ ] A revoked tool waiting in a queue cannot execute after capacity becomes available.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HST-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-HST-08

**Set context and cost budgets.**

Status: **open**. Route: Narrow Go ports wrapping official SDKs and transports.

C trace: `HST-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Bound retained context, tool output, retries, parallel model requests, and child-agent spending; expose truncation and compaction decisions.

Prerequisites: `GO-HST-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Reserve model concurrency, context tokens and spend at ancestor attempt scope.
- [ ] Reconcile actual usage and ambiguous billing separately from estimate release.

Acceptance evidence to produce:

- [ ] Retries and subagents cannot exceed a budget by dropping their parent's reservation link.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-HST-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G41](../research/package-catalog.md), [G43](../research/package-catalog.md), [G44](../research/package-catalog.md), [G45](../research/package-catalog.md), [G46](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

