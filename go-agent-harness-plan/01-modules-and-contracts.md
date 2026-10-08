# Module architecture and contract boundaries

## Proposed repository structure

Use one small core module initially, with separate provider and host modules when dependency closure warrants it. Avoid a module per trivial package. Suggested packages are `identity`, `encoding`, `revision`, `authority`, `events`, `actor`, `admission`, `query`, `transform`, `planning`, `context`, `operation`, `provider`, `workspace`, and `activation`. Keep optional model SDKs, databases, compiler integrations and UI exporters out of the core import graph.

Executable roles: `harness` runs the broker and CLI; `harness-supervisor` selects and monitors runtime generations; `harness-repair` validates/restores offline bundles; provider workers export language-specific protocols. These are proposed names, not delivered binaries. The supervisor and repair tool must not import the entire broker or depend on opening its current database schema.

```mermaid
flowchart TD
  U[Operator and UI] --> B[Broker]
  B --> A[Actor turns and plans]
  B --> Q[Queries and transformations]
  A --> C[Commit coordinator]
  Q --> C
  C --> S[Revision and effect store]
  B --> H[Capability host]
  H --> W[Isolated provider workers]
  R[Independent supervisor] --> B
  R --> K[Release and restore closure]
```

## Interface discipline

An exported interface is defined by consumers and kept narrow. Do not create a universal `Execute(any) any` abstraction that hides authority, streaming and settlement. A proposal submission differs from an external effect dispatch; a cache lookup differs from a complete semantic query.

Every async request carries request ID, attempt ID/revision, source snapshot, owner generation, authority reference, deadline, resource reservation and schema/provider version. Every response carries the echoed identity, execution state, completeness, output manifest, diagnostics and settlement classification. Receiver code validates all these before publishing a transition.

Use explicit tagged result types. `error != nil` is transport or operational failure information, not the complete query truth domain. Represent unknown, incomplete, failed, computing and a complete true/false answer distinctly. Preserve a structured error code, retry class and diagnostic artifact; do not use error strings as durable protocol fields.

## Atomicity points

1. **Admission:** resource reservation becomes owned by an attempt generation. No goroutine or worker is launched before admission.
2. **Actor turn commit:** inbox consumption, new frame and outbox intents become durable together. Sending follows this point.
3. **Proposal publication:** compare expected head generations, validate receipts and authority, then publish all coordinated object heads in one store transaction.
4. **Effect dispatch authorization:** record intent and current grant decision immediately before sending to an external system. This cannot atomically control a remote service without that service's protocol support.
5. **Activation:** an independent durable generation record selects a compatible runtime version set. Starting a process is not activation by itself.
6. **GC root registration:** a checkpoint or export registers its retention root before objects can be swept.

Store-specific implementations must identify how each point survives process failure. A method returning success before durable completion violates its contract even if a Go channel delivered the result successfully.

## Import and authority boundaries

Provider packages cannot import broker internals or receive raw database handles. Give them immutable input bundles and capability-limited host calls. UI packages cannot modify heads directly. Model SDK adapters return normalized events; they cannot autonomously execute tools. Query evaluators receive a tracked reader rather than arbitrary filesystem/database access.

Introduce an analyzer or import-graph check that rejects forbidden dependencies. This is a maintenance check, not a hostile-code security boundary: arbitrary code in the broker process can access its address space and process authority. Execute candidate code and untrusted parsers in isolated processes or stronger backends.

## Ownership at interfaces

Copy small immutable records. For large data return a read-only accessor or explicit leased view whose lifetime ends at Close. Public `[]byte` and map fields allow mutation, so keep backing storage private and copy at untrusted boundaries. A `context.Context` expresses request cancellation/deadline; it must not be the durable authority token or serialize into actor state.

Cross-process handles include worker instance and generation, provider schema, snapshot and local object index. A restarted worker cannot satisfy old handles. Durable references point to harness objects, not provider pointer values.

## Required design outputs

Define the package dependency graph, error taxonomy, canonical schema registry, interface ownership table and named atomicity map before adding adapters. Maintain common C/Go protocol fixtures. A new package is acceptable when its imports, capabilities, shutdown path and durable state ownership are explicit.

Research inputs: [G03, G47, G48](research/package-catalog.md); inherited [shared contract](../c-agent-harness-design/research/00-shared-contract.md).
