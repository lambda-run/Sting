# PLN-06 Implement completion and documentation gates.

Status: researched design proposal; implementation and acceptance remain open. Part of [PLN dossier](../05-executable-planning.md). [All tasks](../task-index.md).

## Original obligation

Check exact criteria, evidence, effect settlement and required Markdown artifacts under current authority.

**Original acceptance:** Stale criteria, missing docs and unresolved disallowed effects block acceptance with actionable reasons.

## Separate research pass

Search query issued for this task: `BDI agents from theory to practice Rao Georgeff 1995 paper goals intentions`.

Research basis: [P13 SHOP2: An HTN Planning System](../reading-ledger.md#p13); [P14 Provenance Semirings](../reading-ledger.md#p14); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Accept goals through an explicit gate over current criteria, eligible evidence, required Markdown documentation, and settled or authorized outstanding effects.

## Concrete mechanism

The evaluator reads a fixed criterion revision, candidate root, documentation AST nodes, receipt set, and effect ledger. It emits per-criterion pass/fail/unknown with source links and a proposed acceptance decision. The coordinator rechecks current goal and authority before recording acceptance. Documentation presence alone is insufficient: required sections, APIs, failure behavior, and change links are validated structurally, with semantic review obligations where automation cannot establish adequacy.

## Failure fixtures and acceptance work

Change a criterion between evaluation and acceptance, omit required Markdown, and leave an ambiguous remote effect. The gate reports precise blockers. An authorized exception is its own scoped decision with rationale and expiry; it must not be hidden as a normal passing check.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

