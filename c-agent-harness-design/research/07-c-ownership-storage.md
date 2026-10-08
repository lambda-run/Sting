# C ownership and compact physical storage

Research basis: P16–P20, P22–P24, and P29 in the [reading ledger](reading-ledger.md). Tasks: [MEM-01](tasks/MEM-01.md), [MEM-02](tasks/MEM-02.md), [MEM-03](tasks/MEM-03.md), [MEM-04](tasks/MEM-04.md), [MEM-05](tasks/MEM-05.md), [MEM-06](tasks/MEM-06.md), [MEM-07](tasks/MEM-07.md).

## Ownership classes

| Class | Mutation and lifetime | Cross-async rule |
|---|---|---|
| Actor-local arena | One executor owns mutation | No borrowed pointer escapes |
| Borrowed snapshot view | Valid under retained snapshot and borrow scope | Ends before yield/callback return |
| Retained immutable snapshot | Explicit synchronized retain/release | Pass owned retain or durable Ref |
| Transferred buffer | Exactly one owner after acceptance | Failure-before-accept leaves ownership with caller |
| Message payload | Copied small value or retained immutable object | No untracked raw pointer |
| Worker result | Worker incarnation plus transfer receipt | Validate/decode before authoritative attachment |
| Durable object | Canonical encoding and stable references | No pointers, stack frames, or native padding |

The proposed [C interface sketch](spec/contracts.h) illustrates these distinctions but has no production implementation. Borrow guards and retained references must be enforced by review, runtime checks, and appropriate tests; ordinary C cannot make every misuse impossible by naming types.

## Handle safety

A process-local handle contains slot, generation, and kind. Lookup checks bounds, type, generation, ownership, and liveness while acquiring a retain under the same synchronization that protects destruction. A late callback also carries runtime/actor/worker incarnation and attempt identity. Generation wrap retires the slot or fails; it never silently aliases an old handle.

This protects API-level stale references. It is not a general C memory-safety theorem: unchecked pointer arithmetic, spatial errors, metadata corruption, data races, and foreign libraries remain risks requiring separate controls.

## Physical representation

Keep the full logical model while packing storage. Source text is chunked exact bytes. Token/trivia records and native AST fields can use arena offsets and packed arrays. Child sequences use persistent vector/tree structures where measurements justify them. Schema metadata resolves logical field paths into physical chunks; each field need not be a malloc allocation or SQL row.

Immutable chunk references form an acyclic physical ownership graph where practical. Semantic cycles are ID edges in indexed relations, not refcount cycles of C objects. Mutable heads, decisions, grants, and operation outcomes reside in the authoritative database. Large immutable provider payloads and artifacts live in a durable object store. Search indexes, decoded views, and query caches are disposable only when their full rebuild inputs survive.

A one-field edit writes changed chunks and parent paths, not the entire project. Chunk sizing is empirical: tiny chunks increase indexes and I/O; large chunks amplify writes and pin retention. Preserve raw native payloads and uncommon language fields in every comparison.

## Reclamation and retention

Start with owner-thread mutation, short locks for registries, and retained immutable snapshots. Hazard pointers or epochs are optional optimizations requiring a class-specific proof of reader publication, memory order, stalled-reader behavior, and retired-memory bounds. Never bolt them onto an existing unsynchronized raw-pointer API.

Pins record owners and charge transitive retained bytes. Shared-cost accounting distinguishes physical unique bytes from attributed cost. Durable root registration and GC coordinate through a retention barrier; a checkpoint must pin its closure before copying. Process death releases ephemeral ownership while leaving durable roots for restart reconciliation.

## Encoding and failure

Canonical durable encoding distinguishes absent/null/empty, uses explicit integer widths and byte order, validates lengths before allocation, and separates source bytes from metadata text normalization. Actor continuations are tagged frames. Decoder version requirements are part of upgrades and backup closure.

Allocation failure has a terminal operation result and one cleanup owner. Reserve compact failure/control records before admitting work. Inject allocation failure, malformed lengths, worker death, stale callbacks, and cleanup failures; verify conservation and active-snapshot integrity. Measure allocation count, expansion ratio, locality, history growth, and edit write amplification before selecting layouts. No footprint number is asserted yet.

