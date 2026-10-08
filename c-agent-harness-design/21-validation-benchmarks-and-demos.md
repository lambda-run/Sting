# Validation Benchmarks and Demonstrations

Status: evidence plan. No benchmark results, numerical thresholds or implementation passes are asserted in this documentation set.

## Correctness invariants

An accepted mutation has current authority and valid dependencies at the commit boundary. A task completion references exact criteria and evidence. An actor completion matches a live operation and incarnation. A published snapshot does not depend on reclaimed data. A candidate cannot change its own evaluator policy. Restoration does not revive revoked capabilities. Source-preserving operations preserve promised bytes and structure.

Write these as executable protocol assertions where possible. Define the linearization point for each authoritative transition and the allowed outcomes of competing events. Test combinations of components, not only individual module APIs.

## Validation layers

| Layer | Important cases |
| --- | --- |
| C and wire boundaries | Ownership, checked lengths, malformed data, cancellation and stale handles |
| Language representation | Every selected node/field/extension, source round trips and provider differentials |
| Semantic transformations | Binding, scope, macros, layout, ownership, documentation and combined edits |
| Query engine | Negative reads, dynamic dependencies, partial indexes, cycles and cache invalidation |
| Actor protocol | Duplicates, reorderings, late replies, bounded queues, fairness and supervision |
| Persistence | Commit crashes, fsync behavior, corruption, disk full, roots and collection races |
| Activation | Hangs, OOM, interrupted migration, fences, trial failures and boot reconciliation |
| Security | Actual bypass attempts against configured authority and sandbox boundaries |
| Product workflow | Useful tasks, human steering, documentation gates and exact completion evidence |

## Systematic scheduling and fault injection

Build a controlled scheduler and host backend that can pause at publication, message receipt, effect dispatch, checkpoint, collection and activation boundaries. Enumerate small interleavings or use a suitable state-machine exploration approach for the core protocols. Keep model size and abstractions explicit; passing a bounded model is evidence for that model, not proof of arbitrary implementation behavior.

Inject crashes before and after each durable transition. Verify that recovery reaches an allowed state without duplicating effects or rewriting history. Test cancellation during publication, garbage collection during checkpoint creation, schema changes during reconciliation and stale context after goal amendment.

## Language completeness tests

Build an inventory-derived fixture set rather than a few attractive examples. Cover every selected field and operation, invalid source, comments/trivia, extension modules, configuration variants, mixed languages, generated code and provider failure. Differential tests compare pinned reference behavior and record intentional differences.

Unknown or incomplete semantics must be visible in results. Do not let a passing syntax fixture satisfy a semantic rename, behavior or cross-language compatibility requirement.

## Benchmark protocol

Record hardware, OS, browser, compiler, provider versions, flags, workload, cache state, repetitions, uncertainty and failures. Keep raw results and runnable commands. Choose numerical budgets only after a baseline, then gate material regressions against comparable configurations.

Measure native/Wasm artifact size, complete installed tooling, idle/waiting/active/peak memory, per-actor increments, logical/physical disk, history growth, clean/incremental builds, startup, query latency, candidate validation, activation pause, recovery time and lost work. Include database, parser, context, VMM/guest and bridge costs where present.

For concurrency, sweep actor count and workload mix and report useful completed tasks per second, p50/p95/p99 latency, fairness, failure rate, CPU, memory and saturation behavior. Use controlled model responses to isolate harness overhead and live models to measure end-to-end behavior and cost.

## Comparison fairness

Pin the DeepSeek/Cordis baseline, exact configuration, model, resources and task. Reproduce the user's reported failure only when its details are available; otherwise label a representative scenario separately. Distinguish an implementation defect, a configuration choice and an architectural limitation.

Compare equivalent execution profiles. A small core with remote analysis must not be presented as directly smaller than a complete local installation without reporting the offloaded cost and capability difference.

## Required demonstrations

1. Browser worker executes a useful agent task with a real tool call and inspectable revisions.
2. Complete deployment footprint and clean/incremental build times are measured on a documented compatible host.
3. High concurrency produces completed work under bounded queues and visible backpressure.
4. Parallel agents make contract-related edits, receive a conflict, reconcile and validate the combined result; duplicates and stale replies do not duplicate commits.
5. A bad self-modification crashes or hangs, an independent supervisor restores the retained version, and a later candidate repairs the problem.
6. A raw write to a managed contract is denied, an authorized typed operation succeeds, changed task criteria reject an old completion, and documentation obligations block an incomplete update.
7. The extended protocol fixtures cover negative reads, context compaction provenance, operator cancellation races and clean-host disaster restore.

Early demos prove their demonstrated slice. The final completeness ledger, platform matrix and failure model remain the authority for broader claims.

Related: [protocol examples](26-protocol-examples-and-failure-cases.md), [roadmap](22-implementation-roadmap.md), [additional backlog](27-additional-implementation-backlog.md).
