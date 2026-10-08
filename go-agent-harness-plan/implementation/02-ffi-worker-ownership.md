# FFI, native handles and worker termination

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Bind only narrow justified APIs; use process workers for large or untrusted native providers.

**API surface to qualify:** purego RegisterFunc/RegisterLibFunc/NewCallback; cgo.Handle/Pinner qualification; native alloc/free ABI; wazero RuntimeConfig and module Close.

## Proposed design

Define one ownership sheet per native function: exact calling convention, widths/alignment, parameter ownership, whether input pointers escape, output allocation/free function, callback lifetime, allowed threads, reentrancy, blocking behavior and error domain. Generate Go wrappers from reviewed ABI descriptors where possible. Verify sizes and offsets using a compiled native probe rather than matching Go structs by visual inspection. G68 documents that signature/layout correctness is not checked by the binding.

Do not allocate a new purego callback for every actor or request. Its documented callback allocation model requires a bounded strategy. Prefer a small stable trampoline set plus an explicit user-data/handle registry when the C ABI permits it. Logical handle deletion, native object destruction and trampoline allocation lifetime are separate events. If an API requires per-request callback addresses and cannot be safely bounded, move it into recyclable workers or choose another binding route.

Registry keys contain worker/owner generation and a monotonically managed slot generation. A callback first checks the registry entry, snapshots immutable result bytes, and enqueues a bounded completion. It does not acquire a broker commit lock or run a model call on the native thread. Unregister only after the native API establishes that no further callbacks can occur; otherwise fence and retain the entry until worker termination. Do not use a Go pointer value as a durable user-data token.

Foreign memory is charged on allocation and released after the native destructor confirms completion. Returning a Go slice over native bytes creates a lease, not ownership. Async callers copy or retain the lease explicitly. A finalizer is diagnostic only. A native crash, process-wide corruption or uninterruptible call is handled at a worker boundary, not by assuming Go recover makes the broker safe.

Wasm is another provider route, with its own host-function limits. G73 documents explicit cancellation configuration and per-memory limits. The harness additionally budgets number of modules, compiled-code caches, tables, host buffers and host callback work. An interrupted module is unusable until recreated; caches contain compiled code only and never live authority.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-007

**Generate an ABI conformance manifest** — status: open.

**Entry prerequisites:** [GEX-17](../backlog/go-specific.md#gex-17), [GEX-18](../backlog/go-specific.md#gex-18).

**Implementation work:**

- [ ] Define signature, struct-layout, allocator-pair, callback and error-domain descriptors for each imported native symbol.
- [ ] Build native size/offset probes and Go cross-checks for every supported architecture and loader variant.

**Failure cases to exercise:** Wrong library version, padding mismatch, integer truncation, unsupported callback ABI.

**Acceptance gate:**

- [ ] A mismatch is detected before authoritative state is opened or provider work begins.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G26 — purego](https://github.com/ebitengine/purego): primary documentation inspected.
- [G27 — cgo rules](https://pkg.go.dev/cmd/cgo): search-discovery; deeper qualification open.
- [G68 — purego callback and ABI API](https://pkg.go.dev/github.com/ebitengine/purego): primary API documentation inspected.

## GDX-008

**Bound native callback allocation** — status: open.

**Entry prerequisites:** [GEX-18](../backlog/go-specific.md#gex-18), [GO-MEM-02](../backlog/mem.md#go-mem-02), [GDX-007](../implementation/02-ffi-worker-ownership.md#gdx-007).

**Implementation work:**

- [ ] Inventory callbacks that can share a stable trampoline and those requiring unique addresses.
- [ ] Implement a bounded generation-tagged registry; choose worker recycling or another route for APIs that cannot meet its lifecycle contract.

**Failure cases to exercise:** Callback-per-request growth, callback after close, stale slot reused for a new owner.

**Acceptance gate:**

- [ ] Long-running repeated operations do not allocate unbounded unreleasable callbacks.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G68 — purego callback and ABI API](https://pkg.go.dev/github.com/ebitengine/purego): primary API documentation inspected.

**Inherited theoretical basis:** [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-009

**Make native result ownership explicit** — status: open.

**Entry prerequisites:** [GO-MEM-01](../backlog/mem.md#go-mem-01), [GO-CTR-02](../backlog/ctr.md#go-ctr-02), [GDX-007](../implementation/02-ffi-worker-ownership.md#gdx-007).

**Implementation work:**

- [ ] Copy transient native buffers before enqueue or expose a leased immutable view with the matching destructor.
- [ ] Record allocator origin, byte charge and allowed lifetime in the generated wrapper; prohibit hidden retain across async dispatch.

**Failure cases to exercise:** Destructor before copy, aliased byte slice, double free, foreign allocation omitted from quota.

**Acceptance gate:**

- [ ] Closing a statement/tree cannot invalidate bytes already promised to an accepted result.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G27 — cgo rules](https://pkg.go.dev/cmd/cgo): search-discovery; deeper qualification open.
- [G68 — purego callback and ABI API](https://pkg.go.dev/github.com/ebitengine/purego): primary API documentation inspected.

**Inherited theoretical basis:** [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P17 — Hazard Pointers: Safe Memory Reclamation for Lock-Free Objects](https://www.cs.otago.ac.nz/cosc440/readings/hazard-pointers.pdf), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-010

**Separate native callbacks from actor turns** — status: open.

**Entry prerequisites:** [GO-ACT-05](../backlog/act.md#go-act-05), [GO-LIV-02](../backlog/liv.md#go-liv-02), [GDX-008](../implementation/02-ffi-worker-ownership.md#gdx-008), [GDX-009](../implementation/02-ffi-worker-ownership.md#gdx-009).

**Implementation work:**

- [ ] Limit callbacks to validation, bounded copying and nonblocking completion enqueue; define overflow behavior without dropping settlement.
- [ ] Add reentrancy guards and a control-path reservation so callbacks never wait for a turn that is waiting for them.

**Failure cases to exercise:** Reentrant close, full completion queue, broker lock held across native call.

**Acceptance gate:**

- [ ] A callback during native Close cannot deadlock the broker or execute an actor transition concurrently.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G68 — purego callback and ABI API](https://pkg.go.dev/github.com/ebitengine/purego): primary API documentation inspected.
- [G69 — errgroup execution API](https://pkg.go.dev/golang.org/x/sync/errgroup): primary API documentation inspected.

**Inherited theoretical basis:** [P15 — Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](https://www.usenix.org/events/nsdi11/tech/full_papers/Ghodsi.pdf), [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-011

**Implement killable native job ownership** — status: open.

**Entry prerequisites:** [GO-LNG-05](../backlog/lng.md#go-lng-05), [GO-OPS-06](../backlog/ops.md#go-ops-06), [GDX-010](../implementation/02-ffi-worker-ownership.md#gdx-010).

**Implementation work:**

- [ ] Assign each worker process a lease, generation, operation set and descendant boundary; record uncertain writes separately.
- [ ] On cancellation timeout, fence before termination, then expire handles/pins and reconcile outputs from durable IDs.

**Failure cases to exercise:** Native hang, fatal crash, orphan compiler child, late shared-memory reply.

**Acceptance gate:**

- [ ] Worker death settles or quarantines every owned resource without accepting stale completions.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G41 — os/exec](https://pkg.go.dev/os/exec): primary documentation inspected.
- [G68 — purego callback and ABI API](https://pkg.go.dev/github.com/ebitengine/purego): primary API documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-012

**Qualify Wasm aggregate limits** — status: open.

**Entry prerequisites:** [GO-VM-01](../backlog/vm.md#go-vm-01), [GEX-27](../backlog/go-specific.md#gex-27), [GDX-009](../implementation/02-ffi-worker-ownership.md#gdx-009).

**Implementation work:**

- [ ] Set explicit module cancellation and memory limits, then add harness quotas for caches, modules, host buffers and host functions.
- [ ] Exercise interpreter/compiler modes and host calls that ignore cancellation; select process isolation where hard termination is required.

**Failure cases to exercise:** Multiple memories/modules, growing code cache, blocked host function, stale module handle.

**Acceptance gate:**

- [ ] The measured process-wide limit holds across multiple modules and a cancelled instance is never reused.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G28 — wazero](https://github.com/tetratelabs/wazero): primary documentation inspected.
- [G73 — wazero runtime configuration](https://pkg.go.dev/github.com/tetratelabs/wazero): primary API documentation inspected.

**Inherited theoretical basis:** [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P30 — Scientific Benchmarking of Parallel Computing Systems: Twelve Ways to Tell the Masses When Reporting Performance Results](https://htor.ethz.ch/publications/img/hoefler-scientific-benchmarking.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
