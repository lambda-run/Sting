# QRY-05 Define recursive analysis behavior.

Status: researched design proposal; implementation and acceptance remain open. Part of [QRY dossier](../02-semantic-queries.md). [All tasks](../task-index.md).

## Original obligation

Classify allowed cycles, fixed-point rules, convergence, iteration limits and incomplete outcomes by analysis.

**Original acceptance:** Recursive fixtures terminate under the declared policy and never label a budget-limited result exhaustive.

## Separate research pass

Search query issued for this task: `Differential Dataflow McSherry Murray Isaacs Isard 2013 paper iteration`.

Research basis: [P08 Differential Dataflow](../reading-ledger.md#p08); [P10 A Theory of Name Resolution](../reading-ledger.md#p10). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Reject arbitrary recursive query calls. Admit cycles only through a declared fixed-point analysis contract with an explicit semantic domain and convergence rule.

## Concrete mechanism

A provider declares an SCC evaluator, lattice/order, transfer functions, initial value, monotonicity assumptions, equality test, and finite-height or widening policy. Iterations have separate progress markers from source revisions. A widening-based result carries its approximation direction; an iteration cap yields incomplete or unknown. Negation requires a justified stratification or other specified semantics. Dynamic cyclic imports do not license recursive actor waits.

## Failure fixtures and acceptance work

Exercise mutually recursive functions, cyclic modules, and nonmonotone analyses. Compare small finite domains against exhaustive evaluation. A timeout must not return an exhaustive empty set. Prevent a query waiter from blocking the worker needed to complete its own SCC.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

