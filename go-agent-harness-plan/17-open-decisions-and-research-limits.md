# Open decisions and research limits

## Decisions requiring prototypes

| Decision | Proposed starting point | Evidence needed to commit |
|---|---|---|
| Runtime implementation | Go control plane with rich provider workers | Complete C/Go vertical-slice comparison |
| Actor library | Small custom durable-turn core; compare frameworks | Durable semantics, byte bounds, fairness and footprint |
| Store | Current Turso Go route | Actual ABI/loader, transaction, cancellation and backup conformance |
| Alternative store | Named SQLite profiles | Engine-specific behavior and complete deployment costs |
| Canonical encoding | Bounded versioned CBOR subset | C/Go/browser golden bytes and hostile-input limits |
| Markdown provider | Goldmark v2 qualification | Required markdown-it dialect/plugin and source-fidelity corpus |
| Go editing | AST/types plus source layer; evaluate dst | Directive/comment preservation and semantic recipe validation |
| TS compiler route | Current supported worker/API | Current detailed source/API inspection; archived table insufficient |
| Embedded JS | Optional Goja/Sobek | Actual package closure, fidelity and containment comparison |
| Rich C/Rust/Python | Native provider helpers | Complete field/semantic inventory and migration maintenance |
| Browser store | Qualified SQLite Wasm/OPFS bridge | Crash/locking/quota behavior in supported browsers |
| Isolation | Firecracker and Podman comparison | Host prerequisites, cleanup, boundaries and full resource cost |
| Independent bootstrap | Small Go or retained C tool | Minimal readable manifest, clean-host restore and update safety |
| Physical graph layout | Packed source/tree blocks | Full-field addressability, locality, retained memory and history growth |

## Sources not yet fully qualified

Niwa direct retrieval failed. The exact DeepSeek harness/paper and Small Machines product remain unresolved baseline references. Work on their comparisons remains open; the rest of the architecture uses only the visible requirements and inspected primary sources.

Detailed current TypeScript API/source paths could not be retrieved. The current upstream and archived staging state were inspected, but that does not establish a stable public Go embedding interface. The task explicitly calls for current source/API qualification before selecting a route.

Some catalog entries are discovery-only: optional UI frameworks, ancillary SQLite interfaces, several helper packages and policy/security tooling. They are marked accordingly. No latest-version claim is made for those candidates. The TinyGo support material retrieved is dated; its current compatibility requires actual tests.

One search engine returned unrelated results for targeted verification queries. Those results were discarded; authoritative conclusions use primary pages opened directly or relevant primary documentation found through the other search route. The query log preserves that disposition.

## Implementation not performed in this package

No Go dependencies were installed, no package lockfile was fabricated, and no harness implementation was compiled or benchmarked. A Go compiler was not available in the current execution workspace. The interface excerpts are uncompiled design sketches. Validation here checks the planning artifact: task coverage, unique IDs, dependency references, links and evidence status.

The existing C model exploration is included for continuity. Its results are inherited and are not new Go proof/test results. The Go plan requires adapter correspondence and new execution evidence before any correctness, performance or isolation claim.

## What would change the recommendation

Reject or change a package when it cannot meet required full-fidelity fields, durable/cancellation semantics, supported targets, maintenance constraints or resource budgets. Change a process/binding route when its measured overhead or containment properties require it. A failed optional TinyGo or embedded-JS experiment does not justify reducing the primary semantic model.

Revisit Go versus C after the complete vertical slice. The current recommendation is an engineering hypothesis supported by available integration routes and language tooling, not a claim that Go necessarily wins memory, build speed, throughput or deployment size.

## Revision 2 additions

The [API findings](research/revision-2-findings.md) and [14 implementation dossiers](implementation/README.md) add selected Turso driver-source inspection, FFI/callback constraints, strict sandbox checks, richer language providers and concrete cross-component algorithms. Some previously broad candidate areas now have separate primary API records; the original discovery records retain their historical evidence labels. No complete engine audit or package qualification is implied.

The [new language provider contracts](implementation/06-java-csharp-kotlin-swift.md) and [Ruby/PHP/SQL contracts](implementation/07-ruby-php-sql.md) add implementation routes and uncertainty rules. Native tooling still requires exact version pins, complete field fixtures, deployment measurement and semantic correctness evidence before support is claimed.
