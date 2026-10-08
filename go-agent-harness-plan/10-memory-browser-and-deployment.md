# Go memory, browser execution and deployment profiles

## Explicit ownership despite GC

Use immutable published values and private mutable builders. A snapshot lease owns the source blocks and provider views it exposes. Closing it invalidates borrowed accessors and releases durable pin accounting. Go reachability may keep bytes alive after logical release, but must never keep a durable authorization valid.

Do not expose pooled buffers after returning them to a pool. Do not retain a tiny subslice of a large model response without charging the full backing allocation or copying. Clear references in reusable queues and maps when entries leave. Account for intern tables, closures, goroutine stacks, timers, retained error chains and tracing buffers. `sync.Pool` is a cache optimization, not a deterministic ownership or quota mechanism.

Native libraries, mapped source packs and worker processes need separate accounting [G04/G26/G27]. Resource Close must be explicit and idempotent; finalizers/cleanup hooks can diagnose leaks but are not correctness-critical release paths. A generation-checked handle prevents stale logical access, while pointer safety still depends on Go/FFI ownership discipline.

Start with ordinary Go allocation and compact arrays. Introduce unsafe layouts, mmap or special allocation techniques only after profiling a concrete bottleneck, with bounds checks, target-specific tests and a fallback. Do not couple the durable format to an in-memory struct layout or experimental runtime feature.

## Browser-local architecture

Run the broker subset as `js/wasm` in a dedicated Web Worker [G51]. A small JavaScript bridge owns browser APIs, receives typed requests and returns fenced events. Yield long computations and bound serialized messages so the worker can process cancellation. Browser timers and suspension are not a reliable real-time scheduler.

Match the runtime support script with the compiled binary. JS functions registered by Go need explicit release when no longer referenced. Avoid retaining DOM objects or large typed-array buffers across calls unnecessarily. Decide whether transfer copies or transfers ownership and document which side may access the buffer afterward.

Use a dedicated persistence worker with a qualified SQLite Wasm/OPFS route [G52], or another explicitly specified browser store. Do not assume the native Turso FFI driver compiles into the browser. The bridge implements the same logical publication and revision contracts, but durability and concurrent-tab behavior require browser-specific evidence.

Test storage quota exhaustion, denied persistence, private mode, abrupt tab/worker termination, stale service worker assets and two tabs attempting publication. A browser lease cannot rely only on wall-clock heartbeats. Offline work creates local proposals with later reconciliation; it does not retain unlimited authority to perform remote effects when connectivity returns.

## Browser language providers

Markdown and a qualified Go syntax subset may run locally. Full Go project analysis may require materialized toolchain/export data and must be qualified separately. JS providers can run as actual browser JavaScript bundles if their dependency closure supports it. C/Rust/Python tooling needs an actual browser port/Wasm build or an explicit remote provider.

Display per-operation locality and capability. A user can run a local browser agent while choosing remote compilation, but those are separate actions and data paths. Do not claim native/browser parity by hiding remote services behind a common method name.

## Profiles to measure

| Profile | Included | Excluded unless explicitly added |
|---|---|---|
| Portable native broker | Go core, CLI, embedded UI, selected store | Rich external compilers and VM artifacts |
| Native development bundle | Broker plus pinned language workers/toolchains | Unlisted downloads at runtime |
| Linux isolated bundle | Native bundle plus selected VM/container stack | Unsupported host backends |
| Browser local | Wasm core, JS bridge, local persistence, qualified local providers | Native processes, FUSE, KVM and native shared libraries |
| Browser client | UI connected to native broker | Claim of browser-local execution for remote work |
| TinyGo experiment | Explicit compatible subset under test | Automatic parity with the standard Go runtime |

TinyGo [G53] is a footprint experiment. Current compatibility must be established by builds and behavioral fixtures; an old support page cannot qualify the current entire harness. Keep unsupported features visible and do not reduce the primary architecture to fit it.

## Measurements

Report broker idle RSS, active/parked actor cost, GC pause/CPU, stack bytes, retained snapshots, native allocations, worker totals and browser Wasm linear memory. Disk reports include compressed download, installed binaries, shared libraries, toolchains, module caches, guest images, query caches and retained history. Build reports separate cold dependency acquisition, cold compile, warm incremental compile, link and activation.

Set budgets after a reproducible baseline, not from guessed marketing numbers. A profile is supported when its required semantics and resource limits pass together; small size with missing semantics is a different profile.

## Deeper implementation work

The [revision-2 dossier](implementation/12-browser-persistence.md) specifies API-level integration, state transitions, failure fixtures and additional open tasks for this area. Its current source observations qualify the proposed adapter; they do not constitute implemented behavior.
