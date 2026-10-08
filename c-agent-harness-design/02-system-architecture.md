# C Agent Harness System Architecture

Status: proposed decomposition. Requirements are binding design inputs; component boundaries, protocols and physical layouts require the decisions and validation described below.

## Responsibility boundaries

| Component | Owns | Must not assume |
| --- | --- | --- |
| Execution core | Actor scheduling, frames, operation correlation and protocol state | Same-process actors provide memory isolation |
| Object broker | Managed mutations, authorization, revision checks and publication | A model-declared dependency set is complete |
| Version and state service | Durable objects, heads, manifests, inbox/outbox and checkpoints | External side effects commit atomically with local rows |
| Language workers | Parsing, typed views, queries, source maps and candidate transformations | Every provider has the same schema or semantic coverage |
| Host adapters | Network, storage, time, randomness, tools and platform resources | Cancellation can undo already completed effects |
| Context service | Snapshot-bound context selection, compaction and provenance | A fluent summary preserves every relevant obligation |
| Evaluator | Acceptance checks against pinned policies and baselines | Candidate authors may alter their own governing criteria |
| Supervisor and launcher | Trial activation, failure detection, fencing and restoration | The candidate runtime can reliably repair itself while broken |
| Inspector and operator interface | Causal history, proposed changes and authorized steering | Displaying a historical capability grants it today |

The execution core should depend on explicit interfaces. Expensive analysis, database waits, model calls and compilation are asynchronous operations. The initial topology may use multiple processes on one machine. Cross-host transport is a later architectural extension unless a concrete workload requires it; local correctness should not silently depend on a distributed consensus system that has not been specified.

## State categories

Separate immutable authoritative content, mutable authoritative heads, durable operation state, rebuildable indexes, ephemeral execution data, and external effects. A parser cache can be discarded; an activation decision or accepted completion record cannot be reconstructed merely by rerunning a model. A file projection exposes a snapshot but does not become its write authority.

Source, documentation and plans can share an object and revision model while retaining different payload schemas. Markdown is the human-readable knowledge format. C source, binary artifacts, runtime frames, wire envelopes and database records keep their appropriate representations.

## Proposed execution path

1. Resolve an authorized task and plan revision into an attempt manifest.
2. Pin required source, document, policy and tool schemas; obtain current capabilities separately.
3. Assemble a context manifest and start a model operation.
4. Validate a completed tool request and route it to a host adapter, language worker or object broker.
5. Record observations and effects against durable operation identities.
6. Construct a candidate with explicit read dependencies, mutations and validation obligations.
7. Revalidate the combined candidate against current heads and authority.
8. Commit the accepted object snapshot and its durable outgoing events.
9. For executable changes, run a distinct activation protocol through the supervisor.
10. Accept task completion only when evidence matches the governing task and candidate revisions.

Publishing source and activating executable code are distinct state transitions. A source revision can exist without being active. A candidate can pass a development test without satisfying promotion criteria. The UI and APIs must expose these distinctions.

## Proposed component graph

```mermaid
flowchart TD
    Human[Operator] --> Broker[Object broker]
    Actors[Actor core] --> Context[Context service]
    Actors --> Broker
    Actors --> Host[Host adapters]
    Broker --> Lang[Language workers]
    Broker --> Store[Version and state service]
    Lang --> Store
    Context --> Store
    Broker --> Eval[Evaluator]
    Eval --> Supervisor[Supervisor]
    Supervisor --> Runtime[Candidate runtime]
    Launcher[Recovery launcher] --> Supervisor
```

Arrows represent major requests or dependencies, not a claim that every component shares a process. The authoritative commit boundary, effect journal, and activation authority must be specified separately from this topology.

## Interface principles

Every asynchronous C interface defines allocation ownership, callback execution context, cancellation, result lifetime, version negotiation and structured failure. Completion includes the request ID and requester incarnation; an old completion cannot target a restarted actor by reusing a numeric slot. Borrowed buffers have explicit lifetime scopes. Untrusted provider payloads cross validated, size-bounded protocols.

Use generated schemas where useful, but keep the generator, schema and generated output revisions in build manifests. An ABI version alone is insufficient to describe changes in query meaning, actor-frame interpretation or policy semantics.

## Authority placement

The broker and supervisor must enforce decisions outside the failure domain of untrusted candidate code. Moving a check into a function within the candidate does not establish isolation. In a same-process experimental profile, document which protections are logical conventions and which are enforced by a separate process or host boundary.

Candidate authors may propose policy and supervisor changes. Applying such proposals requires authority that is not automatically obtained by editing their source representation. The system should remain modifiable without giving every experimental actor access to all retained history and recovery roots.

## Integration deliverables

Before autonomous self-editing, write the host ABI, actor frame schema, message envelope, managed mutation request, query receipt, candidate manifest, completion evidence record and activation state machine. Exercise a useful vertical slice with a controlled model backend. Preserve all later requirements in the backlog rather than attempting to implement every backend before the first end-to-end run.

Related: [actor protocol](05-actors-messages-and-scheduling.md), [storage](06-storage-turso-and-git.md), [recovery](17-self-modification-and-recovery.md), [protocol examples](26-protocol-examples-and-failure-cases.md).
