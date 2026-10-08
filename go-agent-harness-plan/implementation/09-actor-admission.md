# Actor turns, admission and system-wide progress

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Implement durable actor semantics and global admission; reuse goroutines, errgroup and semaphores as local primitives.

**API surface to qualify:** errgroup.WithContext/SetLimit/TryGo; semaphore.Weighted.Acquire/Release; harness ResourceVector, Reservation, TurnLease and ControlBudget interfaces.

## Proposed design

A goroutine is an execution mechanism, not a durable actor identity. An actor frame contains revisioned state, mailbox cursor, deduplication window, authority view, attempt generation and pending operation IDs. A turn reads an immutable frame and messages, proposes a new frame plus outgoing intents, then commits them together. Outgoing dispatch follows acceptance. Replay may reproduce an intent; it must not repeat an unqualified external effect.

Admission uses a resource vector: CPU/provider slots, Go and native bytes, database connections, snapshot-pin bytes, scratch disk, mailbox bytes and output-buffer bytes. Reserve a compatible vector before starting a phase; do not acquire scarce resources piecemeal while waiting for another phase's reservation. Actual memory/disk use is reconciled against estimates with bounded escalation or interruption. A soft Go memory limit is not hard enforcement of this vector.

Use separate capacities for ordinary work, commit settlement, cancellation and disaster recovery. Reserve control execution capacity as well as queue entries; an emergency message in a full process still needs memory and CPU to run. Ordinary work cannot borrow the last recovery capacity. Long compiler/model operations release turn execution capacity while preserving a bounded durable wait record. Never hold a database transaction while waiting on a model, worker admission or another actor reply.

G69 and G70 provide useful local concurrency limits. They do not enforce this multi-resource protocol. Avoid submitting blocking child work into the same saturated group while holding all its parent slots. A structured fork creates child attempts and releases or exchanges the parent reservation before joining. Define weighted fairness across runs and task classes, aging, maximum wait and starvation detection. Failed admission is a visible state, not an invisible blocked goroutine.

Wait-for diagnostics link operation IDs, leases and resources. Detect cycles and apply a declared victim policy; preserve accepted work and reconcile effects before retrying. Conflict reconciliation also needs bounded rounds, a deadline, deterministic tie-breaking or explicit human escalation. Throughput measurements must count accepted useful work, including wasted speculative attempts and cleanup cost.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-049

**Implement atomic actor turn acceptance** — status: open.

**Entry prerequisites:** [GO-ACT-01](../backlog/act.md#go-act-01), [GO-MSG-03](../backlog/msg.md#go-msg-03), [GDX-002](../implementation/01-storage-publication.md#gdx-002), [GDX-004](../implementation/01-storage-publication.md#gdx-004).

**Implementation work:**

- [ ] Commit next frame, inbox cursor, dedup records and outgoing intents under one publication identity.
- [ ] Dispatch only accepted intents and restore pending operations from the durable frame after restart.

**Failure cases to exercise:** Crash after frame commit, duplicate delivery, actor generation replaced, failed outbox dispatch.

**Acceptance gate:**

- [ ] Crash at every turn boundary cannot lose an accepted message or repeat an unqualified effect.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G33 — Protoactor Go](https://github.com/asynkron/protoactor-go): primary documentation inspected.
- [G34 — Ergo](https://github.com/ergo-services/ergo): primary documentation inspected.
- [G67 — Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): pinned implementation sections inspected.

**Inherited theoretical basis:** [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P15 — Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](https://www.usenix.org/events/nsdi11/tech/full_papers/Ghodsi.pdf), [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-050

**Implement vector admission by phase** — status: open.

**Entry prerequisites:** [GO-LIV-01](../backlog/liv.md#go-liv-01), [GO-LIV-02](../backlog/liv.md#go-liv-02), [GDX-049](../implementation/09-actor-admission.md#gdx-049).

**Implementation work:**

- [ ] Define phase resource vectors and reserve atomically under a central or formally equivalent partitioned admission policy.
- [ ] Reconcile actual usage and exchange reservations before starting a child phase or waiting for a join.

**Failure cases to exercise:** Nested errgroup saturation, connection plus pin deadlock, underestimated native allocation.

**Acceptance gate:**

- [ ] No admitted phase holds resources while indefinitely waiting for a reservation forbidden by its acquisition rules.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G69 — errgroup execution API](https://pkg.go.dev/golang.org/x/sync/errgroup): primary API documentation inspected.
- [G70 — Weighted semaphore API](https://pkg.go.dev/golang.org/x/sync/semaphore): primary API documentation inspected.

**Inherited theoretical basis:** [P15 — Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](https://www.usenix.org/events/nsdi11/tech/full_papers/Ghodsi.pdf), [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-051

**Reserve cancellation and settlement capacity** — status: open.

**Entry prerequisites:** [GO-LIV-03](../backlog/liv.md#go-liv-03), [GO-OPS-06](../backlog/ops.md#go-ops-06), [GDX-050](../implementation/09-actor-admission.md#gdx-050), [GDX-003](../implementation/01-storage-publication.md#gdx-003).

**Implementation work:**

- [ ] Allocate separate bounded queues, worker slots, memory and disk headroom for cancellation, commit inspection and recovery.
- [ ] Refuse ordinary work before consuming the declared control reserve and exercise control paths under maximum admitted load.

**Failure cases to exercise:** Full mailbox, disk near quota, all workers blocked, commit acknowledgement lost.

**Acceptance gate:**

- [ ] Stop and settlement complete within their specified bounds or produce an explicit quarantined state.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G69 — errgroup execution API](https://pkg.go.dev/golang.org/x/sync/errgroup): primary API documentation inspected.
- [G70 — Weighted semaphore API](https://pkg.go.dev/golang.org/x/sync/semaphore): primary API documentation inspected.

**Inherited theoretical basis:** [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P28 — FoundationDB: A Distributed Unbundled Transactional Key Value Store](https://www.foundationdb.org/files/fdb-paper.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-052

**Implement fair scheduling and wait diagnostics** — status: open.

**Entry prerequisites:** [GO-LIV-04](../backlog/liv.md#go-liv-04), [GO-SPC-04](../backlog/spc.md#go-spc-04), [GDX-050](../implementation/09-actor-admission.md#gdx-050).

**Implementation work:**

- [ ] Specify run/task weights, aging, queue limits and max-wait responses; record wait-for edges by durable operation ID.
- [ ] Detect resource/dependency cycles and apply a reviewed victim/recovery policy with reproducible scheduler traces.

**Failure cases to exercise:** Priority inversion, stalled worker, cyclic joins, unfair hot actor.

**Acceptance gate:**

- [ ] A continuously eligible task progresses under the stated assumptions, and violations have inspectable causes.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G69 — errgroup execution API](https://pkg.go.dev/golang.org/x/sync/errgroup): primary API documentation inspected.
- [G70 — Weighted semaphore API](https://pkg.go.dev/golang.org/x/sync/semaphore): primary API documentation inspected.

**Inherited theoretical basis:** [P15 — Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](https://www.usenix.org/events/nsdi11/tech/full_papers/Ghodsi.pdf), [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf), [P30 — Scientific Benchmarking of Parallel Computing Systems: Twelve Ways to Tell the Masses When Reporting Performance Results](https://htor.ethz.ch/publications/img/hoefler-scientific-benchmarking.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-053

**Bound reconciliation and speculative work** — status: open.

**Entry prerequisites:** [GO-TXN-07](../backlog/txn.md#go-txn-07), [GO-PLN-05](../backlog/pln.md#go-pln-05), [GDX-048](../implementation/08-query-receipt-engine.md#gdx-048), [GDX-052](../implementation/09-actor-admission.md#gdx-052).

**Implementation work:**

- [ ] Track reconciliation round, conflicting receipt set, cost budget and deadline in a revisioned conflict object.
- [ ] Escalate to deterministic serialization, a different method or human decision when automatic negotiation exhausts its allowance.

**Failure cases to exercise:** Oscillating edits, repeated stale rebases, speculative branch storm, ambiguous tie.

**Acceptance gate:**

- [ ] Two agents cannot spend unbounded resources repeatedly replacing each other's valid proposals.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G36 — Salsa algorithm](https://salsa-rs.github.io/salsa/reference/algorithm.html): primary documentation inspected.
- [G56 — rapid](https://pkg.go.dev/pgregory.net/rapid): primary documentation inspected.

**Inherited theoretical basis:** [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P07 — Serializable Snapshot Isolation in PostgreSQL](https://arxiv.org/pdf/1208.4179), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-054

**Validate progress across component boundaries** — status: open.

**Entry prerequisites:** [GO-SPC-01](../backlog/spc.md#go-spc-01), [GO-LIV-07](../backlog/liv.md#go-liv-07), [GDX-049](../implementation/09-actor-admission.md#gdx-049), [GDX-051](../implementation/09-actor-admission.md#gdx-051), [GDX-052](../implementation/09-actor-admission.md#gdx-052), [GDX-053](../implementation/09-actor-admission.md#gdx-053).

**Implementation work:**

- [ ] Extend the shared state model with admissions, worker leases, pins, commit queue and emergency capacity.
- [ ] Explore tiny capacities and adversarial completion orders, then replay counterexample traces through the Go integration harness.

**Failure cases to exercise:** GC waits for checkpoint pin, cancellation waits for saturated executor, worker dies holding lease.

**Acceptance gate:**

- [ ] Stated progress properties include fairness assumptions and no component-local test is presented as a system-wide proof.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G55 — testing/synctest](https://pkg.go.dev/testing/synctest): primary documentation inspected.
- [G56 — rapid](https://pkg.go.dev/pgregory.net/rapid): primary documentation inspected.
- [G69 — errgroup execution API](https://pkg.go.dev/golang.org/x/sync/errgroup): primary API documentation inspected.
- [G70 — Weighted semaphore API](https://pkg.go.dev/golang.org/x/sync/semaphore): primary API documentation inspected.

**Inherited theoretical basis:** [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf), [P27 — Finding and Reproducing Heisenbugs in Concurrent Programs](https://www.usenix.org/events/osdi08/tech/full_papers/musuvathi/musuvathi.pdf), [P28 — FoundationDB: A Distributed Unbundled Transactional Key Value Store](https://www.foundationdb.org/files/fdb-paper.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
