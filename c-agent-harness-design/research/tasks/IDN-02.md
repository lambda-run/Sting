# IDN-02 Specify move copy split and merge lineage.

Status: researched design proposal; implementation and acceptance remain open. Part of [IDN dossier](../03-identity-correspondence.md). [All tasks](../task-index.md).

## Original obligation

Define operation-driven identity preservation, new occurrences and ambiguous matching behavior.

**Original acceptance:** Fixtures retain intended lineage without inferring identity solely from names or nearby offsets.

## Separate research pass

Search query issued for this task: `Fine grained accurate source code differencing GumTree Falleri 2014 paper`.

Research basis: [P09 Incremental Computation with Names](../reading-ledger.md#p09); [P10 A Theory of Name Resolution](../reading-ledger.md#p10). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Preserve identity through an explicit move only when the operation declares continuity and semantic validation accepts it. A similarity matcher produces correspondence candidates, not authoritative continuity.

## Concrete mechanism

Copy creates new IDs with copied-from edges. Split creates multiple descendants with per-field/region lineage and no privileged survivor unless the transformation specifies one. Merge records all parents and a fresh result where identity is not singular. Delete retains a tombstone under retention policy. Reparse may map occurrences using retained edit maps; heuristic ambiguity is stored as a set with reasons rather than broken by nearest offset.

## Failure fixtures and acceptance work

Test same-name declarations in different scopes, copy-then-delete, extraction into two functions, and merge of duplicate sections. Pending edits encountering ambiguous correspondence must stop for resolution or target the exact historical representation, never silently retarget.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

