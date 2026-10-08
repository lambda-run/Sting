# Implementation order and decision gates

This is a dependency-oriented order, not a calendar estimate. Work within a wave can proceed concurrently when its contracts are agreed. Parallel implementers use separate candidate snapshots and the same receipt/publication rules; they do not share mutable working files as a conflict protocol.

## Wave 0: reproducible contract baseline

Entry: preserved C requirements and this Go mapping. Complete FND/REF identification tasks, BLD module/import boundaries, REV/IDN schemas and SPC invariant definitions. Qualify exact package versions instead of treating catalog observations as pins. Resolve accessible Niwa and exact DeepSeek/Small Machines identities without blocking unrelated core work.

Exit artifacts: requirement traceability; source/license inventory; canonical object/message schema; platform profiles; minimum threat model; atomicity map; deterministic fixture format. Key Go tasks: GEX-01 through GEX-08 and GO-SPC-01.

## Wave 1: durable local kernel

Implement identities, immutable blocks, a qualified storage adapter, conditional publication, durable pins, explicit actor frames, inbox/outbox and authority generations. Use fake host effects and a simple scheduler first. Design recovery manifests and an independent repair reader at the same time so durability does not become an afterthought.

Exit: crash-safe acknowledged commits under the stated model; restart of an actor waiting on an operation; duplicate logical message suppression; old-generation rejection; GC/checkpoint race handled. Primary workstreams: REV, STA, TDB, ACT, MSG, MEM, HUM, RCV. The gate is a connected protocol, not isolated package demos.

## Wave 2: tracked reads and constrained editing

Implement the query result algebra, dynamic/negative receipts, managed object operations and workspace projections. Add Markdown fidelity qualification and Go syntax/types/source mapping. Build one rename/move recipe plus documentation maintenance. Keep native provider workers isolated and versioned from the first integration.

Exit: two agents reading an absent declaration cannot both publish incompatible creations; combined-candidate validation catches scope capture; selected protected classes have no bypassing raw-file write route. Workstreams: OBJ, MD, LNG, CMP, QRY, IDN, XFM, TXN, VFS, CTR. Go tasks: GEX-09–GEX-16 and selected GEX-17–GEX-24.

## Wave 3: complete operation and planning loop

Add one official model adapter, validated streams, tool broker, bounded process/PTY sessions, context manifests, compaction obligations and executable plan semantics. Integrate stop/amend/revoke with publication and dispatch. Expand global admission to every adapter, including database connections and compiler workers.

Exit: exact request reconstruction where retained; incomplete arguments never execute; late tool result cannot advance a cancelled plan; uncertain external outcomes remain pending reconciliation; documentation/evidence gates govern goal completion. Workstreams: HST, OPS, CTX, PLN, LIV, SEC and OBS.

## Wave 4: rich language and browser parity

Add the actual Babel/Recast reference provider, C/Clang, Rust and Python rich routes. For each, complete field inventory, semantic coverage and source correspondence. Implement browser-local Go worker and persistence bridges, with explicit local/remote provider distinctions. Qualify optional embedded JS and TinyGo profiles only against complete required fixtures.

Exit: language acceptance matrix reports supported, incomplete and unsupported capabilities per provider/profile; no generic-outline substitution. Browser reload and storage-failure fixtures pass within the stated durability model. Workstreams: LNG/CMP/MD expansion, WEB, GEX-17–GEX-24 and GEX-33–GEX-40.

## Wave 5: isolation, self-update and disaster restore

Qualify Firecracker and Podman under identical workload semantics, with gVisor/Wasm alternatives as explicit experiments. Complete version-set migration, staged executable activation, independent emergency control, backup closure and clean-host restoration. Add self-modification only through these established proposal/evaluator/activation boundaries.

Exit: faulty candidate rejected or rolled back; old process fenced; restore works without the damaged broker/database; historical grants remain non-live; partial sandbox startup cleans up. Workstreams: VM, RCV, EVO, UPG, SEC, REL. Go tasks: GEX-41–GEX-45.

## Wave 6: evidence-backed language decision and demos

Run full fidelity, memory, disk, cold/warm build, throughput, contention, cancellation and restore benchmarks. Tune only measured bottlenecks. Compare custom actors/frameworks, storage profiles, FFI/workers and C/Go kernels using compatible workloads. Set regression budgets and package supported profiles.

Exit: PRF/VAL/DEM evidence records support precise claims; unresolved gaps remain visible. GEX-46–GEX-48 close only with current evidence. A successful demo is not permission to erase uncompleted language or security tasks.

## Parallel work boundaries

Good independent lanes after Wave 0: canonical storage/codec; actor/admission model; Markdown fidelity; Go provider; rich external-provider schema; host operations; browser bridge; supervisor/restore. Their integration gates are shared message/object schemas, ownership contracts, receipt semantics and failure traces. Changes to those contracts create a new revision and invalidate affected work explicitly.

Minimum task prerequisites are recorded per todo in [tasks.json](backlog/tasks.json). This wave plan adds cross-workstream acceptance dependencies; the minimal per-task graph is not a claim that each task can ship after only its listed entry prerequisites.
