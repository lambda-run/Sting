# Markdown documents and semantic retrieval

10 Go counterparts; all implementation work remains open.

## Workstream contract

Freeze document dialect and extension schemas independently of renderer output. Preserve raw source alongside complete native node fields. Goldmark selection remains conditional on the required markdown-it fixture comparison; any missing behavior gets a port/extension decision. Knowledge nodes retain origin, visibility and revision-specific correspondence. Rendering and indexing are disposable projections, not policy authority.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-MD-01

**Define Markdown document classes and dialect.**

Status: **open**. Route: Goldmark candidate plus custom source/edit/knowledge layer.

C trace: `MD-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Require Markdown for persisted human-readable plans, task descriptions, specifications, API and architecture documentation, decisions, runbooks, handoffs, memory summaries, and result reports. Define concise per-kind contracts and a pinned CommonMark-based dialect with explicitly selected table/task-list extensions. Specify UTF-8, link/anchor conventions, fences, raw HTML policy, and where typed metadata lives. Keep C, machine envelopes, and binary payloads in their native representations with graph references.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define Go schemas for policy, plan, task, design, evidence and ordinary Markdown classes.
- [ ] Specify front matter, links, tables, code fences, inline HTML and extension versioning.

Acceptance evidence to produce:

- [ ] A document class cannot be changed merely by editing its heading text.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MD-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G09](../research/package-catalog.md), [G47](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P09, P10, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MD-02

**Evaluate Markdown tooling against the rich editing contract.**

Status: **open**. Route: Goldmark candidate plus custom source/edit/knowledge layer.

C trace: `MD-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Inventory the full pinned markdown-it core and the required extension/plugin APIs as the functional reference for block/inline inspection, attributes, links, rule ordering, extension nodes, and transformations. Compare actual markdown-it in a controlled JS worker, an embedded QuickJS profile, and MD4C/cmark plus a harness-owned typed layer. A C parser alone does not establish equivalent tooling. Pin versions/licenses and measure the whole adapter's native/browser size, parse/edit time, memory, node fidelity, and source preservation; Track every required extension/operation and its evidence; a backend with gaps remains incomplete against the contract.

Prerequisites: `GO-MD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build a field-by-field Goldmark/native-source fixture inventory against pinned markdown-it plugins.
- [ ] Classify every gap as extension, source metadata, printer, upstream patch or worker fallback.

Acceptance evidence to produce:

- [ ] The report identifies unsupported fields explicitly and includes malformed intermediate documents.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MD-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G09](../research/package-catalog.md), [G47](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P09, P10, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MD-03

**Preserve source and establish node identity.**

Status: **open**. Route: Goldmark candidate plus custom source/edit/knowledge layer.

C trace: `MD-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Retain exact source bytes alongside a typed parsed tree with ordered children and verified source ranges where supported; parser output alone need not preserve original formatting. Distinguish document ID, document revision, logical block ID, node revision, and parser-local node location. Define move/copy/split/merge/delete identity rules, duplicate headings, and ambiguous matches. Structured edits preserve unaffected bytes and reparse the resulting document; full reparsing is the correctness baseline before incremental optimization. Make inline constructs and their named fields addressable as well as blocks: link label/destination/title, emphasis contents, list-item metadata, fence info and body, and plugin-defined nodes where supported. Use generation-checked handles for fine-grained access and durable identities where referenced; distinguish that granularity from the persistence cost of independently storing every token. Preserve full block, inline, attribute, delimiter, source-spelling, and extension detail in the document representation. Compact or lazy views must retain lossless access; a simplified document outline is only a derived index.

Prerequisites: `GO-MD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Retain source chunks, token/trivia spans and revision-local parser IDs behind durable lineage references.
- [ ] Implement move/copy/split correspondence with ambiguous-match outcomes.

Acceptance evidence to produce:

- [ ] Duplicated headings and moved list items do not collapse into one persistent identity.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MD-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G09](../research/package-catalog.md), [G47](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P09, P10, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MD-04

**Build the typed knowledge and code graph.**

Status: **open**. Route: Goldmark candidate plus custom source/edit/knowledge layer.

C trace: `MD-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Connect Markdown sections, task items, decisions, examples, and claims to REV tasks/plans, C symbols/contracts, artifacts, tests, and evidence. Specify edge type, source/target revision, author/extractor, extraction version, and validation state; unresolved links remain explicit. Resolve convenient live references to pinned targets for attempts and publication. Separate containment/reference graphs from execution dependencies, and expose bounded forward/reverse impact queries through the broker. Use LNG's shared facts and exact source maps to extend links beyond C, including fenced examples and generated bindings. Preserve language-specific node kinds and distinguish a snippet from a complete compilable module.

Prerequisites: `GO-MD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Extract typed links among documents, symbols, tasks, evidence and unresolved references.
- [ ] Record scope/configuration and dependency receipts for resolved and missing links.

Acceptance evidence to produce:

- [ ] Adding a previously absent target invalidates the appropriate unresolved-link query.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MD-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G09](../research/package-catalog.md), [G47](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P09, P10, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MD-05

**Enforce documentation through prompts tools and transitions.**

Status: **open**. Route: Goldmark candidate plus custom source/edit/knowledge layer.

C trace: `MD-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Version prompts and templates that request the appropriate Markdown document kind and concise change rationale. Tool schemas require Markdown content and revision references; broker validation checks required sections, metadata, supported constructs, resolvable typed references, permissions, and limits. CommonMark accepts arbitrary character sequences, so parse success alone cannot enforce a useful document. Keep incomplete drafts private, return targeted diagnostics with bounded repair attempts, and reject the applicable completion/publication request when required documentation evidence is absent.

Prerequisites: `GO-MD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Add prompt templates that enumerate required documentation objects and broker transition validators.
- [ ] Prevent raw-file tools from bypassing protected document-class operations.

Acceptance evidence to produce:

- [ ] A model claiming documentation is complete cannot bypass missing structured evidence.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MD-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G09](../research/package-catalog.md), [G47](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P09, P10, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MD-06

**Implement structural document editing and conflict handling.**

Status: **open**. Route: Goldmark candidate plus custom source/edit/knowledge layer.

C trace: `MD-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Provide read_node, insert, replace, move, delete, and link operations carrying expected node/document revisions and authenticated authority. Publish through REV/OBJ transactions and MSG replies. Detect interactions through list structure, fences, shared reference definitions, heading context, and typed links; reparse and validate the combined candidate before accepting concurrent edits. Whole-document import is an explicit proposal, and task-checkbox edits invoke task-state operations rather than forging completion evidence.

Prerequisites: `GO-MD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement structural operations on headings, paragraphs, links, lists and code regions with preimages.
- [ ] Rebase selectors and validate scope/link effects before printing the combined candidate.

Acceptance evidence to produce:

- [ ] Two edits to different Markdown fields still conflict when one changes the other's reference target.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MD-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G09](../research/package-catalog.md), [G47](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P09, P10, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MD-07

**Require documentation maintenance for relevant changes.**

Status: **open**. Route: Goldmark candidate plus custom source/edit/knowledge layer.

C trace: `MD-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define which API, contract, architecture, configuration, behavior, and task-criteria changes require an update, regeneration, or recorded no-impact decision under a versioned policy. Use declared links and compiler evidence to locate potentially affected prose, while acknowledging incomplete coverage. Bind documentation validity to the code/task/evaluator snapshot; publish coupled changes together where required. Evaluate content and examples against evidence instead of rewarding extra words or merely touching a file. Documentation exceptions and policy changes follow their existing authority rules.

Prerequisites: `GO-MD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Map public-contract changes to documentation dependencies and required update evidence.
- [ ] Define a reviewed no-change rationale as a revisioned exception rather than an implicit skip.

Acceptance evidence to produce:

- [ ] Signature changes cannot publish with stale mandatory examples unless policy explicitly permits it.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MD-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G09](../research/package-catalog.md), [G47](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P09, P10, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MD-08

**Implement revision-aware retrieval over nodes.**

Status: **open**. Route: Goldmark candidate plus custom source/edit/knowledge layer.

C trace: `MD-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Establish a lexical and typed graph-query baseline, then evaluate optional embeddings and reranking with measured relevance and footprint. Chunk by meaningful blocks/sections, carrying heading context, source ranges, node identity, document revision, and parser/chunker/index versions. Pin embedding model and input context if enabled; changes to inherited headings or links can invalidate a chunk even when its body is unchanged. Apply access and snapshot filters throughout candidate retrieval and graph expansion, bound traversal, and return exact supporting nodes with freshness/provenance. Publish complete index generations and surface lag or use a correct fallback. Include supported language structure and provider provenance in code retrieval; results retain whether a relationship is syntactic, semantically resolved, inferred, or stale.

Prerequisites: `GO-MD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Index lexical text and typed graph facts under snapshot and visibility watermarks.
- [ ] Include query coverage and omitted-node reasons in retrieval results.

Acceptance evidence to produce:

- [ ] An incomplete or unauthorized index cannot produce an authoritative no-document answer.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MD-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G09](../research/package-catalog.md), [G47](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P09, P10, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MD-09

**Expose portable document views and safe rendering.**

Status: **open**. Route: Goldmark candidate plus custom source/edit/knowledge layer.

C trace: `MD-09`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use the same dialect and parser contract for native and browser workflows; expose outline, node diff, dependencies, documentation status, and search evidence. Export valid Markdown tied to a snapshot and import edits through the broker, preserving source fidelity and identity rules. Keep rendered HTML, Markdown file projections, and search indexes nonauthoritative. Disable or sanitize executable HTML/unsafe URLs, treat retrieved text as data, and require separate capability-checked actions to fetch resources or run fenced examples.

Prerequisites: `GO-MD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Separate native source export, sanitized HTML and browser node inspection APIs.
- [ ] Keep raw HTML/URL policy outside semantic parsing and preserve source provenance in rendered links.

Acceptance evidence to produce:

- [ ] Script-bearing Markdown stays inert in views and its source remains inspectable.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MD-09`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G09](../research/package-catalog.md), [G47](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P09, P10, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-MD-10

**Validate document correctness search and footprint.**

Status: **open**. Route: Goldmark candidate plus custom source/edit/knowledge layer.

C trace: `MD-10`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Run dialect conformance and native/Wasm parity fixtures, source-preservation checks, malformed-contract and missing-documentation cases, node-move/copy and concurrent-edit races, deleted/stale links, changed reference definitions, parser upgrades, and interrupted index publication. Bound hostile nesting and resource use; verify retrieval permissions and snapshot consistency. Measure retrieval quality on representative questions plus parse/index/update latency and memory/disk growth. Demonstrate a code change that identifies affected prose, requires its review/update, and retrieves the exact accepted evidence.

Prerequisites: `GO-MD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Measure parse/edit/print/search on complete dialect and large-history fixtures.
- [ ] Test Unicode offsets, line endings, concurrent readers and retained source buffers.

Acceptance evidence to produce:

- [ ] Report bytes per source byte and round-trip/edit failures without pruning difficult fixtures.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-MD-10`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G08](../research/package-catalog.md), [G09](../research/package-catalog.md), [G47](../research/package-catalog.md), [G52](../research/package-catalog.md).
Inherited theory: P09, P10, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

