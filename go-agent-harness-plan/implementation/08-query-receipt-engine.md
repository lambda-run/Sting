# Incremental query execution and predicate receipts

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Implement the harness engine in Go; reuse understood incremental algorithms and primitive data structures.

**API surface to qualify:** TrackedReader, QueryRule, MemoStore, ReceiptValidator and ScopeEpochIndex are proposed harness interfaces, not claims about an existing package.

## Proposed design

A memo key includes query rule/schema, canonical parameters, source snapshot, configuration and visibility view. Store lifecycle separately from value truth and completeness. A failed computation has diagnostics; an incomplete collection has a coverage object; a complete empty collection can support absence only within its declared universe. These distinctions survive serialization and plan/context rendering.

Start with a conservative receipt engine. Every tracked field read records an immutable revision reference. Every membership/absence query records the searched scope, predicate parameters, configuration coverage and scope epoch. Mutations increment every affected scope epoch atomically with publication, even if the scope returns to the same content later. For more complex predicates, either enumerate all affected scope partitions soundly or use a coarser project epoch. Over-invalidation is acceptable as an initial performance tradeoff; under-invalidation is a correctness bug.

Memo reuse: check rule/provider compatibility; validate input and coverage receipts; if unchanged, reuse; otherwise re-evaluate; compare outputs under that query family's equality; propagate change only where needed. A type-fact equality can ignore comments, while source spans and documentation facts cannot. Branching snapshots have independent lineage/epoch histories; a scalar global revision counter cannot alone establish validity across branches.

Shared execution uses a keyed in-flight record with subscriber leases. Cancellation removes one subscriber and releases its reservation; only the last owner may stop otherwise-unneeded work. Worker completion is installed by comparing execution generation and input manifest. A completed stale worker result remains an artifact but does not overwrite a newer memo.

Recursive rules declare a lattice and monotonicity/convergence policy or are rejected. Strongly connected components publish a coherent fixed-point result and coverage receipt. Exhausted iteration budget returns incomplete/failed according to the rule, never a convenient empty answer. Pure query functions cannot call arbitrary filesystem, network, clock or random APIs; necessary external inputs are explicit versioned observations.

Optimization work—fine predicate ranges, incremental indexes, chunked memo storage and prioritized scheduling—must run against a reference evaluator and conflict fixtures. The current paper-backed C query contract remains the semantic baseline.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-043

**Implement validated query result variants** — status: open.

**Entry prerequisites:** [GO-QRY-01](../backlog/qry.md#go-qry-01), [GO-PLN-02](../backlog/pln.md#go-pln-02).

**Implementation work:**

- [ ] Define constructors/decoders for lifecycle, truth, coverage and diagnostics so invalid combinations cannot enter durable state.
- [ ] Make plan conditions and context retrieval branch explicitly on incomplete, unknown, failed and computing.

**Failure cases to exercise:** Cancelled memo marked complete, failed query mapped to false, coverage omitted.

**Acceptance gate:**

- [ ] An empty partial index cannot satisfy a global no-callers precondition.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G36 — Salsa algorithm](https://salsa-rs.github.io/salsa/reference/algorithm.html): primary documentation inspected.
- [G47 — fxamacker CBOR](https://github.com/fxamacker/cbor): primary documentation inspected.
- [G84 — JSON Schema Go compiler](https://pkg.go.dev/github.com/santhosh-tekuri/jsonschema/v6): primary API documentation inspected.

**Inherited theoretical basis:** [P05 — Adapton: Composable, Demand-Driven Incremental Computation](https://www.cs.umd.edu/~mwh/papers/adapton-submit.pdf), [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P08 — Differential Dataflow](https://www.cidrdb.org/cidr2013/Papers/CIDR13_Paper111.pdf), [P13 — SHOP2: An HTN Planning System](https://www.cs.umd.edu/~nau/papers/nau2003shop2.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-044

**Implement conservative scope epochs** — status: open.

**Entry prerequisites:** [GO-QRY-03](../backlog/qry.md#go-qry-03), [GO-TDB-05](../backlog/tdb.md#go-tdb-05), [GDX-004](../implementation/01-storage-publication.md#gdx-004), [GDX-043](../implementation/08-query-receipt-engine.md#gdx-043).

**Implementation work:**

- [ ] Define mutation-to-scope impact rules and update epochs in the same publication transaction as membership changes.
- [ ] Store predicate parameters and searched universe in absence receipts; use coarse invalidation when impact is uncertain.

**Failure cases to exercise:** ABA content, missed destination scope, visibility-filtered absence, partial index watermark.

**Acceptance gate:**

- [ ] Insert/delete/reinsert and rename/move races invalidate all affected negative observations.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G36 — Salsa algorithm](https://salsa-rs.github.io/salsa/reference/algorithm.html): primary documentation inspected.
- [G67 — Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): pinned implementation sections inspected.

**Inherited theoretical basis:** [P07 — Serializable Snapshot Isolation in PostgreSQL](https://arxiv.org/pdf/1208.4179), [P08 — Differential Dataflow](https://www.cidrdb.org/cidr2013/Papers/CIDR13_Paper111.pdf), [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-045

**Implement memo validation and backdating** — status: open.

**Entry prerequisites:** [GO-QRY-04](../backlog/qry.md#go-qry-04), [GO-IDN-04](../backlog/idn.md#go-idn-04), [GDX-043](../implementation/08-query-receipt-engine.md#gdx-043), [GDX-044](../implementation/08-query-receipt-engine.md#gdx-044).

**Implementation work:**

- [ ] Compare receipt closure before reuse and define equality separately for syntax, source, type and documentation facts.
- [ ] Persist derived-result lineage and re-evaluation evidence without importing provider-local pointers across snapshots.

**Failure cases to exercise:** Overbroad equality, branch mismatch, provider upgrade, stale span reuse.

**Acceptance gate:**

- [ ] Comment-only edits may reuse type facts while invalidating source locations and documentation dependencies.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G36 — Salsa algorithm](https://salsa-rs.github.io/salsa/reference/algorithm.html): primary documentation inspected.
- [G05 — go/packages](https://pkg.go.dev/golang.org/x/tools/go/packages): primary documentation inspected.
- [G08 — Goldmark v2](https://github.com/yuin/goldmark): primary documentation inspected.

**Inherited theoretical basis:** [P05 — Adapton: Composable, Demand-Driven Incremental Computation](https://www.cs.umd.edu/~mwh/papers/adapton-submit.pdf), [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P07 — Serializable Snapshot Isolation in PostgreSQL](https://arxiv.org/pdf/1208.4179), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-046

**Implement shared-query subscriber leases** — status: open.

**Entry prerequisites:** [GO-QRY-06](../backlog/qry.md#go-qry-06), [GO-LIV-05](../backlog/liv.md#go-liv-05), [GDX-050](../implementation/09-actor-admission.md#gdx-050).

**Implementation work:**

- [ ] Track owner counts, per-subscriber cancellation and a generation-tagged result installation point.
- [ ] Bound queued work and retained snapshots, cancelling only when no valid owner remains.

**Failure cases to exercise:** Last-owner race, new subscriber during cancel, worker completion after replacement.

**Acceptance gate:**

- [ ] Cancelling one actor cannot destroy a result still needed by another or install a late stale result.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G69 — errgroup execution API](https://pkg.go.dev/golang.org/x/sync/errgroup): primary API documentation inspected.
- [G70 — Weighted semaphore API](https://pkg.go.dev/golang.org/x/sync/semaphore): primary API documentation inspected.
- [G36 — Salsa algorithm](https://salsa-rs.github.io/salsa/reference/algorithm.html): primary documentation inspected.

**Inherited theoretical basis:** [P15 — Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](https://www.usenix.org/events/nsdi11/tech/full_papers/Ghodsi.pdf), [P17 — Hazard Pointers: Safe Memory Reclamation for Lock-Free Objects](https://www.cs.otago.ac.nz/cosc440/readings/hazard-pointers.pdf), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-047

**Implement declared recursive analysis** — status: open.

**Entry prerequisites:** [GO-QRY-05](../backlog/qry.md#go-qry-05), [GO-SPC-03](../backlog/spc.md#go-spc-03), [GDX-043](../implementation/08-query-receipt-engine.md#gdx-043).

**Implementation work:**

- [ ] Require fixed-point rules to expose lattice, merge, monotonicity assumptions and iteration/work bounds.
- [ ] Evaluate strongly connected components coherently and persist incomplete convergence evidence.

**Failure cases to exercise:** Nonmonotone rule, expanding universe, iteration exhaustion, cycle introduced by provider update.

**Acceptance gate:**

- [ ] Cycles never resolve by silently substituting empty sets or false values.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G36 — Salsa algorithm](https://salsa-rs.github.io/salsa/reference/algorithm.html): primary documentation inspected.

**Inherited theoretical basis:** [P08 — Differential Dataflow](https://www.cidrdb.org/cidr2013/Papers/CIDR13_Paper111.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf), [P27 — Finding and Reproducing Heisenbugs in Concurrent Programs](https://www.usenix.org/events/osdi08/tech/full_papers/musuvathi/musuvathi.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-048

**Build receipt-driven selective invalidation** — status: open.

**Entry prerequisites:** [GO-QRY-07](../backlog/qry.md#go-qry-07), [GO-SPC-05](../backlog/spc.md#go-spc-05), [GDX-044](../implementation/08-query-receipt-engine.md#gdx-044), [GDX-045](../implementation/08-query-receipt-engine.md#gdx-045), [GDX-046](../implementation/08-query-receipt-engine.md#gdx-046), [GDX-047](../implementation/08-query-receipt-engine.md#gdx-047).

**Implementation work:**

- [ ] Maintain reverse dependencies from object fields, scopes, configs and rule versions into memos, contexts and proposals.
- [ ] Compare every optimized invalidation result with a full reference recomputation on generated edit histories.

**Failure cases to exercise:** Missing reverse edge, stale context assembly, cache eviction losing dependency knowledge.

**Acceptance gate:**

- [ ] No accepted result differs from full recomputation within the declared analysis coverage.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G36 — Salsa algorithm](https://salsa-rs.github.io/salsa/reference/algorithm.html): primary documentation inspected.
- [G56 — rapid](https://pkg.go.dev/pgregory.net/rapid): primary documentation inspected.

**Inherited theoretical basis:** [P07 — Serializable Snapshot Isolation in PostgreSQL](https://arxiv.org/pdf/1208.4179), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf), [P31 — Finding and Understanding Bugs in C Compilers](https://users.cs.utah.edu/~regehr/papers/pldi11-preprint.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
