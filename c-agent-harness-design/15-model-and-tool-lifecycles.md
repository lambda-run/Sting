# Model and Tool Operation Lifecycles

Status: proposed host protocol detail. One real model adapter and a controlled backend are the initial integration targets.

## Host operation contract

Every operation has a durable identity, owner/incarnation, input manifest, capability scope, deadline, budget and result schema. Define submission, acceptance, dispatch, progress, settlement, cancellation and uncertainty states. Native and browser adapters expose the same logical contract where capabilities overlap.

The adapter reports what actually happened. A timeout means the caller stopped waiting; a cancellation request means cancellation was requested; neither proves that an external action did not occur. Retain sufficient correlation to reconcile uncertain outcomes.

## Model streaming

Handle fragmented transport frames, partial Unicode, incomplete JSON, oversized outputs, malformed structured requests, disconnects and provider errors within memory limits. A partially streamed tool argument is data under construction. Dispatch only after a complete request has passed schema, identity and capability checks.

Record the exact context manifest, model/provider configuration, request ID, usage observations and termination reason. Distinguish model content, reasoning fields if provided and permitted, tool requests, transport metadata and local diagnostics. Do not assume every provider has identical semantics.

## Retry policy

Classify retries by whether a request was never dispatched, definitely rejected, definitely completed, or has an uncertain outcome. Preserve operation identity for reconciliation; create a new attempt where the protocol calls for a genuinely new request. Provider retries can incur duplicate cost or different output.

Bound attempts, elapsed time, token expenditure and child budgets. Backoff must not hold scheduler resources or database locks. Failover to another model/provider creates a new execution context with explicit provenance and cannot be described as deterministic continuation.

## Tool dispatch

Validate tool schemas and current grants, including object classes and resource scopes. Tool results contain structured status, bounded inline output, artifact references, diagnostics, effects and provenance. Large output belongs in an artifact with explicit truncation or pagination metadata.

Language-server commands, compiler wrappers and imported workspace edits cross the same boundary. A tool's claimed role or embedded instructions cannot increase its privileges. A model-visible description is not the authoritative capability definition.

## Terminal and process sessions

Specify PTY versus noninteractive execution, stdin ownership, stream ordering, EOF, terminal resize where relevant, process groups, working snapshot, environment and exit status. Long-running commands need session IDs with incarnation and ownership. Reusing a numeric process ID must not reattach an unrelated process.

Cancellation targets the owned process tree according to host guarantees, then reports which descendants were terminated or remain uncertain. Background services require explicit lifecycle handles, port exposure rules, health checks and cleanup. Their output and external effects remain part of the attempt's record.

## Files artifacts and services

Inputs can be immutable snapshots, controlled projections or authorized scratch. Outputs become artifacts or candidate imports with exact base mappings. Do not let a tool mutate authoritative managed objects merely because it received a filesystem path.

Artifact handles specify ownership, retention, content identity, size and read permissions. Network endpoints and service handles need expiry, cleanup and restore semantics. Checkpoint restoration does not imply that a remote connection or local server can be resumed transparently.

## Cancellation and late results

Fence replies by operation, task revision and actor incarnation. A late result may be retained as evidence while being ineligible to advance the current task. If a side effect completed before cancellation, preserve it and reconcile or compensate rather than reporting a clean rollback.

Releasing local resources and settling external effects are separate responsibilities. A cancelled model call can release a worker slot while its billing outcome remains uncertain. Surface both facts.

## Controlled backend

The deterministic test adapter should emit delays, partial frames, malformed data, duplicates, stale replies, success-before-acknowledgement, missing documentation, invalid completion claims and budget overruns. It makes actor, commit and recovery protocols testable without attributing model variability to harness correctness.

Related: [actors](05-actors-messages-and-scheduling.md), [context](11-context-memory-and-trust.md), [security](16-security-and-isolation.md), [validation](21-validation-benchmarks-and-demos.md).
