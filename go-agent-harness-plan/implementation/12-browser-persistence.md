# Browser workers, local persistence and remote views

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Build a constrained browser profile; qualify Wasm/OPFS storage and transport capabilities without assuming host features.

**API surface to qualify:** Go js/wasm bridge and matching wasm_exec.js; Web Workers/transferable buffers; SQLite Wasm OPFS VFS; Connect streaming or a separately specified resumable transport.

## Proposed design

Separate three browser experiences: a UI controlling a remote Go broker; a local browser worker running the subset of the harness supported by browser APIs; and an embedded desktop shell with native capabilities. They have different authority, durability and isolation profiles. A browser cannot run Firecracker or FUSE through ordinary web APIs. The same revision/protocol schema can span profiles while unavailable operations fail capability checks.

Local durable writes need one selected broker authority across tabs. Qualify the chosen OPFS VFS's locking and concurrency behavior [G52](https://www.sqlite.org/wasm/doc/trunk/persistence.md); do not assume Unix SQLite locking applies unchanged. If using a single writer worker, define discovery, lease loss, fencing and failover under suspended tabs and terminated workers. Web Locks or messaging coordination alone are not a durable generation: persist and atomically validate the writer epoch through a storage mechanism whose transaction contract has been demonstrated. If the selected backend cannot provide this, restrict to one active instance and reject unsafe takeover until verified recovery.

Browser persistence has quota, eviction, permission, private-mode and lifecycle constraints. A successful write is not proof of a durable off-device backup. Export a verifiable object/journal closure to a user-selected file or authorized remote destination. Import into a new namespace, validate hashes/schema/references, then publish local heads. Restored authority grants require explicit current-policy validation; do not reactivate credentials from an old archive.

The Go/JS bridge owns buffers and callbacks explicitly. Copy or transfer input/output according to one documented ownership rule; transferred buffers become unavailable to the sender. Batch fine-grained AST queries so individual nodes do not each cross the bridge. Retain detailed logical fields in packed transfer pages, with pagination leases and cancellation. Pair the Wasm binary with its required support assets/toolchain version in the deployment closure.

For remote control, select transport by actual client/proxy capability. Connect documents HTTP/2 requirements for bidirectional streaming [G86](https://connectrpc.com/docs/go/streaming/); qualify browser and intermediary support rather than equating server streaming with bidirectional support. Every UI event has a run revision/sequence. Resume from durable cursors and replay accepted events, with explicit gaps and snapshot fallback. A socket acknowledgement is not a publication or external-effect receipt.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-067

**Define browser capability profiles** — status: open.

**Entry prerequisites:** [GO-WEB-01](../backlog/web.md#go-web-01), [GEX-33](../backlog/go-specific.md#gex-33), [GDX-043](../implementation/08-query-receipt-engine.md#gdx-043).

**Implementation work:**

- [ ] Enumerate local worker, remote UI and desktop-shell operations with explicit storage/isolation/provider support.
- [ ] Enforce capability negotiation at request admission and render unsupported methods as unavailable plan branches.

**Failure cases to exercise:** Missing OPFS, remote broker disconnect, native-only provider, offline model unavailable.

**Acceptance gate:**

- [ ] A local browser profile never silently delegates an operation using undeclared remote authority.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G51 — Go WebAssembly](https://go.dev/wiki/WebAssembly): primary documentation inspected.
- [G52 — SQLite Wasm persistence](https://www.sqlite.org/wasm/doc/trunk/persistence.md): primary documentation inspected.
- [G86 — Connect Go streaming](https://connectrpc.com/docs/go/streaming/): primary API documentation inspected.

**Inherited theoretical basis:** [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-068

**Qualify OPFS writer fencing** — status: open.

**Entry prerequisites:** [GEX-35](../backlog/go-specific.md#gex-35), [GO-TDB-05](../backlog/tdb.md#go-tdb-05), [GDX-002](../implementation/01-storage-publication.md#gdx-002), [GDX-004](../implementation/01-storage-publication.md#gdx-004).

**Implementation work:**

- [ ] Choose a documented VFS and test locking under tabs, workers, suspension and crash before implementing takeover.
- [ ] Persist writer epochs with checked transactional admission or restrict unsafe multi-instance operation explicitly.

**Failure cases to exercise:** Suspended writer resumes, stale lock, partial transaction, VFS concurrency mismatch.

**Acceptance gate:**

- [ ] Two resumed tabs cannot both accept conflicting publications from one expected head.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G52 — SQLite Wasm persistence](https://www.sqlite.org/wasm/doc/trunk/persistence.md): primary documentation inspected.

**Inherited theoretical basis:** [P07 — Serializable Snapshot Isolation in PostgreSQL](https://arxiv.org/pdf/1208.4179), [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-069

**Implement browser storage recovery and export** — status: open.

**Entry prerequisites:** [GO-WEB-05](../backlog/web.md#go-web-05), [GO-UPG-06](../backlog/upg.md#go-upg-06), [GDX-006](../implementation/01-storage-publication.md#gdx-006), [GDX-068](../implementation/12-browser-persistence.md#gdx-068), [GDX-080](../implementation/14-policy-context-observability.md#gdx-080).

**Implementation work:**

- [ ] Track quota/headroom and make publication failure leave accepted roots inspectable.
- [ ] Export/import verified backup closures with schema checks and current-policy revalidation of restored authority.

**Failure cases to exercise:** Quota exhaustion, storage eviction, interrupted download, old authority in backup.

**Acceptance gate:**

- [ ] Clean-profile restoration works without the original tab/cache and does not resurrect withdrawn grants.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G52 — SQLite Wasm persistence](https://www.sqlite.org/wasm/doc/trunk/persistence.md): primary documentation inspected.
- [G87 — Go module reference](https://go.dev/ref/mod): primary API documentation inspected.

**Inherited theoretical basis:** [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-070

**Implement bounded Go/JS transfer ownership** — status: open.

**Entry prerequisites:** [GEX-34](../backlog/go-specific.md#gex-34), [GO-MEM-03](../backlog/mem.md#go-mem-03), [GDX-067](../implementation/12-browser-persistence.md#gdx-067).

**Implementation work:**

- [ ] Define copied versus transferred buffers, callback cleanup and generation-tagged result pages.
- [ ] Batch AST fields and measure bridge bytes/allocations while enforcing cancellation and snapshot lease limits.

**Failure cases to exercise:** Detached buffer, stale worker reply, giant tree page, leaked callback.

**Acceptance gate:**

- [ ] Neither side reads a detached buffer or retains unbounded callbacks/pages after an attempt ends.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G51 — Go WebAssembly](https://go.dev/wiki/WebAssembly): primary documentation inspected.

**Inherited theoretical basis:** [P19 — RRB-Trees: Efficient Immutable Vectors](https://rtheunissen.github.io/bst/docs/references/2012_bagwell_rompf.pdf), [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-071

**Implement resumable remote observation** — status: open.

**Entry prerequisites:** [GO-WEB-03](../backlog/web.md#go-web-03), [GO-MSG-04](../backlog/msg.md#go-msg-04), [GDX-049](../implementation/09-actor-admission.md#gdx-049), [GDX-059](../implementation/10-model-tools-schemas.md#gdx-059).

**Implementation work:**

- [ ] Define durable event cursors, deduplication, snapshot fallback and authority-filtered replay independently of transport.
- [ ] Qualify Connect/browser/proxy streaming combinations and choose an explicit alternate transport when required.

**Failure cases to exercise:** Proxy buffers stream, HTTP downgrade, duplicate event, cursor predates retained history.

**Acceptance gate:**

- [ ] Reconnect does not lose a human stop decision or reinterpret transport acknowledgement as effect completion.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G86 — Connect Go streaming](https://connectrpc.com/docs/go/streaming/): primary API documentation inspected.

**Inherited theoretical basis:** [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-072

**Benchmark browser lifecycle limits** — status: open.

**Entry prerequisites:** [GO-PRF-01](../backlog/prf.md#go-prf-01), [GO-WEB-08](../backlog/web.md#go-web-08), [GDX-068](../implementation/12-browser-persistence.md#gdx-068), [GDX-070](../implementation/12-browser-persistence.md#gdx-070), [GDX-071](../implementation/12-browser-persistence.md#gdx-071).

**Implementation work:**

- [ ] Measure worker start, Wasm compilation, bridge copies, OPFS commits and foreground/background behavior on declared browsers.
- [ ] Separate cold caches, warm caches, local execution and remote round trips in reproducible manifests.

**Failure cases to exercise:** Background throttling, cache eviction, private mode, network reconnect storm.

**Acceptance gate:**

- [ ] Published browser footprint/throughput claims identify capabilities and lifecycle conditions actually measured.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G51 — Go WebAssembly](https://go.dev/wiki/WebAssembly): primary documentation inspected.
- [G52 — SQLite Wasm persistence](https://www.sqlite.org/wasm/doc/trunk/persistence.md): primary documentation inspected.
- [G86 — Connect Go streaming](https://connectrpc.com/docs/go/streaming/): primary API documentation inspected.

**Inherited theoretical basis:** [P15 — Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](https://www.usenix.org/events/nsdi11/tech/full_papers/Ghodsi.pdf), [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf), [P30 — Scientific Benchmarking of Parallel Computing Systems: Twelve Ways to Tell the Masses When Reporting Performance Results](https://htor.ethz.ch/publications/img/hoefler-scientific-benchmarking.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
