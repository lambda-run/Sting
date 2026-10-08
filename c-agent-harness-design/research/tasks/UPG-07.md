# UPG-07 Test clean-host disaster restore.

Status: researched design proposal; implementation and acceptance remain open. Part of [UPG dossier](../09-upgrades-restore.md). [All tasks](../task-index.md).

## Original obligation

Restore without the original running harness, re-establish current authority and reconcile pending effects.

**Original acceptance:** The restored task/history state is usable, revoked grants remain revoked, and loss/time are measured.

## Separate research pass

Search query issued for this task: `Recovery Oriented Computing ROC Motivation Definition Techniques 2002 paper`.

Research basis: [P20 Venti: A New Approach to Archival Storage](../reading-ledger.md#p20); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22); [P29 All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](../reading-ledger.md#p29). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Restore on a clean host with external effects disabled, then reconcile authority and uncertain operations before resuming.

## Concrete mechanism

Start from the independent utility, verify backup closure, recover the storage frontier, decode compatible state, rebuild disposable indexes, and validate historical evidence availability. Never resurrect grants solely from an old checkpoint: consult a current authority/revocation source or require fresh authorization. Pending remote calls enter status lookup/reconciliation using retained correlation IDs; they are not automatically replayed. Record data-loss interval and recovery time from actual drills.

## Failure fixtures and acceptance work

Remove access to the original host and its storage. Restore using only the declared backup and key-recovery inputs. Verify tasks, Markdown, lineage, and exact retained manifests; inject an effect applied after backup but before failure. Report what cannot be reconstructed and keep new dispatch fenced until resolved.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

