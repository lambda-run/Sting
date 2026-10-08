# Go analysis snapshots and source-preserving edits

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Reuse Go AST/types/SSA and Cursor traversal; implement durable identity and edit validation.

**API surface to qualify:** go/packages.Load and overlays; go/token FileSet; go/types.Info; inspector.Cursor; dst decorator/restorer; go/format only for explicit formatting operations.

## Proposed design

Create an AnalysisUniverse identified by source snapshot, toolchain, package-loading configuration and provider schema. It owns loaded packages, file sets, type objects, cursors and SSA values. Nothing pointer-based leaves it as a durable ID. A provider lease exposes typed queries and full native field data. Map ephemeral occurrences into `(file revision, native schema, node index)` and then into harness lineage using accepted edit intent or qualified correspondence evidence.

The source layer is immutable bytes plus token/trivia records and an offset codec. Cursor can navigate Go AST efficiently [G74](https://pkg.go.dev/golang.org/x/tools/go/ast/inspector), but does not replace comments, directives, recovery gaps or original literal spelling. Store a preimage digest for each patch interval. A transformation produces non-overlapping original-coordinate patches; sort and validate intervals, then apply to a new byte buffer in one pass. Insertions at the same boundary need a declared ordering or conflict. Do not mutate the base buffer under other readers.

Semantic rename enumerates declarations and uses in the covered package universe, reads affected scope memberships, computes replacement candidates and records both positive and absence receipts. Reparse/retype the combined candidate. Renaming a public symbol without all clients/configurations available produces a narrower explicitly scoped result or an unmet acceptance gate. Import repair is part of the transformation, with its own collision reads.

Moves preserve comments/directives only under language-specific attachment rules. An import comment, build constraint or cgo preamble is not generic decorative trivia. A formatting fallback that touches more source must expand the write set and invalidate source-sensitive evidence. No-op parse/export/import and localized edits have separate tests.

Cross-snapshot memoization reuses durable facts whose receipts validate. It does not splice types.Object values from different loads into one type universe. Worker memory is bounded by leased universes; expiry drops references and reports remaining Go/native retention. The build driver runs against a sealed input closure so missing modules cannot silently be downloaded or read from a changing host workspace.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-013

**Implement AnalysisUniverse ownership** — status: open.

**Entry prerequisites:** [GEX-10](../backlog/go-specific.md#gex-10), [GEX-11](../backlog/go-specific.md#gex-11).

**Implementation work:**

- [ ] Define immutable universe manifests and leases owning package/type/FileSet/Cursor/SSA objects.
- [ ] Export only domain-tagged durable references or generation-scoped ephemeral handles; forbid cross-universe pointer comparisons.

**Failure cases to exercise:** Test-package variants, changed replace directive, stale Cursor, mixed type universe.

**Acceptance gate:**

- [ ] Repeated loads of the same package preserve justified lineage while incompatible configurations remain separate.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G05 — go/packages](https://pkg.go.dev/golang.org/x/tools/go/packages): primary documentation inspected.
- [G06 — go/ssa](https://pkg.go.dev/golang.org/x/tools/go/ssa): primary documentation inspected.
- [G74 — Go AST inspector Cursor API](https://pkg.go.dev/golang.org/x/tools/go/ast/inspector): primary API documentation inspected.

## GDX-014

**Build complete source/AST alignment** — status: open.

**Entry prerequisites:** [GEX-09](../backlog/go-specific.md#gex-09), [GEX-12](../backlog/go-specific.md#gex-12), [GDX-013](../implementation/03-go-analysis-edit-engine.md#gdx-013).

**Implementation work:**

- [ ] Join scanner tokens and comments with every required native AST field while retaining unrepresented byte regions.
- [ ] Produce coverage maps for directives, invalid syntax and zero-width/missing constructs; preserve byte/line coordinate conversions.

**Failure cases to exercise:** CRLF, Unicode, comments between tokens, recovered syntax, line directives.

**Acceptance gate:**

- [ ] Every source byte belongs to a retained source region and required native fields survive export.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G05 — go/packages](https://pkg.go.dev/golang.org/x/tools/go/packages): primary documentation inspected.
- [G07 — dave/dst](https://github.com/dave/dst): primary documentation inspected.
- [G74 — Go AST inspector Cursor API](https://pkg.go.dev/golang.org/x/tools/go/ast/inspector): primary API documentation inspected.

## GDX-015

**Implement preimage-checked patch application** — status: open.

**Entry prerequisites:** [GO-CMP-05](../backlog/cmp.md#go-cmp-05), [GO-XFM-01](../backlog/xfm.md#go-xfm-01), [GDX-014](../implementation/03-go-analysis-edit-engine.md#gdx-014).

**Implementation work:**

- [ ] Represent patches in base-revision byte coordinates with interval preimage digests and explicit insertion ordering.
- [ ] Validate bounds/overlap before one-pass application to new bytes, then reparse and attach new source mappings.

**Failure cases to exercise:** Same-offset insertions, UTF-8 split, stale preimage, renderer expanding changed region.

**Acceptance gate:**

- [ ] Stale or overlapping patches cannot partially modify accepted source, and untouched regions are byte-identical where promised.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G07 — dave/dst](https://github.com/dave/dst): primary documentation inspected.
- [G74 — Go AST inspector Cursor API](https://pkg.go.dev/golang.org/x/tools/go/ast/inspector): primary API documentation inspected.

**Inherited theoretical basis:** [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P31 — Finding and Understanding Bugs in C Compilers](https://users.cs.utah.edu/~regehr/papers/pldi11-preprint.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-016

**Implement receipt-bearing rename** — status: open.

**Entry prerequisites:** [GO-CMP-04](../backlog/cmp.md#go-cmp-04), [GO-QRY-03](../backlog/qry.md#go-qry-03), [GDX-015](../implementation/03-go-analysis-edit-engine.md#gdx-015), [GDX-044](../implementation/08-query-receipt-engine.md#gdx-044).

**Implementation work:**

- [ ] Resolve target declaration and covered uses, record scope membership reads, and detect collisions in destination scopes.
- [ ] Include imports, receiver/method relations and documented configuration coverage before validating the combined candidate.

**Failure cases to exercise:** New shadowing declaration, external client missing, alias collision, generic method use.

**Acceptance gate:**

- [ ] Rename catches shadowing/capture even when the colliding declaration was absent in the original node read set.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G05 — go/packages](https://pkg.go.dev/golang.org/x/tools/go/packages): primary documentation inspected.
- [G06 — go/ssa](https://pkg.go.dev/golang.org/x/tools/go/ssa): primary documentation inspected.
- [G74 — Go AST inspector Cursor API](https://pkg.go.dev/golang.org/x/tools/go/ast/inspector): primary API documentation inspected.

**Inherited theoretical basis:** [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P07 — Serializable Snapshot Isolation in PostgreSQL](https://arxiv.org/pdf/1208.4179), [P08 — Differential Dataflow](https://www.cidrdb.org/cidr2013/Papers/CIDR13_Paper111.pdf), [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P31 — Finding and Understanding Bugs in C Compilers](https://users.cs.utah.edu/~regehr/papers/pldi11-preprint.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-017

**Implement semantic move with directive policy** — status: open.

**Entry prerequisites:** [GO-CMP-05](../backlog/cmp.md#go-cmp-05), [GEX-12](../backlog/go-specific.md#gex-12), [GDX-015](../implementation/03-go-analysis-edit-engine.md#gdx-015), [GDX-016](../implementation/03-go-analysis-edit-engine.md#gdx-016).

**Implementation work:**

- [ ] Define attachment rules for comments, build constraints, cgo preambles and compiler directives before moving declarations.
- [ ] Compute destination imports/visibility changes and expand evidence to every affected package or reject unsupported movement.

**Failure cases to exercise:** Moving across tagged files, package-private access, import cycles, misplaced compiler directives.

**Acceptance gate:**

- [ ] A source-preserving move cannot silently change build inclusion, directive target or name resolution.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G05 — go/packages](https://pkg.go.dev/golang.org/x/tools/go/packages): primary documentation inspected.
- [G07 — dave/dst](https://github.com/dave/dst): primary documentation inspected.

**Inherited theoretical basis:** [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P31 — Finding and Understanding Bugs in C Compilers](https://users.cs.utah.edu/~regehr/papers/pldi11-preprint.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-018

**Bound analysis universes and cache reuse** — status: open.

**Entry prerequisites:** [GEX-16](../backlog/go-specific.md#gex-16), [GEX-25](../backlog/go-specific.md#gex-25), [GDX-013](../implementation/03-go-analysis-edit-engine.md#gdx-013), [GDX-045](../implementation/08-query-receipt-engine.md#gdx-045).

**Implementation work:**

- [ ] Charge retained package graphs and source buffers to leases and expire unused universes by explicit policy.
- [ ] Reuse semantic facts through validated receipts while rebuilding provider-local objects when required.

**Failure cases to exercise:** Tiny subslice retaining large source, stale package cache, cancelled indexing retaining FileSet.

**Acceptance gate:**

- [ ] Closing the final lease removes logical pins and measured retention stays within the declared cache budget.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G04 — Go GC guide](https://go.dev/doc/gc-guide): primary documentation inspected.
- [G05 — go/packages](https://pkg.go.dev/golang.org/x/tools/go/packages): primary documentation inspected.
- [G06 — go/ssa](https://pkg.go.dev/golang.org/x/tools/go/ssa): primary documentation inspected.
