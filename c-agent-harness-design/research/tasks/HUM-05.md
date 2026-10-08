# HUM-05 Implement independent emergency control.

Status: researched design proposal; implementation and acceptance remain open. Part of [HUM dossier](../10-trust-human-control.md). [All tasks](../task-index.md).

## Original obligation

Keep stop/recovery access outside an unresponsive candidate and its model/UI loop.

**Original acceptance:** A hung runtime can be fenced and stopped while pending effects remain visible for reconciliation.

## Separate research pass

Search query issued for this task: `The Protection of Information in Computer Systems Saltzer Schroeder 1975 complete mediation paper`.

Research basis: [P16 Resource Containers: A New Facility for Resource Management in Server Systems](../reading-ledger.md#p16); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22); [P23 Kitsune: Efficient, General-purpose Dynamic Software Updating for C](../reading-ledger.md#p23). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Keep emergency fencing and recovery outside the candidate runtime and the model-mediated UI loop.

## Concrete mechanism

An authenticated supervisor endpoint can revoke dispatch generation, stop admitting ordinary work, terminate contained workers, preserve compact incident state, and invoke bootstrap recovery. Its capabilities are narrower and independently versioned. Emergency actions may succeed in fencing before durable explanation is fully written under storage failure; the UI reports that limitation and later reconciliation records the event. The candidate cannot rewrite the supervisor's authority merely by editing policy Markdown.

## Failure fixtures and acceptance work

Hang the runtime event loop and saturate all ordinary queues. The operator can still fence and stop the candidate through the independent channel. Test supervisor restart, lost acknowledgement, and a remote operation already in flight. Independent control requires an actual separate failure boundary, not another actor on the hung executor.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

