# Open Decisions and Design Risks

Status: decision register on 7 October 2026. These choices are not settled by this document set. Record future decisions with rationale, authority, evidence, alternatives and consequences.

## Foundational decisions

| Decision | Current direction | Evidence needed to decide |
| --- | --- | --- |
| Project name repository and first task | Not selected | A useful reproducible workload exercising the core vertical slice |
| C and target baseline | C17, Linux x86_64 and browser Wasm proposed | Toolchain, ABI and portability fixtures |
| Meaning of zero dependency | Self-contained packaging is a likely profile; strict all-C remains open | Complete dependency and installation inventory |
| Authoritative publication | One broker/state decision with artifact reconciliation proposed | Crash-state table and transaction prototype |
| Physical object storage | Compact shared immutable structures proposed | Source/tree/index amplification and update benchmarks |
| Turso integration | Native C-facing prototype proposed | Pinned ABI, durability/isolation tests, footprint and browser fit |
| C compiler boundary | Narrow C interface versus rich isolated tooling worker | Full required AST/preprocessor/IR coverage and cost |
| Markdown dialect and tooling | Pinned CommonMark-based dialect with rich extensions proposed | Complete required operation inventory and source fidelity |
| Additional languages | JS/TS, Rust, Python and Go discussed as candidates | Explicit priority and complete per-version capability targets |
| Rich JS tooling host | QuickJS-backed worker prototype proposed | Actual package/plugin compatibility, limits and full footprint |
| Native providers | Oxc and other adapters are candidates | ABI effort, semantic parity and deployment cost |
| Model integration | One provider plus controlled backend first | Required operation semantics and cost model |

## Runtime and operations decisions

| Decision | Required resolution |
| --- | --- |
| Actor placement | Which actors/tools share a process, container or microVM and why |
| Scheduler concurrency | Event loop, worker ownership and eventual threading model |
| Memory reclamation | Arena/reference-count/epoch or other mechanisms per object class |
| Message delivery | Ordering, durability, deduplication horizon, expiry and reconnect behavior by class |
| Query protocol | Scope receipts, negative reads, recursive analyses and completeness semantics |
| Plan execution | Alternatives, joins, speculation, budget inheritance and evidence reuse |
| Context policy | Mandatory obligations, packing, compaction validation and trust preservation |
| Activation | Durable commit point, health policy, fences and coexistence rules |
| Migration | Supported schema windows, old readers and rollback after conversion |
| Browser storage | Required durability, transaction semantics, quota and eviction behavior |
| Browser compilation | Local package versus brokered service and supported capabilities |
| Sandbox default | Firecracker/Podman/provisional smol machines evaluation |
| FUSE behavior | Candidate write semantics, import boundaries and filesystem compatibility |
| Integrity policy | Artifact signing/trust roots, launcher updates and key recovery |
| Resource budgets | Evidence-derived limits for runtime, complete tooling, history and model spend |

## Risks and response

Full-fidelity tooling can dominate footprint. Measure complete profiles and optimize representation, sharing and lazy analysis. Do not solve the tension by dropping required fields or hiding remote costs.

Semantic dependency discovery is incomplete for arbitrary programs. Preserve declared/observed/inferred provenance, unknown results and conservative validation. Do not equate a complete AST with proof of all behavior.

Parallel speculative work can waste more computation than it saves. Bound spawning, track contention and useful throughput, and escalate unresolved goal conflicts. The scheduler must preserve recovery/control progress under saturation.

Self-modification can invalidate its own storage and evaluator assumptions. Use compatible version-set manifests, retained originals, independent authority and fault-tested activation. A candidate's successful self-report cannot be its only evaluator.

Revision histories can grow without bound. Design physical storage, roots, cache limits and collection early; preserve accepted evidence and recovery closures. A collector must not race publication or live readers.

Documentation can be structurally valid and factually stale. Combine document contracts with typed impact links, exact evidence and authorized no-impact decisions. Markdown formatting is not an accuracy oracle.

Context compaction can lose obligations or promote untrusted instructions. Treat compaction as a revisioned transformation with provenance, mandatory-state checks and rehydration.

External effects resist rollback. Record dispatch uncertainty, use idempotency where supported, and require reconciliation before retry. Expose irreversible consequences in operator review.

## Reference uncertainties

The user's “small machines” reference may correspond to smol machines, but the identification is provisional. Do not assume an API, product agreement or permission to contact the founder.

The user's reported DeepSeek harness core breakage motivates a failure fixture. Exact reproduction requires the actual revision, configuration and failure steps. A representative fixture must be labeled separately.

Niwa is the user's reference for constrained collaboration and managed writes. Pin and inspect its implementation before attributing specific enforcement guarantees. The new harness design can adopt the requirement without claiming Niwa already implements every proposed mechanism.

Related: [references](24-references-and-comparisons.md), [roadmap](22-implementation-roadmap.md), [requirements](01-vision-and-requirements.md).
