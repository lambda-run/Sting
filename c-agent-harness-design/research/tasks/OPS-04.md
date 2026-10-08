# OPS-04 Define PTY and subprocess sessions.

Status: researched design proposal; implementation and acceptance remain open. Part of [OPS dossier](../08-operation-lifecycles.md). [All tasks](../task-index.md).

## Original obligation

Specify stdin/EOF, stream handling, process groups, working snapshots, descendants and exit status.

**Original acceptance:** Cancellation settles owned processes and reports any unresolved descendants or effects.

## Separate research pass

Search query issued for this task: `Cancellation in Systems An Empirical Study OS cancellation paper`.

Research basis: [P16 Resource Containers: A New Facility for Resource Management in Server Systems](../reading-ledger.md#p16); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Model terminal sessions as owned host resources with explicit stdin, output, process containment, and settlement contracts.

## Concrete mechanism

A session binds executable/tool identity, environment, working snapshot or candidate overlay, owner attempt, resource limits, and host containment handle. Define stdin writes, EOF, resize, output sequence/offset, truncation, exit status, signal status, and timeout separately. A process group is a convenience, not proof that all descendants are contained; stronger host mechanisms must be qualified. Cancellation fences publication, closes or drains input per policy, requests stop, escalates, and reports unresolved descendants/effects.

## Failure fixtures and acceptance work

Test background forks, inherited output descriptors, blocked stdin, partial UTF-8 output, and descendants outliving the parent. Browser hosts expose unsupported local-process capability or a clearly identified remote broker. OS-specific APIs remain implementation work requiring current official platform documentation.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

