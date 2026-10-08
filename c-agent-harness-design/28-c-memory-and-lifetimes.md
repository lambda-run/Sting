# C Memory Ownership and Lifetimes

Status: proposed implementation contract. Concrete allocation and reclamation algorithms remain decisions to benchmark and validate.

## Ownership classes

Distinguish actor-owned mutable state, immutable shared snapshots, borrowed views, worker-local provider objects, durable references and host-owned resources. Every API specifies whether an argument/result is copied, borrowed or transferred and when it becomes invalid.

Actor termination must release its owned resources without reclaiming shared objects still rooted by messages, other actors, checkpoints or candidates. Conversely, abandoned actors and failed workers must not pin unbounded history indefinitely.

## Handles and generations

Use validated handles carrying an object class and generation or equivalent lifetime protection. Durable node references also carry source/provider/schema context. Reusing a slot must not let an old asynchronous completion address a new object occupying the same memory.

Bounds and generations reduce stale-handle errors but are not a universal memory-safety proof. Define overflow and wraparound handling, invalid-handle errors and the relationship between process-local handles and persistent IDs.

## Borrowed views

A borrowed source slice, AST field view or database value has an explicit owner and validity interval. It cannot outlive its arena, statement, worker response or snapshot pin. APIs that yield asynchronously must copy, transfer or retain the required data before the borrow expires.

Visitors and callbacks need reentrancy rules. Decide whether mutation during traversal is prohibited, uses a candidate-local edit queue or creates a new view. A callback must not silently invalidate the iteration state that the caller continues using.

## Snapshot allocation

Evaluate arenas, packed arrays, relative offsets, string interning and shared immutable chunks for source and tree data. Keep fine-grained logical addressing independent of physical allocation. Avoid requiring one heap allocation per token or field.

Copy-on-write candidates can share unchanged structures, but their retention and publication behavior must be explicit. Retaining one small node should not accidentally pin an enormous arena forever without accounting. Measure chunk size against locality, copy cost and collection granularity.

## Concurrency and reclamation

Single-threaded actor scheduling does not eliminate concurrency from worker callbacks, database threads and host operations. Define which thread owns each structure and how publication transfers visibility. Use a documented mechanism for shared immutable references and reclamation; do not combine reference counts, epochs and ad hoc flags without a coherent lifetime proof.

Cancellation can race completion. Exactly one path must settle ownership of response buffers and operation resources, while both paths may need to record observations. Worker crashes require a sweep of owned jobs and pins fenced by incarnation.

## Resource accounting

Account for frames, mailbox payloads, contexts, source blobs, trees, indexes, query results, database caches, bridge copies and retained candidates. Distinguish shared bytes from per-actor private increments. Charge large retained references to an explicit budget policy rather than treating references as free.

Set limits on individual allocations, total class usage, expansion ratios and retained history. OOM handling must preserve enough capacity to report failure, release resources and trigger recovery. Do not assume every allocation failure can be recovered inside an already-corrupted candidate.

## Durable encoding

Serialize logical values and references, not raw pointers, padding or host endianness. Version the encoding, validate lengths before allocation, and handle absent versus null fields consistently. Restore resource references only through current host capabilities.

A durable frame can survive a process restart only if its continuation and schema are interpretable by the selected runtime. Memory layout compatibility and semantic state compatibility are different checks.

## Validation

Exercise cancellation/completion races, slot reuse, borrow-after-yield, worker death, arena pinning, shared-query cancellation, malformed lengths, allocation failure, snapshot publication and collection races. Use relevant sanitizers and stress fixtures for the selected concurrency model. Measure instrumentation overhead separately from release behavior.

Related: [actors](05-actors-messages-and-scheduling.md), [storage](06-storage-turso-and-git.md), [language SDK](07-full-fidelity-language-model.md), [security](16-security-and-isolation.md).
