# PLN-01 Specify goal task plan attempt and acceptance types.

Status: researched design proposal; implementation and acceptance remain open. Part of [PLN dossier](../05-executable-planning.md). [All tasks](../task-index.md).

## Original obligation

Separate desired outcomes, proposed methods, executions, evidence and authorized decisions.

**Original acceptance:** Completing plan steps alone cannot mark an unmet parent goal complete.

## Separate research pass

Search query issued for this task: `SHOP2 HTN planning system Nau 2003 paper preconditions tasks`.

Research basis: [P13 SHOP2: An HTN Planning System](../reading-ledger.md#p13); [P14 Provenance Semirings](../reading-ledger.md#p14). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Use separate Goal, Method, PlanRevision, Attempt, Evidence, and AcceptanceDecision objects. Completion of an attempt is an observation, not acceptance of its goal.

## Concrete mechanism

A goal owns outcome criteria and authority scope. A method is a proposal to achieve it. A plan binds selected methods and control-flow semantics. An attempt records immutable inputs, delegated budget, lifecycle, and produced artifacts. Evidence supports a named criterion under exact dependencies. Only an authorized acceptance transaction can set historical goal acceptance, with the evaluator revision and unresolved exceptions recorded.

## Failure fixtures and acceptance work

Finish every implementation step while intentionally failing a parent performance or documentation criterion. The goal remains unaccepted. Import existing checkboxes as historical task descriptions without inventing executions, model calls, or evidence that never existed.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

