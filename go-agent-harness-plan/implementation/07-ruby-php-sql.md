# Ruby, PHP and SQL: rich syntax with honest semantic limits

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Use Prism, PHP-Parser and PostgreSQL parser routes; build environment-aware facts and safe edits separately.

**API surface to qualify:** Prism parse/parse_lex/comments/serialization; PHP-Parser traversers and format-preserving printing; pg_query_go native PostgreSQL parse trees.

## Proposed design

These providers illustrate why rich syntax and semantic certainty need separate contracts. Each can expose much more than a generic tree outline, while runtime language behavior or database catalogs determine facts that parsing alone cannot establish.

Ruby/Prism [G80](https://ruby.github.io/prism/rb/Prism.html): preserve AST, tokens, comments, encodings, diagnostics and source-backed serialization version. A Ruby worker is the first integration route; a direct native binding is an optional measured alternative with an ownership sheet. Dynamic method definitions, refinements, metaprogramming and runtime loading produce conditional/unknown semantic facts. A search returning no syntactic call sites cannot certify no runtime callers. Runtime observations are evidence about an observed execution, not universal completeness.

PHP [G79](https://github.com/nikic/PHP-Parser): retain selected language version, native node attributes, comments/tokens, partial-parse diagnostics and original printer metadata. Separate namespace/name resolution from type and dynamic-call analysis. Composer/autoload manifests, generated classes, includes and analyzer configuration are query inputs. A pretty-printer's ability to preserve some edits is a capability to test per recipe, not an unconditional byte-preservation guarantee.

SQL/PostgreSQL [G82](https://github.com/pganalyze/pg_query_go): preserve the parser's full selected schema and original source/token spans. Do not treat PostgreSQL grammar as Turso/SQLite grammar. Semantic resolution additionally needs catalog snapshot, search_path, roles/visibility, extensions, parameter types and dialect/server version. Function/operator overloads, implicit casts, dynamic SQL and triggers affect impact. Acquiring catalog metadata is an authorized read operation; it must not execute supplied statements merely to understand them.

Schema migrations and query rewrites have database effects beyond AST mutation. Model them as proposed source changes plus an explicit external migration operation with its own preconditions, backup/rollback limits and settlement. Never run a generated migration because a SQL parser accepted it. For local harness metadata SQL, use the selected engine dialect and a separate internal schema migration protocol.

Full logical detail remains available even where semantics are unknown. The query engine returns the uncertainty and covered environment rather than flattening away difficult constructs.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-037

**Build a Prism source-preserving provider** — status: open.

**Entry prerequisites:** [GO-LNG-07](../backlog/lng.md#go-lng-07), [GO-MEM-06](../backlog/mem.md#go-mem-06).

**Implementation work:**

- [ ] Export AST, tokens, comments, source encoding and diagnostics from a pinned Prism API/serialization version.
- [ ] Compare Ruby-worker and native-binding deployment/ownership costs using the same source corpus.

**Failure cases to exercise:** Invalid encoding, heredoc, partial syntax, changed serialized node schema.

**Acceptance gate:**

- [ ] Required syntax fields and original source survive round-trip without treating serialization as a stable cross-version format.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G80 — Ruby Prism API](https://ruby.github.io/prism/rb/Prism.html): primary API documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P23 — Kitsune: Efficient, General-purpose Dynamic Software Updating for C](https://www.cs.umd.edu/~mwh/papers/kitsune.pdf), [P24 — Online, Asynchronous Schema Change in F1](https://www.vldb.org/pvldb/vol6/p1045-rae.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-038

**Model Ruby dynamic semantic evidence** — status: open.

**Entry prerequisites:** [GO-QRY-01](../backlog/qry.md#go-qry-01), [GO-CTR-07](../backlog/ctr.md#go-ctr-07), [GDX-037](../implementation/07-ruby-php-sql.md#gdx-037), [GDX-043](../implementation/08-query-receipt-engine.md#gdx-043).

**Implementation work:**

- [ ] Define syntactic references, inferred resolution and observed runtime bindings as separate fact kinds.
- [ ] Capture environment/load inputs and conservative unknown effects for metaprogramming and refinements.

**Failure cases to exercise:** define_method, method_missing, runtime require, changing refinement scope.

**Acceptance gate:**

- [ ] No-caller or safe-rename claims are rejected when dynamic coverage is insufficient.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G80 — Ruby Prism API](https://ruby.github.io/prism/rb/Prism.html): primary API documentation inspected.

**Inherited theoretical basis:** [P05 — Adapton: Composable, Demand-Driven Incremental Computation](https://www.cs.umd.edu/~mwh/papers/adapton-submit.pdf), [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P08 — Differential Dataflow](https://www.cidrdb.org/cidr2013/Papers/CIDR13_Paper111.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P17 — Hazard Pointers: Safe Memory Reclamation for Lock-Free Objects](https://www.cs.otago.ac.nz/cosc440/readings/hazard-pointers.pdf), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-039

**Build a PHP syntax/edit worker** — status: open.

**Entry prerequisites:** [GO-LNG-09](../backlog/lng.md#go-lng-09), [GO-LNG-11](../backlog/lng.md#go-lng-11).

**Implementation work:**

- [ ] Pin parser/runtime language versions and preserve node attributes, source tokens and printer metadata.
- [ ] Validate recipe-specific formatting preservation and retain explicit partial-parse status.

**Failure cases to exercise:** Dynamic include, comments on moved nodes, syntax-version mismatch, printer fallback.

**Acceptance gate:**

- [ ] An edit either preserves promised regions or expands its write set and evidence requirements.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G79 — PHP-Parser](https://github.com/nikic/PHP-Parser): primary API documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-040

**Add PHP environment and semantic adapter** — status: open.

**Entry prerequisites:** [GO-CMP-02](../backlog/cmp.md#go-cmp-02), [GO-IDN-03](../backlog/idn.md#go-idn-03), [GDX-039](../implementation/07-ruby-php-sql.md#gdx-039), [GDX-043](../implementation/08-query-receipt-engine.md#gdx-043).

**Implementation work:**

- [ ] Record Composer/autoload/include configuration and select a separately qualified semantic analysis route.
- [ ] Map analyzer symbols to native source occurrences with unknown/conditional results where runtime behavior is dynamic.

**Failure cases to exercise:** Autoload change, generated class, magic method, stale analyzer configuration.

**Acceptance gate:**

- [ ] Namespace resolution alone cannot certify complete type or call-graph knowledge.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G79 — PHP-Parser](https://github.com/nikic/PHP-Parser): primary API documentation inspected.

**Inherited theoretical basis:** [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P31 — Finding and Understanding Bugs in C Compilers](https://users.cs.utah.edu/~regehr/papers/pldi11-preprint.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-041

**Build a PostgreSQL dialect provider** — status: open.

**Entry prerequisites:** [GO-LNG-02](../backlog/lng.md#go-lng-02), [GO-LNG-07](../backlog/lng.md#go-lng-07).

**Implementation work:**

- [ ] Export the full pinned PostgreSQL parse schema through pg_query_go or a native worker, retaining original tokens/source.
- [ ] Add catalog/search-path/role/extension/parameter-type manifests for semantic resolution.

**Failure cases to exercise:** Dialect mismatch, overloaded function, missing catalog, quoted-name normalization.

**Acceptance gate:**

- [ ] PostgreSQL syntax is never silently reused for Turso metadata SQL or another dialect.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G82 — pg_query_go](https://github.com/pganalyze/pg_query_go): primary API documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-042

**Separate SQL edits from migration effects** — status: open.

**Entry prerequisites:** [GO-XFM-01](../backlog/xfm.md#go-xfm-01), [GO-OPS-03](../backlog/ops.md#go-ops-03), [GDX-041](../implementation/07-ruby-php-sql.md#gdx-041), [GDX-057](../implementation/10-model-tools-schemas.md#gdx-057), [GDX-060](../implementation/10-model-tools-schemas.md#gdx-060).

**Implementation work:**

- [ ] Represent schema/query edits as transformation proposals and actual migration execution as a separately authorized operation.
- [ ] Specify catalog preconditions, effect intent, backup closure and uncertain-outcome reconciliation before dispatch.

**Failure cases to exercise:** Implicit commit behavior, dynamic SQL, trigger effects, partial external migration.

**Acceptance gate:**

- [ ] Parse success cannot trigger a migration, and a lost response cannot cause an unqualified repeat.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G82 — pg_query_go](https://github.com/pganalyze/pg_query_go): primary API documentation inspected.
- [G66 — database/sql lifecycle API](https://pkg.go.dev/database/sql): primary API documentation inspected.
- [G67 — Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): pinned implementation sections inspected.

**Inherited theoretical basis:** [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
