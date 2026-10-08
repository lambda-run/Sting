# Babel providers and embedded JavaScript runtime design

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Use the real Babel/Recast ecosystem as reference; qualify Node, browser and Sobek/Goja routes independently.

**API surface to qualify:** Babel parser/traverse/types and Recast; TypeScript supported API pending qualification; Sobek Runtime, Interrupt, NewPromise and module hooks.

## Proposed design

The provider owns a pinned package closure and exposes native-schema traversal, facts and transformations. Its handshake returns package/plugin/configuration digests and node-schema descriptors. Requests identify a source snapshot, source mode, plugin list and required capabilities. Parser output is retained before normalization, including all plugin-specific fields and diagnostics. Generic cross-language facts are additional indexes, not replacement ASTs.

A Go-only JS runtime is attractive for packaging, but qualification uses the actual required Babel/Recast/plugin graph. Inventory dynamic imports, filesystem lookups, timers, text encodings and environment reads. Bundle what can be bundled, and expose only explicit host facilities. Do not emulate arbitrary Node filesystem or process APIs merely to make packages load; a provider that requires them may remain an isolated Node worker.

For Sobek [G90](https://pkg.go.dev/github.com/grafana/sobek), one event loop owns runtime values and promise resolution. Host operations run outside the runtime and return immutable completion messages to that loop. Cancellation fences those completions. Runtime interruption does not preempt native Go callbacks, so callbacks must be bounded/cooperative or live in a killable worker. After interruption, use an explicit reset/discard policy and never reuse an old pending-job graph under a new attempt.

Exporting values must handle cycles, numeric precision, big integers, special values and hidden native fields according to the schema. A general JSON round-trip is not a complete AST serialization strategy. Persist provider-native field records and source maps with offsets explicitly identified as bytes, UTF-16 or line/column.

Transformation workflow: parse through the chosen source-preserving route; retain its origin metadata; perform a typed operation; record all inspected scope/membership dependencies; print only through a qualified path; capture reprinted regions; validate with the compiler semantic provider; publish conditionally. A native TypeScript implementation still needs a supported integration API. The current detailed API gap remains open rather than being filled with unsupported imports of internal packages.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-025

**Freeze the JS provider package closure** — status: open.

**Entry prerequisites:** [GO-LNG-03](../backlog/lng.md#go-lng-03), [GEX-24](../backlog/go-specific.md#gex-24).

**Implementation work:**

- [ ] Inventory parser, traversal, types, printer and plugin versions plus all runtime assets and host APIs.
- [ ] Produce Node/browser/embedded-runtime manifests with identical dialect fixtures and explicit unsupported features.

**Failure cases to exercise:** Dynamic import left external, Node builtin dependency, plugin version mismatch.

**Acceptance gate:**

- [ ] A successful toy parse cannot qualify an untested Babel plugin or required printer path.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G10 — Babel parser](https://babeljs.io/docs/babel-parser): primary documentation inspected.
- [G11 — Recast](https://github.com/benjamn/recast): primary documentation inspected.
- [G14 — Goja](https://github.com/dop251/goja): primary documentation inspected.
- [G90 — Sobek runtime API](https://pkg.go.dev/github.com/grafana/sobek): primary API documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-026

**Export native AST schemas without loss** — status: open.

**Entry prerequisites:** [GO-LNG-01](../backlog/lng.md#go-lng-01), [GO-LNG-11](../backlog/lng.md#go-lng-11), [GDX-025](../implementation/05-javascript-runtime.md#gdx-025).

**Implementation work:**

- [ ] Generate descriptors/readers for required Babel/plugin fields and preserve unknown negotiated extension fields.
- [ ] Encode cyclic metadata and special scalar values deliberately; keep provider-private pointer identity out of durable objects.

**Failure cases to exercise:** Dropped comments, BigInt conversion, cycles in metadata, plugin-only node types.

**Acceptance gate:**

- [ ] Full-field export/import preserves the accepted native structure and reports unsupported mandatory fields.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G10 — Babel parser](https://babeljs.io/docs/babel-parser): primary documentation inspected.
- [G11 — Recast](https://github.com/benjamn/recast): primary documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-027

**Implement a single-owner JS event loop** — status: open.

**Entry prerequisites:** [GO-ACT-05](../backlog/act.md#go-act-05), [GEX-24](../backlog/go-specific.md#gex-24), [GDX-025](../implementation/05-javascript-runtime.md#gdx-025).

**Implementation work:**

- [ ] Route all runtime value access and promise completion through one owner loop.
- [ ] Queue bounded immutable host results with attempt/runtime generations, and prevent direct resolution from worker goroutines.

**Failure cases to exercise:** Resolve during VM execution, stale host reply, queue saturation, nested callback reentry.

**Acceptance gate:**

- [ ] Concurrent host completions cannot race runtime access or resolve promises for a superseded attempt.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G90 — Sobek runtime API](https://pkg.go.dev/github.com/grafana/sobek): primary API documentation inspected.

**Inherited theoretical basis:** [P15 — Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](https://www.usenix.org/events/nsdi11/tech/full_papers/Ghodsi.pdf), [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-028

**Define embedded-runtime cancellation recovery** — status: open.

**Entry prerequisites:** [GO-OPS-06](../backlog/ops.md#go-ops-06), [GEX-19](../backlog/go-specific.md#gex-19), [GDX-027](../implementation/05-javascript-runtime.md#gdx-027), [GDX-059](../implementation/10-model-tools-schemas.md#gdx-059).

**Implementation work:**

- [ ] Distinguish JavaScript interruption from blocked native host work and record separate settlement states.
- [ ] Discard or explicitly reset interrupted runtimes only after host completions are fenced and their resources settled.

**Failure cases to exercise:** Native callback ignores cancellation, queued promises cleared, interrupt affects next Run call.

**Acceptance gate:**

- [ ] A cancelled runtime cannot carry stale jobs, globals or authority into a new request.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G14 — Goja](https://github.com/dop251/goja): primary documentation inspected.
- [G90 — Sobek runtime API](https://pkg.go.dev/github.com/grafana/sobek): primary API documentation inspected.

**Inherited theoretical basis:** [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-029

**Implement source-preserving JS edit evidence** — status: open.

**Entry prerequisites:** [GO-LNG-09](../backlog/lng.md#go-lng-09), [GO-XFM-04](../backlog/xfm.md#go-xfm-04), [GDX-026](../implementation/05-javascript-runtime.md#gdx-026), [GDX-044](../implementation/08-query-receipt-engine.md#gdx-044).

**Implementation work:**

- [ ] Retain parser/printer origin metadata and describe which ranges may be regenerated by each recipe.
- [ ] Validate renamed/moved bindings against compiler facts and attach correspondence to the combined candidate.

**Failure cases to exercise:** Lost original metadata, import collision, decorator/proposal syntax, stale compiler snapshot.

**Acceptance gate:**

- [ ] A formatting fallback expands the write set instead of claiming unchanged bytes.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G10 — Babel parser](https://babeljs.io/docs/babel-parser): primary documentation inspected.
- [G11 — Recast](https://github.com/benjamn/recast): primary documentation inspected.
- [G13 — TypeScript current upstream](https://github.com/microsoft/TypeScript): primary documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P31 — Finding and Understanding Bugs in C Compilers](https://users.cs.utah.edu/~regehr/papers/pldi11-preprint.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-030

**Choose the TypeScript semantic integration route** — status: open.

**Entry prerequisites:** [GEX-15](../backlog/go-specific.md#gex-15), [GO-LNG-07](../backlog/lng.md#go-lng-07), [GDX-026](../implementation/05-javascript-runtime.md#gdx-026).

**Implementation work:**

- [ ] Inspect a current supported release API/protocol and compare helper export with a maintained fork only where necessary.
- [ ] Record public versus internal dependencies, source acquisition gaps and compatibility tests against the Babel syntax layer.

**Failure cases to exercise:** Archived roadmap used as current evidence, internal import restriction, compiler/schema drift.

**Acceptance gate:**

- [ ] The chosen route exposes required semantic detail without claiming an unverified stable Go embedding API.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G12 — TypeScript native staging repository](https://github.com/microsoft/typescript-go): primary documentation inspected.
- [G13 — TypeScript current upstream](https://github.com/microsoft/TypeScript): primary documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
