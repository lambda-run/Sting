# Model/tool lifecycles, isolation and authority

## Model operation state machine

Persist prepared, dispatch-authorized, sent, streaming, response-complete, interrupted, failed-known and outcome-unknown states. A partially received tool argument is inert data. Execute only a complete request whose syntax, schema, capability, attempt generation and current authority all validate. Duplicate argument keys, excessive nesting, oversized strings and ambiguous tool-call IDs are rejected or normalized by an explicit versioned policy.

Wrap official provider SDKs [G43–G45] behind one normalized event protocol. Capture raw event artifacts when policy permits, normalized ordering, request IDs, finish reasons and usage settlement. Inspect retry defaults and disable retries that the effect protocol cannot safely classify. Retrying an invocation may create a second billable operation even when the first response was lost.

Separate transport timeout, model refusal, invalid output, rate limit, provider failure and uncertain outcome. A retry creates an attempt relation and retained idempotency key where supported. Do not promise exactly-once external behavior without a provider-supported idempotency/reconciliation protocol. Tool calls embedded in a retried model response still pass the harness deduplication and authorization gates.

## Tool operation ownership

Each tool operation has an owner attempt/generation, immutable argument artifact, capability decision, workspace view, output quota, deadline, child-operation set and settlement record. Results arriving after cancellation go to an orphan/late-result record linked to the original operation. Reuse requires an explicit new acceptance decision.

MCP [G46] is a protocol adapter, not the authority engine. Negotiate protocol versions and supported features. Remote tool descriptions are untrusted schema/documentation inputs until validated. Authentication proves a connection's identity; it does not authorize every tool, filesystem root or sampling action. Brokered sampling inherits budgets and provenance.

## Processes and terminals

Use os/exec [G41] behind native host adapters. Record argv separately from display text, cwd view, environment allowlist, inherited handles, process group/job/cgroup, stdin policy and output streams. Shell use is an explicit capability with greater interpretation scope. Secrets are injected by the host and redacted from logs/replay artifacts according to a stated retention policy.

A process exits independently of its descendants and open pipes. Cancellation escalates from graceful signal to bounded wait to backend-specific force termination, followed by descendant enumeration and settlement. A background service has a lease, health state, ports, owner and shutdown contract. Unix PTYs [G42] and Windows ConPTY require separate adapters; terminal resize and detach do not imply process termination.

## Managed workspaces

Expose object operations directly for protected classes. Give compilers/editors a read-only source projection or a private writable proposal overlay. Writes to an overlay become proposed edits after close/fsync/import validation; they never directly change authoritative heads. Track rename, temporary-file replacement, links, permissions, mmap behavior and compiler cache paths.

FUSE [G32] is optional projection technology. A Go `io/fs` abstraction or filesystem mount does not prevent arbitrary code from using host syscalls. Containment must hide authoritative stores and credentials at the process/OS boundary. Path checks use resolved handles or equivalent race-resistant mechanisms, not only string prefix comparisons.

## Isolation profiles

| Backend | Intended evaluation | Additional closure |
|---|---|---|
| Restricted native process | Trusted helpers with brokered I/O; baseline measurement | OS sandbox policy and descendant control |
| Podman | Container comparison and tool workloads | Service, runtime, image closure, rootless/namespace configuration |
| Firecracker | Stronger guest boundary for candidate builds/execution | VMM, jailer, KVM host, guest kernel/rootfs, network setup |
| gVisor | Experimental alternative evaluation | runsc and qualified SDK/runtime pairing |
| Wasm guest | Small capability-oriented extension/provider | Runtime plus tightly scoped host calls |
| Browser worker | Browser-local core/provider profile | Browser security model and JS host bridge |

The Go SDK is only the control interface for a backend [G28/G37–G40]. Use backend feature negotiation for filesystem, network, CPU/memory, device access, snapshots and cancellation. Unsupported mandatory containment fails admission. Do not silently fall back from a VM to an unrestricted process.

## Authority protocol

Capabilities are broker-owned records scoped to principal, operation kinds, resources, budget, expiry and delegation constraints. Every dispatch and publication validates the current generation. Historical snapshots record what was authorized then, but restoration never reinstates an expired or revoked grant.

Separate author, evaluator and activator authority for self-modification. Candidate code cannot replace evaluation policy or the fallback store through the same proposal it evaluates. An independent emergency control channel must remain available under broker saturation and failure.

Acceptance includes shell descendants retaining output pipes, provider disconnect after dispatch, revoked capability during commit, secret-bearing tool output, sandbox startup failure, guest snapshot restoring stale grants, and malicious Markdown/tool text attempting policy promotion. Record allowed outcomes and exact ordering points.

## Deeper implementation work

The [revision-2 dossier](implementation/10-model-tools-schemas.md) specifies API-level integration, state transitions, failure fixtures and additional open tasks for this area. Its current source observations qualify the proposed adapter; they do not constitute implemented behavior.
