# PLN-07 Validate historical and current status projections.

Status: researched design proposal; implementation and acceptance remain open. Part of [PLN dossier](../05-executable-planning.md). [All tasks](../task-index.md).

## Original obligation

Display historical acceptance separately from present validity or supersession; preserve task IDs on import.

**Original acceptance:** The original checklist imports without fabricated attempts, and later invalidation does not erase history.

## Separate research pass

Search query issued for this task: `Provenance Semirings Green Karvounarakis Tannen 2007 paper`.

Research basis: [P14 Provenance Semirings](../reading-ledger.md#p14); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Project historical acceptance and current validity separately. A task can have succeeded at one revision and need renewed work now.

## Concrete mechanism

Display identity, criteria revision, accepted-at event, evidence closure, present dependency validity, supersession, and any reopened obligation. Preserve imported task IDs and original wording in the source snapshot. A current checkbox view is a projection with a documented meaning, not the history store. Changes to task meaning create revisions; a fundamentally different goal gets a new identity with lineage.

## Failure fixtures and acceptance work

Import the original 222 tasks and the 77 audit tasks without checked implementation claims. Accept a fixture goal, invalidate its evidence, and verify that history retains the acceptance while the current view shows revalidation needed. Query historical status against exact event frontiers.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

