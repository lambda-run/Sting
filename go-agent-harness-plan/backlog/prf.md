# Footprint, builds and useful throughput

10 Go counterparts; all implementation work remains open.

## Workstream contract

Measure the same complete workload across C and Go profiles. Count native libraries, provider processes, browser runtime requirements, toolchains, caches and history. Separate model/network limits from scheduler/storage costs. Report distributions, saturation points, correctness failures and warm/cold conditions; throughput counts accepted useful work rather than speculative messages.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-PRF-01

**Define the benchmark protocol.**

Status: **open**. Route: Reproducible profile benchmarks; no fabricated targets.

C trace: `PRF-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Record hardware, OS, compiler flags, versions, warm/cold state, workload, repetitions, uncertainty, and failure counts.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Freeze hardware, OS, versions, corpora, traces, warmup and statistical procedure.
- [ ] Record full capability/fidelity profile with each result.

Acceptance evidence to produce:

- [ ] Comparisons cannot hide a reduced analysis scope or different model workload.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PRF-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P15, P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-PRF-02

**Measure execution artifact size.**

Status: **open**. Route: Reproducible profile benchmarks; no fabricated targets.

C trace: `PRF-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Report native and Wasm sizes, stripped/unstripped and compressed/uncompressed where relevant, plus total installed runtime and optional compiler tooling. Account for the linked Turso engine and broker process separately from actor frames and compiler workers; measure native and browser distributions independently.

Prerequisites: `GO-PRF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Measure stripped/debug executables, compressed downloads and installed dependency closure.
- [ ] Include native payloads, UI assets, worker runtimes, compilers and VM images separately.

Acceptance evidence to produce:

- [ ] A one-binary claim names exactly which runtime dependencies remain external.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PRF-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P15, P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-PRF-03

**Measure memory by workload state.**

Status: **open**. Route: Reproducible profile benchmarks; no fabricated targets.

C trace: `PRF-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Report idle, waiting, active, peak, and incremental actor costs, including context/mailboxes; distinguish RSS/PSS, browser attribution limits, guest memory, and VMM overhead.

Prerequisites: `GO-PRF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Measure idle, runnable, waiting and saturated actor states with Go/native/worker memory accounting.
- [ ] Track GC CPU/pause, stacks, heap retention, mapped pages and snapshot pins.

Acceptance evidence to produce:

- [ ] Memory numbers include high-water RSS and retained history-related working sets.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PRF-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P15, P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-PRF-04

**Measure disk and version-history growth.**

Status: **open**. Route: Reproducible profile benchmarks; no fabricated targets.

C trace: `PRF-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Separate logical file sizes from physical allocation, shared blobs, private writes, snapshots, caches, and garbage-collection effects.

Prerequisites: `GO-PRF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Measure source/AST expansion, index size, write amplification and retained revision growth.
- [ ] Run edit/delete/GC/checkpoint workloads with identical retention policy.

Acceptance evidence to produce:

- [ ] Compact logical granularity preserves all fields while reporting physical overhead honestly.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PRF-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P15, P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-PRF-05

**Measure build and startup latency.**

Status: **open**. Route: Reproducible profile benchmarks; no fabricated targets.

C trace: `PRF-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Report cold clean build, incremental edit/rebuild, packaging, compiler-service startup, native/Wasm startup, and VM boot/restore separately.

Prerequisites: `GO-PRF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Separate cold dependency acquisition, cold build, warm edit build, link, startup and activation.
- [ ] Include provider regeneration and native linking where required.

Acceptance evidence to produce:

- [ ] Fast rebuild results cannot silently rely on an unreported prepopulated cache.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PRF-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P15, P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-PRF-06

**Measure concurrency and useful throughput.**

Status: **open**. Route: Reproducible profile benchmarks; no fabricated targets.

C trace: `PRF-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Sweep actor counts and work mixes; report completed tasks/sec, p50/p95/p99 latency, CPU use, memory, fairness, and saturation under backpressure.

Prerequisites: `GO-PRF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Measure accepted actor turns and semantic publications under varied contention and mailbox pressure.
- [ ] Include fairness and p95/p99 latency, not only peak messages per second.

Acceptance evidence to produce:

- [ ] Throughput excludes rejected speculation and records starvation/timeout rates.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PRF-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P15, P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-PRF-07

**Separate runtime from model limits.**

Status: **open**. Route: Reproducible profile benchmarks; no fabricated targets.

C trace: `PRF-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use controlled responses for harness overhead and live models for end-to-end results; report provider limits, tokens, failures, and cost.

Prerequisites: `GO-PRF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Use deterministic fake model/tool traces to isolate runtime costs, then real-provider profiles separately.
- [ ] Report rate limits, retries and spend independently of scheduler capacity.

Acceptance evidence to produce:

- [ ] A provider bottleneck cannot be attributed to Go or C runtime overhead.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PRF-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P15, P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-PRF-08

**Measure edit and self-upgrade costs.**

Status: **open**. Route: Reproducible profile benchmarks; no fabricated targets.

C trace: `PRF-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Track semantic query latency, impact-analysis breadth, conflict/retry rate, merged validation time, activation pause, recovery time, and lost work.

Prerequisites: `GO-PRF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Measure parse/rebase/validate/commit/checkpoint/migrate/activate phases separately.
- [ ] Include failed candidates and rollback cost in self-upgrade workloads.

Acceptance evidence to produce:

- [ ] Improvement claims account for the complete accepted update path.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PRF-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P15, P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-PRF-09

**Compare backend and baseline configurations.**

Status: **open**. Route: Reproducible profile benchmarks; no fabricated targets.

C trace: `PRF-09`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use equivalent tasks and resource accounting for native, browser, container, microVM, and the pinned DeepSeek baseline where comparable.

Prerequisites: `GO-PRF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Compare custom actors versus frameworks and native/container/VM/browser profiles under the same contracts.
- [ ] Keep isolation level and deployment closure visible in result tables.

Acceptance evidence to produce:

- [ ] A faster but weaker backend is identified as a different profile.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PRF-09`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P15, P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-PRF-10

**Set regression budgets from evidence.**

Status: **open**. Route: Reproducible profile benchmarks; no fabricated targets.

C trace: `PRF-10`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Publish raw results and repeatable commands; gate material regressions without inventing universal performance guarantees. Optimize allocation, sharing, serialization, caching, and scheduling while preserving the complete representation and operation semantics. Measure the complete tooling profile; removing required capabilities is not a performance optimization.

Prerequisites: `GO-PRF-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Set regression budgets from measured baselines with uncertainty and review triggers.
- [ ] Store benchmark evidence against exact candidate and evaluator revisions.

Acceptance evidence to produce:

- [ ] No task is marked performance-complete using an estimated or borrowed upstream number.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-PRF-10`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G04](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G51](../research/package-catalog.md), [G53](../research/package-catalog.md).
Inherited theory: P15, P16, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

