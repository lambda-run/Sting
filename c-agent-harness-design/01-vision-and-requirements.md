# C Agent Harness Vision and Requirements

Status: requirements consolidated on 7 October 2026. The intended system is not implemented by this documentation set. Starting technologies remain proposals unless explicitly identified as requirements.

## Intended outcome

Build a C agent harness that can run useful agents natively and in browsers, coordinate large numbers of concurrent agents with explicit actor frames, understand and transform its own implementation, and recover from failed changes. The system should expose the exact source, task, plan, context, policy, and execution revisions behind each decision and result.

The ambition combines small deployment footprints, low incremental build times, rich language tooling, high useful throughput, and strong enforced authority boundaries. Each of these is a separate claim requiring evidence. A tiny scheduler executable does not establish a tiny complete installation; creating many idle actors does not establish useful throughput.

## Requirements inherited from the discussion

| Area | Required outcome | Evidence needed |
| --- | --- | --- |
| C foundation | Shared execution core and explicit C-facing interfaces | Native and Wasm builds with an auditable dependency inventory |
| Browser execution | Actual agents execute inside a browser worker | A useful model and tool loop with inspectable state |
| Actor concurrency | Explicit resumable frames, supervision, bounded messages, cancellation | Sustained completed work, latency distribution, fairness and resource accounting |
| Footprint | Small memory, installed disk use and history growth | Complete-profile measurements including language tools and sandbox costs |
| Build speed | Fast development rebuilds | Separate clean, incremental, dependency, packaging and startup measurements |
| Self modification | Agents inspect, propose, validate and activate changes to the harness | Retained experiments, independent evaluation and recoverable failed activation |
| Language understanding | Detailed syntax, source, semantic facts and IR relationships | Per-language completeness inventory and operation fixtures |
| Concurrent editing | Agents observe relevant peer changes and reconcile conflicts | Revision-bound read sets, structural edits and combined-candidate validation |
| Managed state | Selected objects cannot be mutated through ordinary model-writable files | Broker-only writes and tested bypass denial |
| Persistent knowledge | Tasks, plans, documentation and decisions are revisioned | Exact source-to-evidence history and stale-completion rejection |
| Markdown | Human-readable persistent knowledge uses Markdown with rich structural access | Pinned dialect, granular editing, enforced document contracts and search provenance |
| Version control | Source, runtime state and decision-relevant objects have explicit history | Separate logical identity, revision, head, attempt and activation records |
| Security and recovery | Authority is enforced outside untrusted candidates | Containment, revocation, rollback and disaster-restore fixtures |

## Full fidelity is a final requirement

“Atomic AST” means detailed addressability and manipulation: node kinds, named fields, operators, literals, annotations, comments, delimiters, trivia, relationships, extensions, and language-specific semantics. It is not a request to flatten every language into a common generic tree.

Preserve the complete supported language-native representation, lossless source information, and derived semantic views. Shared graph indexes must retain references back to those representations. Unsupported details remain visible in a completeness ledger and count as unfinished work. Preserving an unknown extension as an opaque payload prevents data loss but does not complete typed inspection, transformation, or validation support.

Implementation can proceed in stages. A successful narrow prototype demonstrates that vertical slice; it does not redefine “language support” or remove the remaining complexity. Resource optimization must improve allocation, sharing, indexing, caching and scheduling while keeping the final capability contract intact.

Completeness needs an explicit target: language and dialect versions, syntax extensions, provider versions, operations, configurations and host profiles. Genuine uncertainty in arbitrary program behavior remains expressible. A full syntax inventory cannot turn uncertain behavior into proven behavior.

## Meaning of self contained and zero dependency

The original ambition includes a self-contained, zero-dependency deployment. Track at least three different interpretations: no separately installed application packages, no dynamically loaded third-party libraries, and an entirely C implementation. These are different engineering choices and remain to be decided per distribution profile.

A bundled database engine, JavaScript engine, language library, compiler service, browser loader or TLS library remains a dependency even if hidden behind a C ABI or statically linked. Host kernel requirements, browser capabilities, model endpoints and optional remote compilation must be disclosed. The build toolchain can be larger than the runtime, but must be measured separately rather than excluded from the design record.

## Recovery requirement

Agents should be able to break and replace substantial portions of the harness while a surviving authority restores a known working version. An independent launcher or supervisor, retained artifacts and checkpoints, and a defined activation protocol make this concrete. The supervisor can itself evolve through a separate upgrade path.

“Impossible to fully break” is the motivating ambition, not an unconditional guarantee. Define which failures are recoverable, what storage and authority must survive, the potential data-loss window, and which external effects require reconciliation. Include recovery after the main database or host disk is lost through a separate backup and restore design.

## Starting proposals

C17, Linux x86_64 and browser Wasm are the proposed first targets. Explicit actor frames, isolated compiler workers, private workspace directories, a controlled model backend, and process-level recovery are proposed first implementations. Turso through a native C-facing wrapper, libgit2, optional FUSE, and Firecracker/Podman/smol machines evaluations remain adoption decisions. The identity of the company described as “small machines” remains provisional.

## Completion standards

Each headline requirement needs a reproducible fixture, its input and policy revisions, measured outputs, and stated limitations. A checkbox completes a particular task revision under particular acceptance criteria. Completing a demo does not complete all language packs, all platforms, or every failure mode.

Related: [architecture](02-system-architecture.md), [decision register](23-open-decisions-and-risks.md), [validation and demos](21-validation-benchmarks-and-demos.md), [requirements traceability](25-conversation-requirements-traceability.md).
