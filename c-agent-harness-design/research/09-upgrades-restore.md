# Compatible upgrades, bootstrap, and disaster restore

Research basis: P20–P24 and P29 in the [reading ledger](reading-ledger.md). Tasks: [UPG-01](tasks/UPG-01.md), [UPG-02](tasks/UPG-02.md), [UPG-03](tasks/UPG-03.md), [UPG-04](tasks/UPG-04.md), [UPG-05](tasks/UPG-05.md), [UPG-06](tasks/UPG-06.md), [UPG-07](tasks/UPG-07.md).

## Version-set manifest

A runtime version is a compatible set, not one binary hash. Include launcher, runtime, C ABI, frame schema, message protocol, durable encoding, database schema, parser/compiler providers, AST/correspondence schemas, query definitions, transformation recipes, evaluator, governing policy bindings, and host profile. Each component declares read/write capabilities, required features, supported migration edges, and coexistence constraints.

Compatibility is directional and operation-specific. Reading old evidence is different from writing old-format state. A parser upgrade that changes node identities cannot be treated as a cache refresh when pending edits still target those nodes. Policy/evaluator changes require authority checks independent of code deployment.

## Activation protocol

| Phase | Durable requirement | Crash outcome |
|---|---|---|
| Prepare | Candidate manifest and object closure retained | Active set remains old; orphan preparation may expire |
| Checkpoint | Consistent state root and retention barrier | Incomplete checkpoint is not selectable |
| Migrate | New state root plus conversion identity and evidence | Old root retained; partial output unreferenced |
| Trial | Isolated candidate with effects disabled | Trial failure cannot mutate active authority |
| Promote | Atomic activation record names compatible set and state | Boot selects the promoted complete set |
| Switch | Launcher starts selected runtime and fences old generation | Restart repeats selection, not side effects |
| Retire | Retention/rollback policy authorizes collection | Last required recovery set remains protected |

The bootstrap-readable activation record must be recoverable without the main runtime successfully starting. Cross-store ordering ensures referenced artifacts are durable before promotion becomes selectable. Storage adapters must qualify their flush and recovery behavior; the protocol cannot rely on generic rename folklore.

Rollback is conditional. After new-only writes, the old runtime may not understand current state. Retain an old-compatible checkpoint and either discard explicitly scoped new work, apply a qualified reverse migration, or refuse rollback. Do not promise to preserve all new work under every downgrade.

## Coexistence and frames

Default to safe-point checkpoint/restart for incompatible upgrades. Old actors may finish read-only work on pinned snapshots; old writers and messages are fenced. Frames contain tagged continuations and durable references, not stack memory or function pointers. Migration records preserve source bytes, converter digest, output root, lineage mapping, and validation.

In-flight external calls retain operation IDs and settlement ownership through upgrade. A new runtime cannot simply rerun them. Historical decoders are retained under policy, with explicit unavailable/unsafe-to-execute status if later security decisions prevent their use.

## Independent restore path

The minimal launcher/restore utility has its own bounded format, integrity policy, fallback artifact, and recovery adapter. It can inspect activation records, verify closures, select a compatible runtime/checkpoint, and start a restricted trial without relying on the broken main database adapter. Launcher upgrades require a separate fallback slot or recovery image.

A backup captures a consistent authoritative frontier and the complete transitive closure: metadata checkpoint and required logs, immutable objects, operation/dedup records, selected history and evidence, nonreconstructible Git objects/refs, schemas/decoders, migration code, runtime/launcher artifacts, and configuration. Key recovery is separately authorized; secrets should not be casually bundled into model-readable archives.

Transfer to another failure domain, verify actual availability and digests there, then mark backup complete. A root digest without its blocks is not restorable. A local history store cannot recover from loss of that same store.

## Clean-host drill

Restore with effects disabled. Verify closure, recover metadata, select compatible readers, rebuild disposable indexes, and inspect task/history state. Reconcile current authority from a current source or require fresh grants; an old backup must not resurrect revoked permissions. Pending remote outcomes need correlation-based reconciliation.

Measure recovery time and the captured-to-failure loss interval. Record unavailable external facts and artifacts. The goal is a precise survivability contract under named failure assumptions, not a claim that any self-modifying system can be made literally impossible to break.

