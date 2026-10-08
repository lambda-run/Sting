# UPG-05 Build an independent bootstrap path.

Status: researched design proposal; implementation and acceptance remain open. Part of [UPG dossier](../09-upgrades-restore.md). [All tasks](../task-index.md).

## Original obligation

Define minimal launcher dependencies, integrity policy and supervisor-upgrade fallback.

**Original acceptance:** The launcher restores a working runtime when the main binary or database adapter cannot start.

## Separate research pass

Search query issued for this task: `Microreboot technique cheap recovery Candea 2004 paper`.

Research basis: [P20 Venti: A New Approach to Archival Storage](../reading-ledger.md#p20); [P23 Kitsune: Efficient, General-purpose Dynamic Software Updating for C](../reading-ledger.md#p23); [P29 All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](../reading-ledger.md#p29). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Build a small independently versioned bootstrap/restore utility that can select verified runtime and checkpoint artifacts without starting the main harness database stack.

## Concrete mechanism

Its minimal format stores activation records, artifact digests, compatibility IDs, and recovery locations in a documented bounded encoding. It can inspect integrity, choose a known-compatible set, mount or extract a checkpoint through a recovery adapter, and start a trial runtime with effects disabled. Upgrading the launcher itself uses an external fallback slot or recovery image; self-modification cannot remove the last approved recovery tool.

## Failure fixtures and acceptance work

Corrupt the main binary, remove the active database adapter, and fail the candidate before UI startup. The independent path still explains state and restores a retained compatible runtime. No design can make destruction of all recovery media impossible; recovery guarantees name their surviving failure domain.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

