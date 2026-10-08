# Browser-local Go execution and UI

8 Go counterparts; all implementation work remains open.

## Workstream contract

Browser-local execution and a browser client for a native broker are distinct supported profiles. The same revision/protocol semantics apply, but native process, FUSE and VM capabilities are unavailable locally. Every remote provider call declares its data path. Browser persistence and worker termination require their own durability evidence.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-WEB-01

**Run the Go core in a Web Worker.**

Status: **open**. Route: Go js/wasm worker plus JS host and persistence bridges.

C trace: `WEB-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Load the Wasm artifact and implement the host bridge with bounded message passing and explicit startup/shutdown.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Compile the Go core subset for js/wasm and run it in a dedicated worker.
- [ ] Bundle the matching runtime script and keep heavy native/provider imports out of the graph.

Acceptance evidence to produce:

- [ ] A local actor performs real state transitions without a hidden native broker.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-WEB-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G16](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-WEB-02

**Implement browser asynchronous I/O.**

Status: **open**. Route: Go js/wasm worker plus JS host and persistence bridges.

C trace: `WEB-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Map model networking, cancellation, timers, and storage to supported browser APIs; expose origin and capability restrictions.

Prerequisites: `GO-WEB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement typed asynchronous JS host requests with IDs, cancellation and generation checks.
- [ ] Release callback handles and define buffer copy/transfer ownership.

Acceptance evidence to produce:

- [ ] Worker replacement rejects old completions and does not leak retained JS functions.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-WEB-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G16](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-WEB-03

**Choose browser authentication routing.**

Status: **open**. Route: Go js/wasm worker plus JS host and persistence bridges.

C trace: `WEB-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use a suitable backend broker, ephemeral credentials, or supported user-provided setup; keep permanent service keys out of distributed code.

Prerequisites: `GO-WEB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Choose direct-provider or broker-mediated authentication per profile with explicit secret exposure.
- [ ] Enforce origins, sessions, current grants and disclosure policy.

Acceptance evidence to produce:

- [ ] A browser refresh or cached page cannot revive an expired capability.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-WEB-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G16](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-WEB-04

**Implement browser persistence and workspace views.**

Status: **open**. Route: Go js/wasm worker plus JS host and persistence bridges.

C trace: `WEB-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Map version/state storage to supported browser facilities with quota and eviction handling; use the workspace API without requiring FUSE or a Linux VM.

Prerequisites: `GO-WEB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build a SQLite Wasm/OPFS or separately qualified persistence adapter and object-view bridge.
- [ ] Test quotas, private mode, concurrent tabs and abrupt termination at commit boundaries.

Acceptance evidence to produce:

- [ ] Unsupported persistence states are visible and never misreported as durable storage.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-WEB-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G16](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-WEB-05

**Handle worker and tab lifecycle.**

Status: **open**. Route: Go js/wasm worker plus JS host and persistence bridges.

C trace: `WEB-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Test reload, termination, suspension, loss of connectivity, and storage failure; state what durable progress survives.

Prerequisites: `GO-WEB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Persist recoverable frames and mark in-flight operations uncertain on suspension/termination.
- [ ] Reconcile on resume using new worker generation and current authority.

Acceptance evidence to produce:

- [ ] Tab closure cannot turn an unknown external outcome into a safe automatic retry.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-WEB-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G16](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-WEB-06

**Show actor and version state in a small UI.**

Status: **open**. Route: Go js/wasm worker plus JS host and persistence bridges.

C trace: `WEB-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Display running/waiting actors, code versions, pending effects, memory accounting limits, and a useful task result. Display the Markdown outline, node/revision identity, linked tasks and C symbols, documentation validity, and search-result provenance through MD-09.

Prerequisites: `GO-WEB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Create a small inspector for actors, revisions, conflicts, operations and human controls.
- [ ] Keep UI state as a projection and expose exact candidate/evidence IDs in review actions.

Acceptance evidence to produce:

- [ ] Clicking an old review view cannot approve a different current proposal silently.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-WEB-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G16](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-WEB-07

**Define the browser self-modification profile.**

Status: **open**. Route: Go js/wasm worker plus JS host and persistence bridges.

C trace: `WEB-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Choose remote compiler workers or an optional local compiler package; expose that dependency and keep portable agent-state migration distinct from VM snapshots. LNG-10 distinguishes local Wasm syntax analysis from optional local or brokered semantic providers. Verify the chosen grammar ABI, loader, and worker contract instead of assuming native language servers run unchanged in a browser.

Prerequisites: `GO-WEB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define browser candidate builds/asset activation with cache-version and state-schema compatibility.
- [ ] Retain a recovery UI/manifest path independent of the newly loaded worker.

Acceptance evidence to produce:

- [ ] A bad Wasm candidate can be replaced without deleting the last compatible state export.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-WEB-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G16](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-WEB-08

**Run native/browser parity fixtures.**

Status: **open**. Route: Go js/wasm worker plus JS host and persistence bridges.

C trace: `WEB-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use the same task, contracts, and controlled responses; document unavoidable host differences and verify checkpoint portability only for supported schemas.

Prerequisites: `GO-WEB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Run shared semantic fixtures locally and mark native-only capabilities explicitly.
- [ ] Compare browser storage/cancellation/provider behavior rather than only matching method names.

Acceptance evidence to produce:

- [ ] Parity reports distinguish local, remote-assisted and unsupported operations.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-WEB-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G16](../research/package-catalog.md), [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md).
Inherited theory: P21, P22, P25, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

