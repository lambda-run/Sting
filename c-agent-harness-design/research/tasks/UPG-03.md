# UPG-03 Implement coexistence and fencing rules.

Status: researched design proposal; implementation and acceptance remain open. Part of [UPG dossier](../09-upgrades-restore.md). [All tasks](../task-index.md).

## Original obligation

Choose when old actors may finish and when safe-point migration is required.

**Original acceptance:** Late messages and old runtimes cannot mutate state under an invalid generation.

## Separate research pass

Search query issued for this task: `Practical Dynamic Software Updating C Ginseng Neamtiu Hicks 2006 paper`.

Research basis: [P18 CETS: Compiler-Enforced Temporal Safety for C](../reading-ledger.md#p18); [P23 Kitsune: Efficient, General-purpose Dynamic Software Updating for C](../reading-ledger.md#p23); [P24 Online, Asynchronous Schema Change in F1](../reading-ledger.md#p24). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Default to quiescing/fencing incompatible writers and restarting from durable frames. Permit coexistence only under an explicit compatibility edge.

## Concrete mechanism

Old actors may finish read-only work against retained snapshots. Mutating replies require the currently accepted protocol and runtime generation. Safe-point migration happens between actor transitions, with no borrowed views or unrecorded local effects. In-flight external operations retain identity and settlement ownership across migration; they are not replayed as fresh calls. An upgrade cannot wait indefinitely for an uncooperative worker; supervisor policy fences or terminates it.

## Failure fixtures and acceptance work

Pause an actor at a frame boundary, upgrade, then deliver old messages and parser results. Compatible evidence may be adopted after validation; incompatible mutations fail. Test an old database writer during a schema transition and ensure it is fenced before new semantics become authoritative.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

