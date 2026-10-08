# OPS-05 Manage background services and artifacts.

Status: researched design proposal; implementation and acceptance remain open. Part of [OPS dossier](../08-operation-lifecycles.md). [All tasks](../task-index.md).

## Original obligation

Add owned service/port handles, health, expiry and bounded artifact-backed output.

**Original acceptance:** Long output and background tools survive inspection without unbounded inline memory or leaked services.

## Separate research pass

Search query issued for this task: `Resource Containers operating systems server resource management 1999 paper`.

Research basis: [P16 Resource Containers: A New Facility for Resource Management in Server Systems](../reading-ledger.md#p16); [P20 Venti: A New Approach to Archival Storage](../reading-ledger.md#p20); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Give services, ports, and artifacts opaque owned handles with lifetimes and quotas. Output is a bounded stream backed by artifacts.

## Concrete mechanism

A service record includes owner, containment, endpoint binding, health observations, lease/expiry, grant scope, and cleanup status. Ports are capability-scoped handles rather than raw authority embedded in prose. Output chunks have stream ID, monotonic offset, digest, and retention class; inline context receives selected bounded excerpts with omission links. Artifact completion is distinct from process exit and content validation.

## Failure fixtures and acceptance work

Run a long-lived service producing output beyond the context and memory budget. Inspect it through paginated artifacts, cancel its owner, and verify endpoint revocation and cleanup or explicit unresolved status. Test disk-full output capture and a process that exits while descendants keep the stream open.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

