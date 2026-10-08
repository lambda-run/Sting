# PLN-04 Implement replanning semantics.

Status: researched design proposal; implementation and acceptance remain open. Part of [PLN dossier](../05-executable-planning.md). [All tasks](../task-index.md).

## Original obligation

Version amendments, supersession and merges; classify running attempts as usable, obsolete or requiring revalidation.

**Original acceptance:** A plan change does not rewrite an attempt's inputs or silently discard its pending effects.

## Separate research pass

Search query issued for this task: `Planning and Acting in Partially Observable Nondeterministic Domains replanning paper`.

Research basis: [P06 Build Systems à la Carte](../reading-ledger.md#p06); [P13 SHOP2: An HTN Planning System](../reading-ledger.md#p13); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Replanning appends a new plan revision and explicitly classifies every affected running attempt.

## Concrete mechanism

Compare goal criteria, selected method assumptions, receipts, grants, and pending effects. Classify as continue unchanged, continue with revalidation, candidate-only salvage, cancel-and-reconcile, or obsolete. Attempts retain original input identity. Reusing their output requires an adoption edge and fresh eligibility record. A new plan cannot erase an external operation or reset retry history by creating replacement attempts.

## Failure fixtures and acceptance work

Amend a goal from native-only to native-and-browser while native checks are running. Preserve valid native evidence but require browser evidence independently. Remove a method after it dispatched a tool; the new plan carries the unresolved effect until settled. Merge concurrent amendments through authority-checked criteria changes.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

