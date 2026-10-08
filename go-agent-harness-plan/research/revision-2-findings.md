# Revision 2 research findings and resulting work

This pass adds **25 source records, 38 logged searches, 14 implementation dossiers and 84 deep todos**. The complete Go plan now has 431 open tasks and 90 source records. The 299 C obligations and first 48 Go-specific tasks remain unchanged. The cumulative log has 125 query strings; direct page/source inspections are additional evidence, not additional counted searches.

The revision-2 records use the research session's Europe/Paris date, 2026-10-08; the earlier baseline uses 2026-10-07. These dates do not imply that dependencies were installed or a release was qualified. Source IDs identify exact URLs and evidence levels in [sources.json](sources.json).

## Findings that change an adapter contract

| Inspected input | Consequence for this design | Deep work |
|---|---|---|
| [Turso driver, inspected v0.8.2 source](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): transaction options are ignored by the inspected BeginTx implementation; Commit uses a background context | Reject unenforced options and separate caller cancellation from settlement. This observation is not an engine isolation proof or a claim about every driver release. | [GDX-001–006](../implementation/01-storage-publication.md) |
| [purego callback API](https://pkg.go.dev/github.com/ebitengine/purego): callback allocations have a non-releasing lifecycle | Qualify bounded trampolines, handle generations and worker recycling; distinguish logical callback registration from allocation lifetime. | [GDX-007–012](../implementation/02-ffi-worker-ownership.md) |
| [Landlock API](https://pkg.go.dev/github.com/landlock-lsm/go-landlock/landlock): optional BestEffort behavior can report success without applying restrictions | Mandatory enforcement must be checked before untrusted execution; unsupported profiles fail admission. | [GDX-061–066](../implementation/11-filesystems-sandboxes.md) |
| [wazero runtime API](https://pkg.go.dev/github.com/tetratelabs/wazero): cancellation and memory configuration require explicit qualification | Add aggregate accounting and host-call containment to the module-level controls. | [GDX-012](../implementation/02-ffi-worker-ownership.md#gdx-012) |
| [Sobek runtime API](https://pkg.go.dev/github.com/grafana/sobek): runtime ownership and interruption have boundaries that matter for host callbacks | Use one event-loop owner and fence host completions; evaluate process isolation for hard termination. | [GDX-025–030](../implementation/05-javascript-runtime.md) |
| [go-git reference storage API](https://pkg.go.dev/github.com/go-git/go-git/v6/plumbing/storer) exposes checked ref updates | Add harness generations, projection outbox and explicit multi-ref coordination. A primitive is not the complete publication protocol. | [GDX-073–078](../implementation/13-build-git-upgrades.md) |

The right-hand columns are our engineering conclusions and proposed work, not promises made by those packages.

## Rich providers now have explicit integration plans

The [Java/C#/Kotlin/Swift dossier](../implementation/06-java-csharp-kotlin-swift.md) assigns native tooling, snapshot configuration, exporter ownership and field/semantic acceptance separately. JDT, Roslyn, Kotlin Analysis API and SwiftSyntax are not interchangeable generic trees. The first route is a versioned worker exporter with a complete native-schema view. A provider that supplies syntax alone cannot satisfy a semantic transformation gate.

The [Ruby/PHP/PostgreSQL dossier](../implementation/07-ruby-php-sql.md) uses Prism, PHP-Parser and pg_query_go as syntax candidates, with environment-aware semantic work remaining explicit. Dynamic behavior, catalog resolution and source-preserving edits have independent gates. PostgreSQL parsing is not an implementation of Turso/SQLite grammar.

The [Markdown/configuration dossier](../implementation/04-markdown-configuration.md) adds a field-coverage ledger, dialect/plugin corpus, gap-driven port process and YAML anchor/alias/source preservation. The [Go analysis dossier](../implementation/03-go-analysis-edit-engine.md) adds universe ownership, byte-level patch preimages, directive attachment and semantic receipt validation. Existing C/Clang, Rust and Python qualification work remains in the complete backlog.

## What is custom work, and what is a port

The harness must implement revision/authority identities, semantic receipts, publication, durable turns, global resource admission, operation settlement, context lineage, plan evidence and independent activation/restore. SDKs and parsers supply narrower components. The new tasks name their exact boundary instead of assuming a library implements the surrounding contract.

Do not port a full compiler merely to obtain an all-Go dependency tree. First retain rich tooling behind an exporter, then measure deployment and execution cost. Port a parser rule or algorithm only after a concrete fidelity/capability gap, upstream license/source pin, preservation corpus and update plan have been recorded. A proposed port remains open until its behavior is demonstrated.

## Limits and next evidence

No dependency installation, Go compilation, runtime benchmark or security qualification was performed. Selected API documentation and source sections were read; this is not a full audit of any compiler, database or sandbox. Current TypeScript embedding details and the exact unresolved baseline comparison materials still need qualification. Search results that were unrelated were discarded and logged.

The task-specific C research supplies the existing theoretical basis. New dossier tasks identify inherited papers through their prerequisites and newly inspected package/API evidence separately. The plan does not claim that 84 new independent paper reproductions occurred.

Acceptance requires executable adapters, failure fixtures, retained evidence and honest uncertainty. A task is not completed by this document, an unchecked package recommendation, or an unrelated passing upstream test.
