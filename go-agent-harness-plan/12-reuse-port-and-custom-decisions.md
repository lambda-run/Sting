# Reuse, binding, porting and custom implementation decisions

These are proposed routes, conditional on qualification. Package existence closes no implementation task.

| Component | Initial route | From-scratch or ported work | Rejection/escalation condition |
|---|---|---|---|
| Actor control | Custom small durable-turn core; compare actor frameworks | Frame/inbox/outbox transaction, admission and generation fences | Framework hides unbounded queues or cannot expose required commit boundary |
| Message transport | Standard Go I/O; optional WebSocket/protobuf | Envelope authority, durable dedup, causal history and conflict lifecycle | Transport acknowledgement mistaken for acceptance |
| Canonical objects | Bounded CBOR candidate | Harness schema, hash domains and unknown-field policy | Different C/Go/browser canonical bytes |
| Turso storage | Official Go binding candidate | Narrow transaction/pin/recovery adapter | Missing proven durability/cancellation/platform contract |
| SQLite alternatives | modernc/ncruces qualification | Same conformance adapter, explicit engine profile | Silent engine substitution or incompatible features |
| Git | go-git plumbing candidate | Projection journal and conditional publication | Required Git behavior absent; compare CLI/libgit2 |
| Markdown | Goldmark qualification | Missing source/dialect fields, edit operations and document graph | Required markdown-it behavior not matched |
| Go analysis | Standard packages, x/tools, dst | Stable identities, source fidelity, receipts and full configuration | Incomplete facts reported complete |
| JS/TS | Actual Babel/Recast worker; compiler provider | Typed native-schema exporter and correspondence | Reduced AST or unsupported current native API |
| Embedded JS | Goja/Sobek experiment | Host/module bridge and required package patches | Required plugin corpus or resource containment fails |
| C/C++ | Clang helper | Exporter, macro/configuration lineage and IR mapping | libclang subset insufficient; use richer helper |
| Rust | rust-analyzer helper | Stable harness adapter and upstream migration work | Internal API churn exceeds maintenance budget |
| Python | LibCST helper | Semantic provider integration and dynamic uncertainty | Syntax metadata misrepresented as full runtime knowledge |
| Incremental queries | Custom Go engine | Dependency tracking, negative receipts, snapshot memoization, fixed points | Reuse unsound under configuration/authority changes |
| Transformations | Custom operation algebra | Composition, preimages, semantic rebase and reconciliation | Textual merge used as semantic proof |
| Plans/context | Custom revisioned state machines | Goal/method/attempt/evidence separation, compaction and provenance | SDK loop bypasses lifecycle/authority |
| Isolation | Wrap Firecracker/Podman; optional other backends | Capability broker, placement and cleanup protocol | Required containment unavailable |
| Browser | Go Wasm plus JS host/persistence bridge | Async host port, worker lifecycle and offline reconciliation | Hidden remote dependency or durability claim untested |
| Updates | Supervisor and repair programs; optional TUF | Compatibility manifests, state migrations, activation fences | Candidate can replace fallback/evaluator authority |

## Porting policy

Port algorithms when their semantics are understood and Go integration needs differ. For Salsa-like incrementality, write a design correspondence explaining query purity, revisions, output equality, dependency discovery and cycle rules. Import fixtures and credit the source; do not assume a translation of code automatically preserves proofs.

Port a library implementation only after an integration experiment demonstrates why a process adapter, Wasm module or FFI cannot meet a required deployment profile. A port record includes exact upstream revision, license/notices, covered API, excluded behavior, test corpus, divergence patches, responsible maintainer and update procedure. Native semantics such as compiler name resolution are expensive long-term compatibility commitments.

Keep protocol/schema generation as reusable infrastructure: native descriptors generate Go readers and validators, while unknown extension fields survive. Generated code is checked in or reproducibly built with a pinned generator. Avoid deriving stable IDs from language-specific reflection names.

## Package qualification dossier

Every selected package needs: exact module/version/commit; source checksum; direct and transitive licenses; native/generated payloads omitted by a simple module graph; minimum Go version; build tags; supported GOOS/GOARCH; cgo and dynamic-library requirements; runtime tools/services; current security advisories; public/internal API status; concurrency contract; cancellation/Close behavior; snapshot/transaction semantics; schema fidelity; browser support; cold build/installed size; maintenance ownership; and replacement route.

A dossier distinguishes documented, source-inspected, compiled, behavior-tested, fault-tested and measured facts. This research provides documentation observations and design gates. It does not fabricate lockfiles, benchmark numbers or current source inspection where retrieval failed.

## Priority experiments

First qualify canonical encoding, Turso transaction semantics, Goldmark fidelity, Go project loading and the actor turn protocol. Then add one rich JS worker and the browser bridge. Defer optional vector indexes, desktop wrappers and distributed actor networking until they solve a measured requirement. Deferral changes implementation order, not the full acceptance scope.

The detailed source and package findings are in [research/package-catalog.md](research/package-catalog.md). The new Go-specific tasks are in [backlog/go-specific.md](backlog/go-specific.md).
