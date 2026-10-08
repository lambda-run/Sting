# Self Modification Activation and Recovery

Status: required capability with a proposed activation protocol. The exact commit point, health policy and compatible version-set schema remain explicit design tasks.

## Self inspection

Expose the executing artifact and source snapshot, component contracts, actor schemas, active capabilities, task/plan revisions, context manifests, traces, pending effects and current candidates. Inspection is revision-bound. “The harness source” must not ambiguously mean the latest source head when an older binary is running.

An improvement proposal starts from an observed failure or measured opportunity, states intended behavior, names affected components and records assumptions. Preserve failed experiments as useful evidence rather than overwriting them with the successful successor.

## Experiment loop

1. Create an independently identified candidate from a known base.
2. Delegate bounded investigations or implementations to isolated attempts.
3. Build under a recorded input manifest.
4. Validate against fixed governing criteria, development fixtures and held-out checks where appropriate.
5. Compare correctness, resources, latency, cost and stability with retained baselines.
6. Propose staged activation or reject with evidence.
7. Observe the trial, promote or roll back, and record the final decision.

Candidate authors cannot weaken the criteria governing their own evaluation. Proposed evaluator changes follow a separate authorized process. This applies equally to tests, task acceptance criteria, benchmark definitions and promotion policies.

## Compatible version sets

An activation manifest may need runtime binary, host ABI, actor-frame schemas, message protocol, database schema, AST/query schemas, context policy and evaluator versions. Define valid combinations and migration paths. A binary version number alone does not prove the stored state remains interpretable.

Support coexistence where justified: an old actor may finish on retained code while new actors start on a successor. Define fences, resource ownership, message compatibility and retention. Otherwise require a safe point, checkpoint and explicit migration. Never reinterpret a serialized frame as a new C struct solely because its byte count matches.

## Proposed activation states

Prepared, validated, checkpointed, trial-started, health-confirmed, promoted, rejected and restored are candidate states. The final protocol must specify durable transitions, authoritative publication and crash handling for every boundary.

A possible flow prepares artifacts and migration output without overwriting originals; records the trial intent; starts the candidate under an independent supervisor; validates health and workload-specific criteria; then commits selection of the new active version. If the candidate fails, the supervisor fences it, restores the retained state/version and reconciles effects.

This ordering is a proposal requiring fault injection. Define what happens if the host crashes before or after each durable write and external launch/stop action. Boot recovery must be idempotent.

## State migration

Record migration input/output identities, tool revision, assumptions and compatibility checks. Preserve the original state until the rollback contract allows collection. Distinguish reversible migration, forward-only conversion and restoration from an older checkpoint with a declared loss window.

Migrate semantic identities and indexes as well as serialized bytes. A provider/schema upgrade can change bindings or query meaning without changing source. Retained history needs its original decoder or an explicitly validated conversion and lineage map.

## External effects

Rollback restores selected local versions; it does not undo remote side effects already performed. Before replay, inspect the effect journal and reconcile uncertain operations. Prefer idempotent external interfaces where available; otherwise expose uncertainty and use authorized compensation or operator decisions.

A candidate that issued an action and crashed before recording the response must not cause the restored runtime to blindly issue the same action again. The recovery demo must include such ambiguity, not only a crash before any effect.

## Supervisor and bootstrap

Keep a minimal launcher or recovery entry point usable when the main runtime, language workers or database integration is broken. Specify its dependencies, trusted configuration, integrity checks and access to recovery artifacts. The supervisor's source can be modified, but installing its successor needs an independent fallback path.

Test failure to start, crashes, hangs, OOM, incompatible frames, disk-full events, interrupted migration and interrupted promotion. Health checks must reflect useful operation, not merely process existence.

## Backup and disaster restore

Retained local history and VM snapshots do not replace independent backups. Define the closure of database state, artifacts, Git objects, schemas, launcher binaries and configuration needed to recover. Test restoration on a clean host and re-establish current authorization without reviving revoked credentials.

Document the failure domain, recovery time and data-loss objectives only after measurements. Preserve a manual recovery path for failures outside automated guarantees.

Related: [storage](06-storage-turso-and-git.md), [security](16-security-and-isolation.md), [validation](21-validation-benchmarks-and-demos.md), [activation example](26-protocol-examples-and-failure-cases.md).
