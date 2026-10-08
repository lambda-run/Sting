# Storage APIs and conditional publication

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Wrap Turso with an explicit contract; implement publication and settlement ourselves.

**API surface to qualify:** database/sql DB.Conn, Conn.BeginTx, Tx.Commit/Rollback, Rows.Close/Err, Conn.Raw; pinned Turso driver; no assumed engine-specific isolation API.

## Proposed design

The new pinned-source observation is important: the inspected Turso v0.8.2 driver starts `BEGIN` without using supplied transaction options, and its Commit implementation uses a background context. See G67. This is an implementation observation, not an independently established engine isolation guarantee. The harness adapter must reject options it cannot enforce and must own a separate publication-settlement deadline. A caller cancellation cannot be treated as evidence that a commit did not happen.

Proposed metadata tables: `objects(revision, schema, payload_ref)`, `heads(namespace, object_id, generation, revision)`, `scope_epochs(scope_id, config_id, epoch)`, `publications(id, proposal_digest, owner_generation, state)`, `receipts(id, kind, payload_ref)`, `pins(owner, generation, root, expiry)`, and journal/outbox tables. These are logical table contracts; SQL types, foreign keys, indexes and engine-specific durability settings require qualification. A publication ID is allocated before attempting the transaction and reused for outcome inspection.

Publication sequence: pin candidate and analysis inputs; run expensive validation; acquire the single commit reservation; obtain a connection; begin a short supported transaction; inspect an existing publication record by ID; compare all expected head/scope/authority generations; append objects and transition records; update heads with checked row counts; commit; then acknowledge and dispatch outbox effects. A retry with the same ID and different proposal digest is rejected. Rollback never deletes already accepted history.

Before a metadata commit may reference an external payload block, stage the immutable bytes, verify their digest and satisfy the selected backend's durable-install contract. Publish only installed payload references. A crash may leave unreferenced blocks for later collection; it must not leave accepted roots pointing to missing bytes. GC must honor staging/checkpoint pins and synchronize its root snapshot with publication. If payloads instead live inside the same database transaction, qualify its corresponding durability and size limits.

If the store cannot enforce atomicity over those changes, the backend fails this profile. A serialized application writer does not by itself prevent another unbrokered writer; all write access to authoritative tables must be controlled. Each newly created declaration increments its affected membership generations in the same transaction. Cache/index updates may lag only when their freshness is visible and negative results remain nonauthoritative.

The queue bounds candidate count and retained bytes. No model call, provider analysis, filesystem mount or remote sync runs while holding the database transaction. After an uncertain result, quarantine the connection if needed and inspect by publication ID through a healthy path. Do not use a new publication ID simply because the original request timed out.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-001

**Enforce supported transaction options** — status: open.

**Entry prerequisites:** [GO-TDB-01](../backlog/tdb.md#go-tdb-01), [GO-TDB-05](../backlog/tdb.md#go-tdb-05).

**Implementation work:**

- [ ] Build an adapter capability table for isolation, read-only mode, cancellation and durability; reject unsupported options before BeginTx.
- [ ] Add a pinned-driver conformance test that inspects requested versus effective behavior rather than trusting a nil error.

**Failure cases to exercise:** Ignored read-only or isolation request, driver upgrade changing defaults.

**Acceptance gate:**

- [ ] A nondefault option cannot be reported enforced without evidence; fallback behavior is explicit in the profile.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G66 — database/sql lifecycle API](https://pkg.go.dev/database/sql): primary API documentation inspected.
- [G67 — Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): pinned implementation sections inspected.

**Inherited theoretical basis:** [P07 — Serializable Snapshot Isolation in PostgreSQL](https://arxiv.org/pdf/1208.4179), [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-002

**Implement idempotent publication identity** — status: open.

**Entry prerequisites:** [GO-REV-05](../backlog/rev.md#go-rev-05), [GO-STA-05](../backlog/sta.md#go-sta-05), [GDX-001](../implementation/01-storage-publication.md#gdx-001).

**Implementation work:**

- [ ] Persist proposal digest and publication ID with the coordinated head updates, and reject ID reuse for another digest.
- [ ] Add InspectPublication with accepted, absent-at-observed-store-state and unresolved outcomes; preserve the original ID across reconciliation.

**Failure cases to exercise:** Timeout after commit, process crash before acknowledgement, duplicate ID with changed content.

**Acceptance gate:**

- [ ] Lost commit acknowledgement resolves to the original accepted publication or an explicit unresolved state, never duplicate accepted history.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G66 — database/sql lifecycle API](https://pkg.go.dev/database/sql): primary API documentation inspected.
- [G67 — Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): pinned implementation sections inspected.

**Inherited theoretical basis:** [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-003

**Separate caller cancellation from settlement** — status: open.

**Entry prerequisites:** [GO-OPS-03](../backlog/ops.md#go-ops-03), [GO-LIV-03](../backlog/liv.md#go-liv-03), [GDX-002](../implementation/01-storage-publication.md#gdx-002).

**Implementation work:**

- [ ] Stop new preparation on caller cancellation, but give commit inspection and cleanup an independently budgeted control context.
- [ ] Define connection disposal and backend restart policy for a commit that exceeds its bounded settlement window.

**Failure cases to exercise:** Cancel before BEGIN, during commit, after durable commit, during rollback failure.

**Acceptance gate:**

- [ ] Cancellation cannot claim rollback from an error alone, and stuck cleanup cannot consume ordinary or emergency capacity indefinitely.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G66 — database/sql lifecycle API](https://pkg.go.dev/database/sql): primary API documentation inspected.
- [G67 — Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): pinned implementation sections inspected.

**Inherited theoretical basis:** [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf), [P28 — FoundationDB: A Distributed Unbundled Transactional Key Value Store](https://www.foundationdb.org/files/fdb-paper.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-004

**Implement checked metadata updates** — status: open.

**Entry prerequisites:** [GO-QRY-03](../backlog/qry.md#go-qry-03), [GO-TXN-06](../backlog/txn.md#go-txn-06), [GDX-001](../implementation/01-storage-publication.md#gdx-001), [GDX-002](../implementation/01-storage-publication.md#gdx-002).

**Implementation work:**

- [ ] Specify SQL constraints and update predicates for head generations, scope epochs, publication rows and outbox intents, plus the durable-install barrier for external payload blocks.
- [ ] Treat unexpected affected-row counts as conflicts or corruption signals; prohibit untracked metadata writers.

**Failure cases to exercise:** Head ABA, missing scope update, external writer, missing payload after crash, GC during staging, partial metadata mutation.

**Acceptance gate:**

- [ ] Two proposals based on one scope epoch cannot both introduce the same forbidden binding.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G66 — database/sql lifecycle API](https://pkg.go.dev/database/sql): primary API documentation inspected.
- [G67 — Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): pinned implementation sections inspected.

**Inherited theoretical basis:** [P07 — Serializable Snapshot Isolation in PostgreSQL](https://arxiv.org/pdf/1208.4179), [P08 — Differential Dataflow](https://www.cidrdb.org/cidr2013/Papers/CIDR13_Paper111.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-005

**Close rows and raw handles correctly** — status: open.

**Entry prerequisites:** [GO-TDB-02](../backlog/tdb.md#go-tdb-02), [GO-CTR-05](../backlog/ctr.md#go-ctr-05), [GDX-001](../implementation/01-storage-publication.md#gdx-001).

**Implementation work:**

- [ ] Lease explicit connections only where needed and close every Rows/Stmt before releasing ownership; keep Raw values inside their callback.
- [ ] Instrument connection wait duration and outstanding leases, including error and cancellation paths.

**Failure cases to exercise:** Early row exit, Scan error, leaked Ping result, escaped driver handle.

**Acceptance gate:**

- [ ] Repeated cancelled scans and health checks return connection/pin counts to the declared baseline.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G66 — database/sql lifecycle API](https://pkg.go.dev/database/sql): primary API documentation inspected.
- [G25 — zombiezen SQLite](https://pkg.go.dev/zombiezen.com/go/sqlite): search-discovery; deeper qualification open.

**Inherited theoretical basis:** [P07 — Serializable Snapshot Isolation in PostgreSQL](https://arxiv.org/pdf/1208.4179), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P17 — Hazard Pointers: Safe Memory Reclamation for Lock-Free Objects](https://www.cs.otago.ac.nz/cosc440/readings/hazard-pointers.pdf), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-006

**Specify backup versus checkpoint closure** — status: open.

**Entry prerequisites:** [GO-TDB-06](../backlog/tdb.md#go-tdb-06), [GO-UPG-06](../backlog/upg.md#go-upg-06), [GDX-002](../implementation/01-storage-publication.md#gdx-002), [GDX-005](../implementation/01-storage-publication.md#gdx-005).

**Implementation work:**

- [ ] Map actual engine checkpoint/backup calls to immutable object roots and journal positions, with a separate consistency manifest.
- [ ] Test a snapshot backup while writes continue and interrupt both engine copying and manifest finalization.

**Failure cases to exercise:** Database copied without journal state, interrupted backup, missing native decoder payload.

**Acceptance gate:**

- [ ] A backup is accepted only when every retained head/operation reference is present and verifiable on a clean host.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G21 — Turso Go driver](https://pkg.go.dev/turso.tech/database/tursogo): primary documentation inspected.
- [G25 — zombiezen SQLite](https://pkg.go.dev/zombiezen.com/go/sqlite): search-discovery; deeper qualification open.
- [G67 — Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): pinned implementation sections inspected.

**Inherited theoretical basis:** [P07 — Serializable Snapshot Isolation in PostgreSQL](https://arxiv.org/pdf/1208.4179), [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
