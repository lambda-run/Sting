# Go-specific research notes and inherited theory

The 31-paper C reading ledger remains the shared theory base. The 77 contract-gap Go counterparts link directly to the corresponding prior task research. Other Go workstreams link the applicable paper IDs. This pass adds Go implementation research and two Go-specific paper inspections; it does not pretend to have independently reproduced every proof or researched 347 unrelated papers.

## G57 — Gobra

[Gobra: Modular Specification and Verification of Go Programs](https://arxiv.org/pdf/2105.13840), Wolf et al., 2021; inspected §2.1–2.3 and §3.

The paper uses permissions for shared heap access and their transfer through synchronization. Structural interface implementations carry behavioral proof obligations; Go interface conformance alone does not establish those contracts. Channel and wait-group examples clarify why sending a slice is not itself proof that its sender relinquished mutable access.

Application: model the broker's buffer ownership and generation-fenced resource transfer. Start with a small supported subset and explicit trusted adapter assumptions. The paper's language subset and verification results do not qualify the current toolchain, native bindings or full harness. Open work: GEX-32, GO-CTR-02, GO-MEM-01, GO-SPC-01.

## G58 — Static race and liveness analysis

[Static Race Detection and Mutex Safety and Liveness for Go Programs](https://arxiv.org/pdf/2004.12859), Gabet and Yoshida, extended version; inspected model overview and §5, especially §5.3.

The analysis combines shared-memory and channel behavior in a type-level model. Safety correspondence and liveness correspondence have different assumptions. The discussion of the implementation specifically limits assured liveness correspondence and warns about approximations for nonterminating programs.

Application: extract bounded actor/worker/resource protocols and document abstraction correspondence. Do not infer that an always-running harness is deadlock-free from a small model or static tool result. Open work: GEX-31/GEX-32, GO-LIV-01/07, GO-SPC-02/03.

## Research reuse map

| Contract | Shared theory | Go adaptation |
|---|---|---|
| Context | P01–P04, P14 | Typed manifests, SDK stream adapters, immutable byte artifacts |
| Queries | P05–P09 | Go memo engine with branching snapshots and negative receipts |
| Identity | P09/P10/P14 | Separate Go/provider pointer identity from durable lineage |
| Transformations | P11/P12 | Language-specific recipes and combined-candidate evidence |
| Plans | P06/P13/P14 | Explicit interpreter and goal/method/attempt/evidence types |
| Progress | P15/P16/P22 | Global admission across goroutines, native workers and database leases |
| Memory/storage | P17–P20 | GC-aware aliases and explicit foreign/durable resource ownership |
| Operations | P21/P22 | SDK retry audit, process descendants and uncertain settlement |
| Upgrades | P23/P24/P29 | Process activation, compatible version sets and independent restore |
| Authority | P04/P14/P25/P26 | Live grant epochs and exact human decision receipts |
| Verification | P26–P31 | Shared models plus Go race/fuzz/property/adapter evidence |

Read the original [paper ledger](../../c-agent-harness-design/research/reading-ledger.md) and [task dispositions](../../c-agent-harness-design/research/task-dispositions.json) for their mechanisms and limits. These are inherited research references, not new Go benchmark results.
