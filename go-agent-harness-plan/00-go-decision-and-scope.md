# Go alternative: decision and scope

Status: proposed architecture and open implementation backlog. Research date: 2026-10-07. This package extends the C design; it does not assert that a Go harness has been implemented, benchmarked, or security-qualified.

## Proposed direction

Build the broker, actor scheduler, revision store interfaces, query engine, planning engine, context assembly, protocol validators, and host adapters in Go. Keep language providers replaceable and rich. A provider may be Go code, a native helper, a JavaScript worker, or a remote service. The protocol must preserve all required language-specific information regardless of implementation language.

Keep the existing C design as a comparison implementation and possible bootstrap/provider route. Share durable object schemas, canonical test vectors, operation laws, failure traces and acceptance criteria. Do not share Go memory layouts with C. The language decision must be reversible at these boundaries.

## Requirements retained

Every source token, trivia region, syntax field, declaration, semantic symbol, macro expansion, generated node and relevant IR instruction remains representable. Granularity is a logical addressing property; it does not require a heap allocation or database row for every field. No provider may report a reduced outline as complete coverage.

Tasks, plans, documentation, policies, contexts, queries, tool effects, actor frames, builds and acceptance evidence are immutable revisioned objects. Named heads are conditional mutable references. Replaying old state never recreates current authority. Documentation remains Markdown with an explicit dialect, AST/CST, source bytes and dependency edges.

Concurrent agents read stable snapshots and submit typed proposals. A shared commit validator checks positive reads, negative predicates, authority, semantic effects and acceptance evidence. Physical file writes are unavailable for selected managed objects; build/export files are controlled projections. Prompting complements these restrictions but cannot enforce them.

## What Go changes

| Concern | Go design consequence | Preserved obligation |
|---|---|---|
| Memory | GC plus explicit resource/pin accounting | Bounded history, no stale-handle reuse, native allocations included |
| Concurrency | Goroutines run bounded actor turns and workers | Durable frames, fairness, cancellation, global progress |
| Interface | Small Go interfaces with immutable value contracts | Versioned protocols, authority and ownership |
| FFI | Sidecar first for large/untrusted native providers; narrow FFI where justified | Complete AST access, crash containment, ABI qualification |
| Self-update | Build candidate executable; supervised generation handoff | Atomic activation, rollback and independent repair |
| Browser | Go Wasm worker plus explicit JavaScript host bridge | Same object/protocol semantics, honest capability differences |
| Distribution | Several measured profiles | Full runtime/toolchain/payload inventory, reproducibility |

The current ecosystem observations are recorded in the [source catalog](research/package-catalog.md), including Go tooling, Goldmark, Turso, Git, actor frameworks and isolation SDKs. Those observations identify candidates. They are not dependency approval or measured performance results.

## Meaning of self-contained

Record five independent properties for every profile: whether building needs a C toolchain; whether running needs native shared libraries; whether external executables/services are needed; whether installation can run offline; whether the entire dependency closure is bundled and integrity-checked. A Go binary can satisfy some of these without satisfying all of them.

Use precise demo claims: “one broker executable with embedded UI” or “offline provider bundle with pinned native libraries.” Reserve “zero external runtime dependencies” for a measured closure that actually satisfies it. A browser remains a runtime dependency. Firecracker requires host facilities and guest artifacts. Full compiler analysis requires its toolchain and configuration closure.

## Scope and uncertainty

All 299 C tasks have Go counterparts in the [backlog](backlog/README.md). C-specific mechanics are translated explicitly: C ownership rules become Go alias/lifetime contracts, C ABI adapters become Go storage/provider ports, and C compiler analysis remains a supported language provider while Go compiler analysis is added.

Additional Go tasks cover dependency qualification, runtime memory, full Go syntax/semantics, FFI, browser bridges and build provenance. No original goal is closed by the existence of a package. “Reuse” still entails an adapter, failure contract, dependency closure and acceptance evidence.

Niwa source retrieval was blocked; no new claim about its implementation is made. The exact DeepSeek harness paper/revision and the specific Small Machines product/API remain identification tasks inherited from the C plan. Do not infer either from a name.

## Decision gate

Choose Go for the first implementation only after a narrow vertical slice measures: durable actor turn; constrained Markdown edit; Go semantic rename; concurrent absence conflict; cancelled tool with a late reply; candidate activation failure; browser reload. Compare identical workloads with the C contract fixture runner. Publish the results including native libraries, workers, peak RSS and disk closure. This is a feasibility gate, not a reduction of the final language or semantic scope.
