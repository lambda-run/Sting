# Go implementation dossiers

**14 detailed dossiers · 84 new open tasks · 431 open tasks across the complete Go plan.**

This expansion turns package choices into concrete adapters, state transitions, ownership rules, algorithms, failure fixtures and acceptance evidence. All 299 original C obligations and the first 48 Go-specific tasks remain in scope. Native rich schemas are retained; a common graph is an additional semantic layer, not a replacement for fields a provider exposes.

Read the dossier design before its task list. The task graph records entry prerequisites, including cross-dossier dependencies; it is not a linear schedule or a claim that all execution must be serial. Qualification spikes can run with controlled stand-ins, while acceptance must use the real selected backend.

## Dossier index

| Dossier | Task IDs | Integration route |
|---|---|---|
| [Storage APIs and conditional publication](01-storage-publication.md) | GDX-001–GDX-006 | Wrap Turso with an explicit contract; implement publication and settlement ourselves |
| [FFI, native handles and worker termination](02-ffi-worker-ownership.md) | GDX-007–GDX-012 | Bind only narrow justified APIs; use process workers for large or untrusted native providers |
| [Go analysis snapshots and source-preserving edits](03-go-analysis-edit-engine.md) | GDX-013–GDX-018 | Reuse Go AST/types/SSA and Cursor traversal; implement durable identity and edit validation |
| [Markdown and configuration ASTs](04-markdown-configuration.md) | GDX-019–GDX-024 | Qualify Goldmark and goccy YAML; port only demonstrated gaps; implement managed document semantics |
| [Babel providers and embedded JavaScript runtime design](05-javascript-runtime.md) | GDX-025–GDX-030 | Use the real Babel/Recast ecosystem as reference; qualify Node, browser and Sobek/Goja routes independently |
| [Java, C#, Kotlin and Swift provider contracts](06-java-csharp-kotlin-swift.md) | GDX-031–GDX-036 | Wrap the native rich tooling in workers; implement stable harness exporters rather than porting entire compilers |
| [Ruby, PHP and SQL: rich syntax with honest semantic limits](07-ruby-php-sql.md) | GDX-037–GDX-042 | Use Prism, PHP-Parser and PostgreSQL parser routes; build environment-aware facts and safe edits separately |
| [Incremental query execution and predicate receipts](08-query-receipt-engine.md) | GDX-043–GDX-048 | Implement the harness engine in Go; reuse understood incremental algorithms and primitive data structures |
| [Actor turns, admission and system-wide progress](09-actor-admission.md) | GDX-049–GDX-054 | Implement durable actor semantics and global admission; reuse goroutines, errgroup and semaphores as local primitives |
| [Model streams, tool schemas and effect settlement](10-model-tools-schemas.md) | GDX-055–GDX-060 | Wrap provider/MCP SDKs; implement one durable operation ledger and schema admission layer |
| [Managed files, FUSE and enforceable isolation](11-filesystems-sandboxes.md) | GDX-061–GDX-066 | Wrap os.Root and platform sandbox APIs; keep authority in the broker; qualify Firecracker/Podman separately |
| [Browser workers, local persistence and remote views](12-browser-persistence.md) | GDX-067–GDX-072 | Build a constrained browser profile; qualify Wasm/OPFS storage and transport capabilities without assuming host features |
| [Sealed builds, Git projection and whole-system upgrades](13-build-git-upgrades.md) | GDX-073–GDX-078 | Reuse Go/Git primitives; implement dependency closure, version-set compatibility and independent activation |
| [Policy, context, planning and durable evidence](14-policy-context-observability.md) | GDX-079–GDX-084 | Use CEL/telemetry libraries behind narrow adapters; implement authority, context and evidence semantics |

## First implementation slice

Start with a bounded native Go profile and one rich Go/Markdown provider. Seal source/configuration snapshots; assemble complete input manifests; perform two concurrent conflicting semantic edits; reject one stale negative receipt; persist accepted publication and actor state; cancel a tool with a late result; restart and reconcile; then restore on a clean host. This is an integration order, not a reduction of the full language/model scope.

The required gate combines storage options and publication identity (GDX-001–006), query receipts (GDX-043–048), actor/admission behavior (GDX-049–054), model/tool lifecycle (GDX-055–060), authority/context evidence (GDX-079–084), and activation/restore (GDX-073–078). Browser, VM and additional languages qualify as named profiles against the same contracts.

## Evidence and limits

The expansion adds 25 source records and 38 logged queries. Relevant primary API documentation and selected source sections were inspected; no dependency was installed or benchmarked. The Turso observation is pinned to the inspected driver tag, not every current release or the entire engine. Unresolved TypeScript API and baseline comparison references remain explicitly open. Per-task papers are inherited from the earlier C contract research where applicable.

- [Research findings and changed decisions](../research/revision-2-findings.md).
- [Complete source catalog](../research/package-catalog.md).
- [All 431 tasks](../backlog/tasks.json) and [84 new tasks](tasks.json).
- [Full plan](../README.md) and [change history](../CHANGELOG.md).

## Task index

| ID | Task |
|---|---|
| [GDX-001](../implementation/01-storage-publication.md#gdx-001) | Enforce supported transaction options |
| [GDX-002](../implementation/01-storage-publication.md#gdx-002) | Implement idempotent publication identity |
| [GDX-003](../implementation/01-storage-publication.md#gdx-003) | Separate caller cancellation from settlement |
| [GDX-004](../implementation/01-storage-publication.md#gdx-004) | Implement checked metadata updates |
| [GDX-005](../implementation/01-storage-publication.md#gdx-005) | Close rows and raw handles correctly |
| [GDX-006](../implementation/01-storage-publication.md#gdx-006) | Specify backup versus checkpoint closure |
| [GDX-007](../implementation/02-ffi-worker-ownership.md#gdx-007) | Generate an ABI conformance manifest |
| [GDX-008](../implementation/02-ffi-worker-ownership.md#gdx-008) | Bound native callback allocation |
| [GDX-009](../implementation/02-ffi-worker-ownership.md#gdx-009) | Make native result ownership explicit |
| [GDX-010](../implementation/02-ffi-worker-ownership.md#gdx-010) | Separate native callbacks from actor turns |
| [GDX-011](../implementation/02-ffi-worker-ownership.md#gdx-011) | Implement killable native job ownership |
| [GDX-012](../implementation/02-ffi-worker-ownership.md#gdx-012) | Qualify Wasm aggregate limits |
| [GDX-013](../implementation/03-go-analysis-edit-engine.md#gdx-013) | Implement AnalysisUniverse ownership |
| [GDX-014](../implementation/03-go-analysis-edit-engine.md#gdx-014) | Build complete source/AST alignment |
| [GDX-015](../implementation/03-go-analysis-edit-engine.md#gdx-015) | Implement preimage-checked patch application |
| [GDX-016](../implementation/03-go-analysis-edit-engine.md#gdx-016) | Implement receipt-bearing rename |
| [GDX-017](../implementation/03-go-analysis-edit-engine.md#gdx-017) | Implement semantic move with directive policy |
| [GDX-018](../implementation/03-go-analysis-edit-engine.md#gdx-018) | Bound analysis universes and cache reuse |
| [GDX-019](../implementation/04-markdown-configuration.md#gdx-019) | Define a parser-field coverage ledger |
| [GDX-020](../implementation/04-markdown-configuration.md#gdx-020) | Build the Markdown differential corpus |
| [GDX-021](../implementation/04-markdown-configuration.md#gdx-021) | Implement block lineage and source patches |
| [GDX-022](../implementation/04-markdown-configuration.md#gdx-022) | Create a narrow parser-port procedure |
| [GDX-023](../implementation/04-markdown-configuration.md#gdx-023) | Implement YAML native-field preservation |
| [GDX-024](../implementation/04-markdown-configuration.md#gdx-024) | Bind documentation gates to semantic change |
| [GDX-025](../implementation/05-javascript-runtime.md#gdx-025) | Freeze the JS provider package closure |
| [GDX-026](../implementation/05-javascript-runtime.md#gdx-026) | Export native AST schemas without loss |
| [GDX-027](../implementation/05-javascript-runtime.md#gdx-027) | Implement a single-owner JS event loop |
| [GDX-028](../implementation/05-javascript-runtime.md#gdx-028) | Define embedded-runtime cancellation recovery |
| [GDX-029](../implementation/05-javascript-runtime.md#gdx-029) | Implement source-preserving JS edit evidence |
| [GDX-030](../implementation/05-javascript-runtime.md#gdx-030) | Choose the TypeScript semantic integration route |
| [GDX-031](../implementation/06-java-csharp-kotlin-swift.md#gdx-031) | Build a JDT project snapshot adapter |
| [GDX-032](../implementation/06-java-csharp-kotlin-swift.md#gdx-032) | Build a Roslyn full-fidelity exporter |
| [GDX-033](../implementation/06-java-csharp-kotlin-swift.md#gdx-033) | Build a Kotlin session-safe exporter |
| [GDX-034](../implementation/06-java-csharp-kotlin-swift.md#gdx-034) | Build a Swift syntax and semantic pair |
| [GDX-035](../implementation/06-java-csharp-kotlin-swift.md#gdx-035) | Define foreign build-environment manifests |
| [GDX-036](../implementation/06-java-csharp-kotlin-swift.md#gdx-036) | Add cross-language identity and edit fixtures |
| [GDX-037](../implementation/07-ruby-php-sql.md#gdx-037) | Build a Prism source-preserving provider |
| [GDX-038](../implementation/07-ruby-php-sql.md#gdx-038) | Model Ruby dynamic semantic evidence |
| [GDX-039](../implementation/07-ruby-php-sql.md#gdx-039) | Build a PHP syntax/edit worker |
| [GDX-040](../implementation/07-ruby-php-sql.md#gdx-040) | Add PHP environment and semantic adapter |
| [GDX-041](../implementation/07-ruby-php-sql.md#gdx-041) | Build a PostgreSQL dialect provider |
| [GDX-042](../implementation/07-ruby-php-sql.md#gdx-042) | Separate SQL edits from migration effects |
| [GDX-043](../implementation/08-query-receipt-engine.md#gdx-043) | Implement validated query result variants |
| [GDX-044](../implementation/08-query-receipt-engine.md#gdx-044) | Implement conservative scope epochs |
| [GDX-045](../implementation/08-query-receipt-engine.md#gdx-045) | Implement memo validation and backdating |
| [GDX-046](../implementation/08-query-receipt-engine.md#gdx-046) | Implement shared-query subscriber leases |
| [GDX-047](../implementation/08-query-receipt-engine.md#gdx-047) | Implement declared recursive analysis |
| [GDX-048](../implementation/08-query-receipt-engine.md#gdx-048) | Build receipt-driven selective invalidation |
| [GDX-049](../implementation/09-actor-admission.md#gdx-049) | Implement atomic actor turn acceptance |
| [GDX-050](../implementation/09-actor-admission.md#gdx-050) | Implement vector admission by phase |
| [GDX-051](../implementation/09-actor-admission.md#gdx-051) | Reserve cancellation and settlement capacity |
| [GDX-052](../implementation/09-actor-admission.md#gdx-052) | Implement fair scheduling and wait diagnostics |
| [GDX-053](../implementation/09-actor-admission.md#gdx-053) | Bound reconciliation and speculative work |
| [GDX-054](../implementation/09-actor-admission.md#gdx-054) | Validate progress across component boundaries |
| [GDX-055](../implementation/10-model-tools-schemas.md#gdx-055) | Implement bounded stream assembly |
| [GDX-056](../implementation/10-model-tools-schemas.md#gdx-056) | Implement a single retry and budget owner |
| [GDX-057](../implementation/10-model-tools-schemas.md#gdx-057) | Implement sealed schema compilation |
| [GDX-058](../implementation/10-model-tools-schemas.md#gdx-058) | Implement MCP session and cancellation fencing |
| [GDX-059](../implementation/10-model-tools-schemas.md#gdx-059) | Implement artifact and late-result destinations |
| [GDX-060](../implementation/10-model-tools-schemas.md#gdx-060) | Exercise end-to-end operation state machines |
| [GDX-061](../implementation/11-filesystems-sandboxes.md#gdx-061) | Implement revision-backed workspace projection |
| [GDX-062](../implementation/11-filesystems-sandboxes.md#gdx-062) | Define FUSE handle and filesystem edge semantics |
| [GDX-063](../implementation/11-filesystems-sandboxes.md#gdx-063) | Qualify os.Root and filesystem boundaries |
| [GDX-064](../implementation/11-filesystems-sandboxes.md#gdx-064) | Enforce mandatory Landlock rights |
| [GDX-065](../implementation/11-filesystems-sandboxes.md#gdx-065) | Specify microVM and container resource closures |
| [GDX-066](../implementation/11-filesystems-sandboxes.md#gdx-066) | Implement crash-reconciled sandbox cleanup |
| [GDX-067](../implementation/12-browser-persistence.md#gdx-067) | Define browser capability profiles |
| [GDX-068](../implementation/12-browser-persistence.md#gdx-068) | Qualify OPFS writer fencing |
| [GDX-069](../implementation/12-browser-persistence.md#gdx-069) | Implement browser storage recovery and export |
| [GDX-070](../implementation/12-browser-persistence.md#gdx-070) | Implement bounded Go/JS transfer ownership |
| [GDX-071](../implementation/12-browser-persistence.md#gdx-071) | Implement resumable remote observation |
| [GDX-072](../implementation/12-browser-persistence.md#gdx-072) | Benchmark browser lifecycle limits |
| [GDX-073](../implementation/13-build-git-upgrades.md#gdx-073) | Build a sealed Go dependency manifest |
| [GDX-074](../implementation/13-build-git-upgrades.md#gdx-074) | Implement generation-aware Git projection |
| [GDX-075](../implementation/13-build-git-upgrades.md#gdx-075) | Define multi-ref and index coordination |
| [GDX-076](../implementation/13-build-git-upgrades.md#gdx-076) | Implement version-set compatibility checks |
| [GDX-077](../implementation/13-build-git-upgrades.md#gdx-077) | Implement fenced activation and rollback selection |
| [GDX-078](../implementation/13-build-git-upgrades.md#gdx-078) | Prove clean-host restoration closure |
| [GDX-079](../implementation/14-policy-context-observability.md#gdx-079) | Implement bounded receipt-bearing policy evaluation |
| [GDX-080](../implementation/14-policy-context-observability.md#gdx-080) | Implement authority-checked policy amendments |
| [GDX-081](../implementation/14-policy-context-observability.md#gdx-081) | Implement inspectable context manifests |
| [GDX-082](../implementation/14-policy-context-observability.md#gdx-082) | Implement obligation-preserving compaction |
| [GDX-083](../implementation/14-policy-context-observability.md#gdx-083) | Implement evidence-aware replanning and docs gates |
| [GDX-084](../implementation/14-policy-context-observability.md#gdx-084) | Separate durable audit from sampled telemetry |
