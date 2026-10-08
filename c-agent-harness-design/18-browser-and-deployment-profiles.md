# Browser Execution and Deployment Profiles

Status: browser execution is required. Exact packaging, browser storage backend, local compilation depth and sandbox defaults remain open.

## Browser execution requirement

Run the shared C core compiled to Wasm in a Web Worker with real actor frames, model interaction and a useful tool operation. The UI should expose actor state, selected versions, pending effects, documentation, dependencies and results. A webpage that merely controls a remote native agent does not demonstrate the requested browser-executed core.

Network/model inference or compilation may still use external services. Disclose those boundaries in the profile and demo. Browser-local execution is not a claim that every dependency or model runs offline.

## Host bridge

Map asynchronous network, timers, cancellation, storage, randomness and logging to supported browser mechanisms. Keep a bounded message protocol between UI, Wasm worker and provider workers. Every completion includes operation identity and generation so reloads and worker restarts cannot accept stale replies.

Validate serialization, numeric widths, encoding and ownership across the bridge. Browser-side JavaScript objects are not durable C pointers. Large payloads need transfer/copy policies and accounting rather than accidental duplication across each boundary.

## Persistence and lifecycle

Choose a browser persistence adapter based on required transaction and durability behavior. Handle quotas, eviction, blocked writes, termination, reload, suspension and offline operation. State which progress is durable and which requires explicit export or server synchronization.

A terminated worker may lose in-memory state without a graceful callback. Commit durable operation and checkpoint records at defined points. On startup, reconcile incomplete operations instead of assuming the prior worker shut down cleanly.

## Authentication and authority

Use a broker, suitable ephemeral credentials or an explicitly supported user configuration. Keep permanent service secrets out of distributed artifacts. Origin permissions, network routing and host capabilities differ from native Linux and must appear in the profile.

Managed-object writes still use the same authority and revision semantics. Browser file-like views are projections. Lack of FUSE or a local Linux VM must not force a weaker object model.

## Language tooling

The browser may use JavaScript workers, Wasm-native providers or brokered semantic workers. They share the C-facing logical schema and operation contract, with explicit provider versions and capability differences. Verify actual module/grammar/loader compatibility and complete footprint.

For self-modification, choose whether compilation is remote, an optional local package, or both. A remote compiler is an explicit dependency. Portable actor-state migration is distinct from a platform-specific VM snapshot.

## Candidate profile matrix

| Profile | Execution placement | Language and build placement | Required disclosure |
| --- | --- | --- | --- |
| Native core | Local C runtime and host adapters | Bundled or separate workers | Complete installed dependencies and process boundaries |
| Browser core | Wasm in worker | Local JS/Wasm or brokered services | Network, storage and credential limits |
| Container workload | Runtime/tools in configured container boundary | Per workload policy | Shared host assumptions and resource costs |
| MicroVM workload | Runtime/tools in configured guest boundary | Guest or brokered services | Guest image, VMM, host prerequisites and restore compatibility |
| Strict all-C experiment | Selected components implemented in C | Scope explicitly enumerated | Which required capabilities remain unfinished |

These are evaluation profiles, not commitments to ship every combination immediately. Final capability obligations remain recorded even where early profiles are partial.

## Parity and measurement

Use equivalent controlled tasks, schemas, source snapshots and fixtures on native and browser hosts. Compare outputs, revision behavior, stale-completion handling and document contracts. Report unavoidable differences, unsupported capabilities and portability restrictions.

Measure download size, decompressed installation/cache size, startup, per-actor memory, bridge copies, worker overhead, provider startup, persistence growth and useful throughput. Browser attribution limits should be stated rather than converted into misleading native-style precision.

Related: [language providers](09-multilanguage-tooling.md), [host lifecycle](15-model-and-tool-lifecycles.md), [security](16-security-and-isolation.md), [benchmark protocol](21-validation-benchmarks-and-demos.md).
