# HUM-03 Define operator command schemas.

Status: researched design proposal; implementation and acceptance remain open. Part of [HUM dossier](../10-trust-human-control.md). [All tasks](../task-index.md).

## Original obligation

Version pause/resume/cancel, goal amendment, reprioritization, grant revocation and candidate decisions.

**Original acceptance:** Each command has authenticated provenance, an effective state transition and an inspectable result.

## Separate research pass

Search query issued for this task: `Macaroons Cookies with Contextual Caveats decentralized authorization cloud 2014 paper`.

Research basis: [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22); [P25 Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](../reading-ledger.md#p25); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Define operator commands as authenticated idempotent records with precise targets, preconditions, and effective outcomes.

## Concrete mechanism

Schemas include pause/resume, stop/cancel, amend-goal, reprioritize, revoke-grant, accept/reject-candidate, and authorize-recovery. Every command carries command ID, principal, exact target identity/revision, expected state, scope, reason or attached text, and requested effect. Preserve the exact original human input plus normalized interpretation. Ambiguous interpretation cannot silently widen authority. Return accepted/rejected/stale/already-effective and the resulting event frontier.

## Failure fixtures and acceptance work

Duplicate a stop command, submit a candidate approval against an old revision, and amend a goal while it is being accepted. The system records one decision per command ID and reports stale preconditions. Pause semantics must state whether running calls continue candidate-only or are also cancelled.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

