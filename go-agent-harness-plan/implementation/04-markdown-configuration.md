# Markdown and configuration ASTs

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Qualify Goldmark and goccy YAML; port only demonstrated gaps; implement managed document semantics.

**API surface to qualify:** Goldmark native AST/CST and extension hooks; pinned markdown-it rules/plugins as reference; goccy lexer/parser/AST; source patch engine shared at byte level only.

## Proposed design

Freeze a dialect manifest before comparison: parser/version, enabled rules, plugin order/options, front matter policy, raw HTML policy, reference resolution, custom task/plan syntax and renderer. The corpus compares structure and intended behavior, not only rendered HTML. Two parsers can produce identical HTML while losing different delimiter or provenance details.

Build a field-coverage ledger with four outcomes: directly exposed, derivable from retained source with a specified algorithm, missing and requiring a patch/extension, or unsupported. Each field has a native type, source span policy, edit operation and round-trip fixture. Delimiter records preserve marker spelling and exact source segments. Semantic links are separate typed edges with target revision, unresolved status and visibility; changing a link definition invalidates its consumers even if their source bytes do not change.

Markdown-it remains a behavior/ecosystem reference [G09](https://github.com/markdown-it/markdown-it), not an assumed perfect lossless CST. Inspect required plugins individually. If Goldmark lacks a required construct, first implement an extension or a narrowly scoped source-field patch. A port record includes upstream commit/license, parser precedence and delimiter interaction tests, exported schema and update responsibility. A Node/browser provider remains a legitimate reference route during qualification.

Configuration files also belong in the semantic object model. goccy/go-yaml [G81](https://github.com/goccy/go-yaml) is a candidate with tokenizer/parser facilities, but project acceptance is stricter than ordinary decode/encode. Preserve anchors, aliases, tags, comments, key order, scalar style and document boundaries. Alias expansion is a derived query with cycle/size bounds; the editable source keeps aliases as aliases. Duplicate keys and schema-specific scalar typing require an explicit dialect policy. Modifying configuration can invalidate entire build/query universes.

Documentation completion operates on typed obligations: public contract changed, affected docs identified, examples regenerated or checked, evidence attached, reviewed exception if allowed. Markdown is the required inspectable form; correctness and authority are not inferred from a heading or unchecked prose claim.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-019

**Define a parser-field coverage ledger** — status: open.

**Entry prerequisites:** [GO-MD-02](../backlog/md.md#go-md-02), [GO-LNG-11](../backlog/lng.md#go-lng-11).

**Implementation work:**

- [ ] Enumerate required Markdown node fields, delimiters, trivia and extension behavior against pinned native schemas.
- [ ] Classify direct, source-derived, patch-required and unsupported fields with one executable fixture per case.

**Failure cases to exercise:** Entities with equal rendered text, repeated headings, malformed fences, plugin precedence.

**Acceptance gate:**

- [ ] No required field disappears behind a generic node or HTML-equivalence comparison.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G08 — Goldmark v2](https://github.com/yuin/goldmark): primary documentation inspected.
- [G09 — markdown-it](https://github.com/markdown-it/markdown-it): search-discovery; deeper qualification open.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-020

**Build the Markdown differential corpus** — status: open.

**Entry prerequisites:** [GO-MD-01](../backlog/md.md#go-md-01), [GO-MD-10](../backlog/md.md#go-md-10).

**Implementation work:**

- [ ] Pin markdown-it and required plugin versions and record their exact options/rule order.
- [ ] Compare parse structure, source ranges and controlled edits with Goldmark while preserving intentional dialect differences.

**Failure cases to exercise:** Different list tightness, escaped delimiters, reference labels, raw HTML boundaries.

**Acceptance gate:**

- [ ] Every mismatch is classified and blocks only the corresponding declared capability, with no silently skipped fixture.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G08 — Goldmark v2](https://github.com/yuin/goldmark): primary documentation inspected.
- [G09 — markdown-it](https://github.com/markdown-it/markdown-it): search-discovery; deeper qualification open.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-021

**Implement block lineage and source patches** — status: open.

**Entry prerequisites:** [GO-MD-03](../backlog/md.md#go-md-03), [GO-IDN-02](../backlog/idn.md#go-idn-02), [GDX-019](../implementation/04-markdown-configuration.md#gdx-019).

**Implementation work:**

- [ ] Give documents durable block identities with explicit move/copy/split/merge operations and source preimages.
- [ ] Apply local source patches or a declared renderer fallback, then recompute links and correspondence.

**Failure cases to exercise:** Duplicate content, split paragraph, moved task block, whole-document printer drift.

**Acceptance gate:**

- [ ] Reordering identical list items or headings cannot retarget a pending edit by text similarity alone.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G08 — Goldmark v2](https://github.com/yuin/goldmark): primary documentation inspected.
- [G09 — markdown-it](https://github.com/markdown-it/markdown-it): search-discovery; deeper qualification open.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-022

**Create a narrow parser-port procedure** — status: open.

**Entry prerequisites:** [GO-MD-02](../backlog/md.md#go-md-02), [GEX-06](../backlog/go-specific.md#gex-06), [GDX-019](../implementation/04-markdown-configuration.md#gdx-019), [GDX-020](../implementation/04-markdown-configuration.md#gdx-020).

**Implementation work:**

- [ ] For each missing dialect feature, record upstream grammar/algorithm, license, dependency interactions and maintenance owner.
- [ ] Prefer extension hooks or a small maintained patch; retain reference output and upstream regression fixtures.

**Failure cases to exercise:** Plugin depends on Node APIs, delimiter interactions, changed native schema, unsupported printer case.

**Acceptance gate:**

- [ ] A port is accepted only with full required behavior and a documented upgrade strategy.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G08 — Goldmark v2](https://github.com/yuin/goldmark): primary documentation inspected.
- [G09 — markdown-it](https://github.com/markdown-it/markdown-it): search-discovery; deeper qualification open.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-023

**Implement YAML native-field preservation** — status: open.

**Entry prerequisites:** [GO-LNG-04](../backlog/lng.md#go-lng-04), [GO-QRY-02](../backlog/qry.md#go-qry-02).

**Implementation work:**

- [ ] Export token/AST structure, anchors/aliases, tags, document separators and source styles without normalizing them away.
- [ ] Keep derived alias expansion separate, bounded and receipt-bearing; configure duplicate-key and scalar-typing policy.

**Failure cases to exercise:** Alias cycles, merge keys, duplicate keys, multi-document stream, folded/literal scalar changes.

**Acceptance gate:**

- [ ] Editing one configuration value preserves unrelated source and detects alias-dependent invalidation.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G81 — goccy/go-yaml](https://github.com/goccy/go-yaml): primary API documentation inspected.

**Inherited theoretical basis:** [P05 — Adapton: Composable, Demand-Driven Incremental Computation](https://www.cs.umd.edu/~mwh/papers/adapton-submit.pdf), [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-024

**Bind documentation gates to semantic change** — status: open.

**Entry prerequisites:** [GO-MD-05](../backlog/md.md#go-md-05), [GO-PLN-06](../backlog/pln.md#go-pln-06), [GDX-021](../implementation/04-markdown-configuration.md#gdx-021), [GDX-083](../implementation/14-policy-context-observability.md#gdx-083).

**Implementation work:**

- [ ] Generate documentation obligations from changed descriptors and typed dependency queries.
- [ ] Validate linked examples and record explicit reviewed exceptions against exact contract/doc revisions.

**Failure cases to exercise:** Reworded heading hiding obligation, stale embedded code, configuration change invalidating examples.

**Acceptance gate:**

- [ ] A checked Markdown task cannot satisfy a missing example or stale public-interface explanation.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G08 — Goldmark v2](https://github.com/yuin/goldmark): primary documentation inspected.
- [G09 — markdown-it](https://github.com/markdown-it/markdown-it): search-discovery; deeper qualification open.
- [G81 — goccy/go-yaml](https://github.com/goccy/go-yaml): primary API documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P13 — SHOP2: An HTN Planning System](https://www.cs.umd.edu/~nau/papers/nau2003shop2.pdf), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
