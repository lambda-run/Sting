# Implementation Roadmap and Backlog Navigation

Status: all implementation work remains open. This roadmap orders integration without reducing the final capability requirements.

## Backlog sources

The [preserved implementation backlog](sources/original-backlog.md) contains the existing 222 unchecked tasks across 27 workstreams. Its task IDs and text are retained. The [additional implementation backlog](27-additional-implementation-backlog.md) expands the eleven audit areas into concrete deliverables and acceptance evidence.

These are complementary planning records. Existing workstream tasks remain necessary; new tasks specify missing or underdefined mechanisms. A design note or prototype is not evidence that a task's implementation and acceptance criteria are complete.

## Workstream map

| Existing workstream | Main design documents |
| --- | --- |
| FND scope | Vision; system architecture; open decisions |
| REF comparisons | References and comparisons; validation |
| REV revisioned work | Identities; plans; context; queries |
| MD Markdown | Markdown documentation and search; full-fidelity language model |
| OBJ managed writes | Managed objects and workspaces |
| BLD foundation | Builds dependencies and packaging |
| ACT actors | Actors messages and scheduling; C memory and lifetimes |
| MSG protocols | Actors; model/tool lifecycles; protocol examples |
| HST host integration | Model and tool lifecycles; browser profiles |
| STA durable state | Storage; recovery |
| TDB Turso | Storage Turso and Git |
| LNG languages | Multilanguage tooling; full-fidelity model |
| CMP C compiler | C preprocessor AST and IR |
| CTR contracts | Architecture; transformations; C memory |
| GIT source history | Storage; builds |
| TXN conflict handling | Queries; transformations; protocol examples |
| VFS filesystem | Managed objects and workspaces |
| RCV recovery | Self modification activation and recovery |
| EVO improvement | Self modification; validation |
| SEC authority | Security authority and isolation |
| VM sandboxing | Security; deployment profiles |
| WEB browser | Browser execution and deployment profiles |
| OBS inspection | Observability debugging and causal history |
| PRF performance | Validation benchmarks and demonstrations |
| VAL correctness | Validation; protocol examples |
| REL releases | Builds; recovery; operator controls |
| DEM demonstrations | Validation benchmarks and demonstrations |

## Milestone sequence

| Milestone | Integrated outcome | Exit evidence |
| --- | --- | --- |
| M0 | Required invariants, first useful task and initial schemas | Reviewable interfaces, decisions, threat model and pinned comparison plan |
| M1 | Native and browser actor loop with managed task/document writes | Same useful task, bounded operations, revisioned context and enforced Markdown contracts |
| M2 | Durable history and recoverable runtime activation | Retained versions, inbox/outbox/effects, failed-candidate restoration and stale-authority checks |
| M3 | Rich C/Markdown and additional language tooling foundations | Complete target inventories, typed access, source preservation, query receipts and validated edits |
| M4 | Parallel semantic transactions and self-improvement | Reconciliation, combined-candidate validation, independent evaluation and bounded trials |
| M5 | Workspace and isolation adapters | FUSE/materialization behavior and comparable sandbox lifecycle/boundary evidence |
| M6 | Resource optimization and operational completeness | Whole-profile metrics, liveness checks, release packaging and disaster restore |
| M7 | Complete demonstrations and capability accounting | Every headline claim linked to reproducible evidence and remaining gaps |

Security, documentation, observability and validation begin with the relevant component. Their appearance in later integrated exits does not postpone foundational enforcement. The final language contract remains complete even while M3 starts with selected vertical slices.

## Immediate dependency order

First settle the identity model, managed classes, authority boundaries and useful task. Specify actor frames, message envelope, context manifest, query receipt, edit transaction and completion record together. These contracts must agree on revisions and lifetimes before independent implementations diverge.

Build the C native/Wasm loop and controlled model backend. Add one broker mutation and a revisioned Markdown task/document. Integrate the pinned Turso ABI prototype only after ownership and transaction requirements are explicit. Preserve the ability to replace an unsuitable backend without changing the semantic contract.

Demonstrate stale-task completion rejection and a negative-read conflict early. They expose whether revisions are merely labels or actually govern acceptance. Then implement durable effects and external recovery before broad autonomous source rewriting.

The first rich language prototype should use explicit complete-target inventories and a bounded editing slice. Measure provider compatibility and source fidelity. Missing fields, plugins and semantics remain recorded as unfinished work, not silently removed from the target.

## Completion and tracking

Each task needs owner/attempt identity, exact governing revision, dependencies, expected artifact, acceptance evidence and current state. Use the IDs already present in the backlog. Changing a task's meaning creates a revision; reusing evidence requires a documented compatibility decision.

Do not schedule by task count alone. A language-provider inventory or recovery state machine may expose new implementation work. Keep uncertainty, risk and dependencies visible, then refine tasks without losing the requirement they serve.

Related: [original backlog](sources/original-backlog.md), [new tasks](27-additional-implementation-backlog.md), [decisions](23-open-decisions-and-risks.md), [traceability](25-conversation-requirements-traceability.md).
