# Design change history

## Revision 2 — deeper Go implementation contracts

- Added 14 [implementation dossiers](implementation/README.md) and 84 open tasks, GDX-001–084. Each names its integration route, API surface, dependencies, concrete work, failure cases and acceptance evidence.
- Preserved all 299 explicit C counterparts and the first 48 Go-specific tasks. The complete backlog now has **431 open tasks**.
- Added 25 package/API source records, G66–G90, and 38 logged queries. The cumulative catalog has **90 records** and the log has **125 queries**. Evidence levels remain explicit; discovery-only records are not upgraded merely because the catalog grew.
- Deepened Turso transaction/settlement, FFI ownership, Go edits, Markdown/configuration fidelity, JS runtime lifecycle, query receipts, actor admission, model/tool lifecycles, sandbox enforcement, browser persistence, Git projection, upgrades, policy and context contracts.
- Added explicit Java, C#, Kotlin, Swift, Ruby, PHP, YAML and PostgreSQL provider work. Kept full native structures and separate syntax/semantic/edit coverage gates.
- Added cross-dossier dependencies, failure fixtures, current API qualifications and inherited-paper provenance. Preserved the revision-1 manifest and validation report in [history](history/revision-1-manifest.json).

These are design/backlog changes. No harness implementation is marked complete and no runtime performance or security result is claimed.

## Revision 1 — complete C-to-Go mapping

Created the Go architecture alternative, 18 architecture documents, 299 explicit C obligation counterparts, 48 additional Go tasks, 65 source records and 87 logged queries. The original [C design](../c-agent-harness-design/README.md) and its task-specific research remain part of the combined package.
