# Executable specifications and evidence boundaries

Research basis: P07, P21–P22, and P26–P31 in the [reading ledger](reading-ledger.md). Tasks: [SPC-01](tasks/SPC-01.md), [SPC-02](tasks/SPC-02.md), [SPC-03](tasks/SPC-03.md), [SPC-04](tasks/SPC-04.md), [SPC-05](tasks/SPC-05.md), [SPC-06](tasks/SPC-06.md), [SPC-07](tasks/SPC-07.md).

## Shared state machine

The model state includes authoritative heads and generations, predicate scopes, actor/attempt incarnations, eligibility, grants, prepared and published roots, resource ownership, operations/effects, checkpoint roots, and activation records. Each transition has explicit preconditions, durable writes, notifications, and allowed failures. The [shared invariant catalog](00-shared-contract.md) gives stable names I01–I12.

Publication, revocation, dispatch authorization, retention-root registration, and promotion are distinct atomic actions. Their implementations may require several physical operations; refinement must prove or test that their crash outcomes match the abstract transition. A named atomic action in a Python model does not make a database/filesystem implementation atomic.

## What is executable now

The [specification prototype](spec/README.md) includes a standard-library Python explorer and a declaration-only C contract header. The explorer checks bounded state graphs for:
- competing proposals based on an absent export, with cancellation, revocation, parser changes, and late completion;
- checkpoint pinning against garbage collection;
- preparation/promotion/activation with crashes.

Deliberately faulty variants remove one crucial check in each family. The report records reachable state counts, transition counts, assertions, and shortest counterexamples. This tests whether the model distinguishes the targeted bad outcomes. It does not implement actors, a database, AST providers, microVMs, or external APIs.

## Production deterministic scheduler

Future C components should depend on host ports for time, randomness, storage, network, worker completion, and provider streams. A deterministic backend controls those events; a real backend performs them. Replay uses recorded observations rather than live model calls. Callback ordering, ID allocation, unordered iteration, and hidden clock reads must not escape the test interface.

Small-state exhaustive exploration and larger randomized simulation serve different purposes. Partial-order reduction or symmetry can scale exploration only with justified equivalence rules. Fairness assumptions belong in liveness properties; safety-only exploration cannot demonstrate unbounded progress.

## Required interaction matrix

| Scenario | Critical oracle | Current evidence |
|---|---|---|
| Two empty export queries | At most one stale-base insertion accepted | Bounded protocol model |
| Cancel/revoke versus publication | Respect serialized decision order | Bounded protocol model |
| Parser change during proposal | Old interpretation cannot newly publish | Bounded protocol model |
| GC versus checkpoint creation | Referenced closure remains present | Bounded retention model |
| Crash during activation | Only complete promoted set activates | Bounded activation model |
| Partial-index no-callers | Incomplete cannot become exhaustive false | Specification and future integration fixture |
| Summary trust laundering | No authority promotion through compaction | Specification and future integration fixture |
| Scope capture across edits | Combined binding validation | Specification and future language fixture |
| Queue/worker/storage saturation | Control remains enabled; resources conserved | Specification and future scheduler fixture |
| Durable commit before notification | Retry returns original outcome | Specification; production adapter qualification pending |
| Remote success before timeout | Unknown/reconciled, no blind duplicate | Specification; provider adapter qualification pending |

## Fault and language coverage

The [fault matrix](fault-matrix.md) enumerates physical boundaries and allowed outcomes. Qualify filesystem and database configurations directly rather than assuming all successful writes are durable. Tests must include missing blobs, partial checkpoints, log loss, and a promoted runtime unable to start.

Language tests come from a completeness ledger covering native node fields, trivia, preprocessing, extensions, invalid syntax, generated/embedded regions, and configurations. Defined-behavior compiler fuzzing complements round-trip, mapping, binding, and error fixtures; its subset cannot define full language support.

## Benchmark evidence

Browser operation, footprint, concurrency, build speed, self-contained packaging, isolation, and recovery claims require workload- and profile-bound evidence. Record complete process/worker/microVM cost as well as the core binary, retained history, cold/warm behavior, retries, useful accepted throughput, failures, raw samples, and analysis procedure. Distinguish proposal targets from measurements.

All 299 implementation checkboxes remain open. Research and the small models are tangible design evidence, but they satisfy neither the complete harness implementation nor every acceptance criterion. The implementation sequence is in [integration order](integration-order.md).

