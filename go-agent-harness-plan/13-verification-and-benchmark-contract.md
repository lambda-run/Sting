# Verification and benchmark contract

## Separate kinds of evidence

Documentation review identifies candidates. A source audit checks an exact implementation. Compilation establishes one build profile. Behavioral tests exercise selected cases. Fault tests exercise chosen failures. Model checking explores a stated abstraction and bound. A proof depends on its logic, model and trusted components. Benchmarks measure a workload and environment. None of these substitutes for all the others.

The existing C research model remains available in the combined package. Its prior state counts and mutants are not Go test results. This Go package adds plans and validation of document/task coverage; no Go runtime was compiled or benchmarked here.

## Combined protocol model

State includes head generations, authority epochs, actor frame/inbox/outbox positions, attempts and plan revisions, query receipts/completeness, worker generations, resource owners, pins, effect settlement, checkpoint roots and activation records. Transitions expose the atomicity points in [module contracts](01-modules-and-contracts.md).

External inputs are modeled explicitly: clock advance, random choice, model event, tool reply, connection loss, process death, store failure, human command and provider schema change. Test schedules choose among enabled transitions rather than relying on goroutine timing. Preserve a replayable choice trace and minimized counterexample.

| Interaction | Required allowed outcome |
|---|---|
| Cancel vs publication | Publication precedes cancellation under the defined order, or is rejected; no hidden third outcome |
| Revoke vs queued dispatch | Last-boundary authority check prevents post-revocation dispatch |
| GC vs checkpoint | Root registered before sweep, or checkpoint aborts without claiming completeness |
| Parser upgrade vs rebase | Old schema remains pinned, or correspondence is migrated/revalidated; no guessed selector |
| Durable commit vs activation crash | One selected generation with recoverable prepared state and fenced old dispatch |
| Lost response after effect | Outcome remains unknown until reconciled; no blind retry |
| Cancel one shared query subscriber | Other owners retain the computation; abandoned work cannot install stale results |
| Restore vs historical grant | Historical decision remains inspectable but no live permission is recreated |
| Two absent-name readers | Membership/predicate validation prevents incompatible dual publication |
| Saturation vs emergency stop | Reserved control capacity processes stop and settles/quarantines descendants |

## Go-specific validation layers

Use the race detector on supported native profiles for exercised shared-memory paths. Use fuzzing for decoders, source maps, path resolution and stream parsing. Use a property generator such as rapid for operation sequences and shrinking. Use synctest for its supported fake-time/blocking cases, with a separate explicit schedule engine for protocol exploration [G55/G56]. Native provider sanitizers and ABI tests remain necessary.

Optional Gobra experiments target a small ownership/authority kernel. Behavioral-type analysis informs the wait model, with explicit abstraction and liveness assumptions [G57/G58]. Do not claim these establish correctness of external libraries, provider semantics, Go runtime, FFI or host isolation.

## Language fidelity gates

For each language/provider version, generate a node/field inventory and maintain hand-authored cases for semantic behavior. Test no-op round-trip where promised, localized edits, comments/directives, invalid source, configuration variants, macros, embedded regions and schema upgrades. Full-field transport success is different from correct name resolution or safe transformation; report each independently.

## Benchmark protocol

Freeze workload manifests with source corpus, model/tool trace, fidelity coverage, isolation profile, hardware, OS, toolchains and dependency closure. Measure cold and warm paths separately. Repeat trials and report distributions and outliers. Include unsuccessful operations and contention. The main throughput unit is accepted useful work satisfying its evidence gates.

Measure broker and total-process-tree RSS; GC CPU/pause; native/mapped/guest memory; retained snapshot count/bytes; build/download/installed size; source-to-AST expansion; database writes and history growth; query cache hits with validation cost; parse/edit/rebase/commit latency; cancellation/stop latency; restore time and integrity failures.

Numerical product budgets remain open until baseline evidence exists. Upstream package benchmarks are candidates for hypotheses, not measurements of this harness. Any C-versus-Go comparison must use the same semantic coverage and record differing isolation or deployment properties.

## Completion record

A task closes only with an acceptance record naming task/goal revision, candidate/build, evaluator, fixtures, source/provider versions, observed outcomes, uncertainty and authority. Research notes and package selection alone leave implementation open. The [machine-readable backlog](backlog/tasks.json) deliberately marks all 431 tasks open.
