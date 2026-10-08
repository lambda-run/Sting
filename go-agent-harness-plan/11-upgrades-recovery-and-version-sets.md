# Compatible upgrades, rollback and independent restore

## Version-set manifest

An executable version is insufficient. Record runtime binary and toolchain; frame schemas; message protocol; object encoding; AST/provider schemas; query rule set; database schema/engine; evaluator policy; renderer/tokenizer; host adapters; migration programs; and bootstrap compatibility. For each relationship declare read/write compatibility and allowed coexistence.

Use immutable release manifests with hashes and provenance. Optional TUF metadata [G60] authenticates release distribution; it does not decide whether a particular state migration or self-authored candidate is acceptable. Keep those decisions as harness evidence with independent authority.

## Activation protocol

1. Build an isolated candidate from an exact revision and dependency closure.
2. Run acceptance and compatibility checks under evaluator authority.
3. Quiesce selected actors at explicit safe points; stop new dispatch in the transferring generation.
4. Persist frames, inbox/outbox cursors, pins, unsettled effects and a checkpoint closure.
5. Prepare migrated state without destroying the previous compatible state.
6. Commit the activation generation in the independent supervisor record.
7. Start/activate the new runtime, fence old dispatch and reconcile pending operations.
8. Confirm health and acceptance window, or activate the retained fallback with a new generation.

A crash after durable commit but before activation is a recoverable prepared state. A crash after activation but before acknowledgement must not cause two generations to dispatch. Fencing must reach the host/effect broker; merely stopping the old Go goroutine is inadequate.

## Migration

Migrations are versioned functions with declared input/output schemas, resource budget and verification. Keep old decoders or compatible restore tools for retained history. Schema migration does not rewrite the meaning of past evidence. Recomputed indexes use new provider/query versions and coexist with old artifacts while references remain.

Use expand/migrate/contract phases where mixed readers are needed. A rollback cannot open a database whose physical format has become incompatible; preserve a compatible checkpoint or provide a tested reverse/forward recovery route. Do not assume a database file copied at an arbitrary moment is a consistent backup.

## Why process replacement

The Go plugin route [G59] is rejected as the default upgrade mechanism. The design uses executable replacement and explicit frame migration, which also permits C/Go implementation transitions across the shared contract. A candidate may change the core, but it cannot erase the independent recovery path or certify its own compatibility.

## Backup closure

Back up authoritative objects and source chunks, publication/activation records, actor frames, inbox/outbox state, unsettled effect records, retained provider schemas, migration/decoder tools, configuration manifests, evaluator evidence and required release binaries. Include secrets only through a separately designed encrypted recovery process; never put live credentials into ordinary content-addressed history.

Record which disposable caches can be rebuilt and what toolchain/provider closure that rebuild needs. A backup manifest hashes every required object and names its root. Verify completeness before retention deletes its predecessor. A local revision store and a backup on the same failed disk are not an independent disaster-restore path.

## Clean-host restoration

The repair tool must list and validate backup contents without starting the harness or opening its newest database schema. Restore onto a clean host, verify signatures/hashes, reconstruct authoritative state, select a compatible runtime and enter restricted recovery mode. Reauthenticate operators and reacquire grants. Reconcile ambiguous external operations before permitting retries.

The emergency channel can stop generations, inspect activation records and select fallback while the broker is broken. Supervisor upgrades are staged separately and retain an older usable bootstrap. Storage loss, host compromise and loss of backup keys remain explicit guarantee limits.

Acceptance drills: malformed frame migration; unsupported provider schema; crash at each activation step; old worker returning after handoff; rollback after database format change; incomplete backup; missing decoder; clean-host restore with revoked historical grants. Retain the exact failure trace and expected allowed state.

## Deeper implementation work

The [revision-2 dossier](implementation/13-build-git-upgrades.md) specifies API-level integration, state transitions, failure fixtures and additional open tasks for this area. Its current source observations qualify the proposed adapter; they do not constitute implemented behavior.
