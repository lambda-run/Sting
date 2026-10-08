# Observability Debugging and Causal History

Status: required inspection capability with proposed event and debugging contracts.

## Questions the system must answer

What is this actor waiting for? Which task criteria govern its work? Which source and context did it inspect? Why was a tool call authorized? Why did two edits conflict? Which evidence allowed publication? Which binary is actually running? What happened before a rollback? What work and effects remain unresolved?

Design event and object references around these questions. A large unstructured log is insufficient if it cannot connect an outcome to exact inputs and authority.

## Event envelope

Include event identity, event schema, actor/incarnation, task/attempt, plan snapshot, operation/request/message IDs, causal parent, relevant source/build/provider revisions, timestamps and outcome. Distinguish wall-clock timestamps from monotonic durations and causal order. Timestamps alone do not establish a total event order.

Record meaningful state transitions rather than every byte indiscriminately. Large payloads become retained artifact references with permissions and budgets. Redaction must preserve enough structure to explain that some content is unavailable.

## Inspector views

Provide actor states and owned resources, mailbox pressure, outstanding operations, task/plan history, capability grants, candidate diffs, semantic dependencies, document validity and active version sets. Show which values are authoritative and which are derived or estimated.

The context view opens the exact manifest of a model invocation, including selected evidence and omissions. The conflict view displays both intents, base/current/candidate revisions, stale receipts and validation outcomes. The activation view shows preparation, checkpoint, trial, health, promotion and restoration.

## Debugging and replay

Controlled replay can record host responses, scheduling choices and nondeterministic inputs. State which parts are reproducible and which external systems or missing observations prevent exact replay. Reissuing a live model request is not equivalent to replaying its recorded result.

Pause, inspect, step and fork debugging need effect boundaries. A fork must not duplicate real external effects automatically. Treat replayed observations as recorded inputs and require separate authorization for new live dispatch. Preserve the original history when exploring alternate schedules or candidates.

## Source and runtime correlation

Crash reports, sanitizer findings, compiler diagnostics and traces reference the exact artifact and retained source/provider maps. If optimized code lacks a precise mapping, report the limit. Never display the latest source as if it were necessarily the source of an older crash.

Map resource leaks and retained pins back to their owner operation, allocation class and candidate. Memory profiling should distinguish actor frames, contexts, queues, language trees, database caches and sandbox overhead.

## Operator control

Make pause, resume, cancel, scope amendment, grant revocation, candidate rejection and emergency stop inspectable commands with authenticated decisions. Show their ordering relative to publication and effect dispatch. A stop request must report pending or already completed effects rather than implying universal rollback.

The emergency path should remain available if the candidate runtime or its model loop is unresponsive. Routine UI rendering must not be required for the recovery launcher to work.

## Cost and retention

Bound event volume, sampled traces, sensitive payload retention and export size. Preserve acceptance evidence and recovery decisions according to their stronger retention requirements. Lossy progress telemetry and authoritative state transitions need different policies.

Benchmark instrumentation overhead. Operators should be able to enable deeper traces for a bounded run without permanently inflating every actor frame or exposing secret context.

Related: [context manifests](11-context-memory-and-trust.md), [actors](05-actors-messages-and-scheduling.md), [recovery](17-self-modification-and-recovery.md), [validation](21-validation-benchmarks-and-demos.md).
