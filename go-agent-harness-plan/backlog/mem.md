# Go ownership and physical representation

7 Go counterparts; all implementation work remains open.

## Workstream contract

Translate the C ownership obligations instead of deleting them. Go GC handles reachable Go memory, while aliasing, foreign allocations, resource handles and durable pins need explicit contracts. Logical field granularity is preserved through packed blocks and selectors. Unsafe optimizations require evidence and do not define the durable format.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-MEM-01

**Specify ownership by API and object class.**

Status: **open**. Route: GC-aware compact storage; explicit leases and native lifetimes.

C trace: `MEM-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Document copied, borrowed, transferred, shared and durable values, callback context and yield restrictions. **Acceptance evidence:** Every asynchronous interface has an explicit lifetime and cleanup contract.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Publish an ownership table for values, slices/maps, borrowed views, pooled buffers and closers.
- [ ] Keep immutable backing storage private and copy at untrusted boundaries.

Acceptance evidence to produce:

- [ ] A caller cannot mutate published state through a retained slice alias.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MEM-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G20](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P17, P18, P22 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [MEM-01](../../c-agent-harness-design/research/tasks/MEM-01.md).

## GO-MEM-02

**Implement generation-checked handles.**

Status: **open**. Route: GC-aware compact storage; explicit leases and native lifetimes.

C trace: `MEM-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Separate ephemeral handles from durable references; define slot reuse, wraparound and stale access errors. **Acceptance evidence:** Late callbacks cannot target a new object in a recycled slot.

Prerequisites: `GO-MEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Use generation-checked handles containing owner, snapshot and local index.
- [ ] Invalidate worker/view handles on Close, restart and schema replacement.

Acceptance evidence to produce:

- [ ] Reusing an index cannot make a stale handle refer to a new object.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MEM-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G20](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P18, P21 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [MEM-02](../../c-agent-harness-design/research/tasks/MEM-02.md).

## GO-MEM-03

**Prototype compact source and tree storage.**

Status: **open**. Route: GC-aware compact storage; explicit leases and native lifetimes.

C trace: `MEM-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Compare arenas, chunks, packed nodes, interning and copy-on-write while preserving all required fields. **Acceptance evidence:** Measure allocation overhead, locality, retained bytes and source-to-tree expansion on complete fixtures.

Prerequisites: `GO-MEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Compare packed node arrays, source chunks, interning and copy-on-write block trees.
- [ ] Measure pointer scanning, allocation count, small-slice retention and history amplification.

Acceptance evidence to produce:

- [ ] Complete schema fields remain addressable while physical overhead is measured honestly.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MEM-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G20](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P19, P20 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [MEM-03](../../c-agent-harness-design/research/tasks/MEM-03.md).

## GO-MEM-04

**Select concurrency and reclamation mechanisms.**

Status: **open**. Route: GC-aware compact storage; explicit leases and native lifetimes.

C trace: `MEM-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Choose ownership/thread publication and reference/epoch mechanisms per class with a coherent lifetime argument. **Acceptance evidence:** Cancellation/completion and reader/collector races pass stress and relevant sanitizer fixtures.

Prerequisites: `GO-MEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Start with simple lock/ownership rules and GC-managed immutable blocks.
- [ ] Audit any pool, unsafe layout, mmap or native reclamation scheme against lease lifetimes.

Acceptance evidence to produce:

- [ ] Optimization cannot return a buffer to reuse while an async reader still owns it.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MEM-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G20](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P17, P18 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [MEM-04](../../c-agent-harness-design/research/tasks/MEM-04.md).

## GO-MEM-05

**Implement pin and retention accounting.**

Status: **open**. Route: GC-aware compact storage; explicit leases and native lifetimes.

C trace: `MEM-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Charge shared snapshots, candidate roots, messages and provider results to explicit budgets. **Acceptance evidence:** A small retained handle cannot hide unbounded arena or history retention.

Prerequisites: `GO-MEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Charge every snapshot/export/query/worker pin to an owner and retention reason.
- [ ] Make release durable and reclaim fenced leases after crashes.

Acceptance evidence to produce:

- [ ] A forgotten Go reference cannot silently preserve unlimited durable history.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MEM-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G20](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P16, P19, P20 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [MEM-05](../../c-agent-harness-design/research/tasks/MEM-05.md).

## GO-MEM-06

**Define portable durable encoding.**

Status: **open**. Route: GC-aware compact storage; explicit leases and native lifetimes.

C trace: `MEM-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Encode values, versions and references without raw pointers, padding or platform assumptions. **Acceptance evidence:** Supported native/browser checkpoints decode consistently and reject incompatible schemas.

Prerequisites: `GO-MEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Encode portable object blocks with explicit widths, tags and bounds.
- [ ] Keep Go struct layout, pointers and compiler padding out of persistent data.

Acceptance evidence to produce:

- [ ] C/Go/browser readers agree on golden objects across architectures.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MEM-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G20](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P20, P23, P24 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [MEM-06](../../c-agent-harness-design/research/tasks/MEM-06.md).

## GO-MEM-07

**Validate memory failure behavior.**

Status: **open**. Route: GC-aware compact storage; explicit leases and native lifetimes.

C trace: `MEM-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Exercise OOM, malformed lengths, cleanup failure, worker death and leak detection. **Acceptance evidence:** Failure preserves the configured recovery path and produces complete resource accounting.

Prerequisites: `GO-MEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Test allocation pressure, native OOM, worker death, pool misuse and decoder size attacks.
- [ ] Reserve recovery capacity and kill isolated unresponsive workers when needed.

Acceptance evidence to produce:

- [ ] The system does not claim recover can handle every fatal runtime/native memory failure.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MEM-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G20](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P18, P22, P29 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [MEM-07](../../c-agent-harness-design/research/tasks/MEM-07.md).

