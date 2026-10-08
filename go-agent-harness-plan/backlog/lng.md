# Multilanguage rich providers

12 Go counterparts; all implementation work remains open.

## Workstream contract

The shared protocol preserves native node kinds and all required fields rather than reducing every language to a common outline. Provider workers carry source/configuration snapshots, schema manifests, leases and completeness. Go-native, FFI, Wasm and sidecar routes must pass the same logical coverage contract, with explicit execution-profile differences.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-LNG-01

**Define the shared Go analysis port and C-compatible protocol.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Specify opaque generation-checked handles, ownership, allocation, errors, cancellation, budgets, asynchronous replies, source spans, and capability discovery. Distinguish syntax, structural extraction, symbol resolution, types, effects, transformations, validation, and IR. Let adapters expose namespaced extensions without flattening language semantics. Unsupported, partial, stale, and failed analysis are distinct results; no capability flag alone proves a specific analysis complete. Specify per-language node/field schemas, discriminants, optionality, list invariants, builders, visitors, parent/path navigation, and scope/binding hooks. Generate repetitive C interfaces and validation tables from versioned schema inputs where feasible; this does not generate parsing, semantic analysis, or correct printing automatically. Make a complete field-by-field and operation-by-operation inventory for each target language/version, including uncommon constructs, error nodes, syntax extensions, and mixed-language forms. Keep syntax completeness, source fidelity, tooling behavior, and semantic knowledge as separate dimensions. Every deliberate abstraction must retain access to the underlying detail.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define Go provider interfaces for schema discovery, field traversal, facts, transformations and leases.
- [ ] Preserve a C-compatible wire boundary for retained C providers and shared fixtures.

Acceptance evidence to produce:

- [ ] Unknown native fields survive export or cause explicit incompatibility, never silent dropping.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-LNG-02

**Specify versioned language packs.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Include language/dialect identity, grammar ABI and source revision, external scanner, query and extraction recipes, edit recipes, source-map rules, licenses, compatible hosts, provider dependencies, and fixture versions. Keep parser-generation tooling separate from shipped parser runtime requirements. Pin and verify pack provenance; candidate-supplied native code does not load into the authoritative broker. Pack updates invalidate affected analyses and follow the existing staged validation process. Include the rich node schema, supported visitor/transform APIs, plugin compatibility surface, emitter behavior, and reference fixtures. Unknown fields/variants must be retained opaquely or rejected explicitly, never silently dropped during conversion. Maintain a versioned completeness ledger linking every required construct and operation to implementation, tests, current gaps, and upstream changes. Backend limitations create pending work; they do not automatically redefine the contract.

Prerequisites: `GO-LNG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Create language-pack manifests containing grammar, schema, compiler, renderer, plugins and capabilities.
- [ ] Bind cached results and durable artifacts to the exact pack revision.

Acceptance evidence to produce:

- [ ] A provider update cannot reuse incompatible AST or query caches unnoticed.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-LNG-03

**Prototype rich JS tooling behind the Go provider interface.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Pin the needed markdown-it and Babel parser/types/traverse/generator packages and chosen plugins. Establish behavior in a reference worker, then test a bundled QuickJS embedding with a narrow host API, per-worker ownership, memory/time limits, and no broker-write access. QuickJS's distributed Babel build establishes feasibility of the route, not compatibility of these exact packages. Measure package/runtime/AST/bridge cost and bytecode portability constraints; isolate faults and account for all bundled code. Compare a bounded Tree-sitter syntax backend only against the capabilities it actually provides.

Prerequisites: `GO-LNG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build a Babel/Recast worker that exports full JS/TS structures through the Go provider protocol.
- [ ] Add semantic compiler correspondence and source-preserving edit fixtures before optimizing embedding.

Acceptance evidence to produce:

- [ ] The adapter handles required plugin nodes and invalid syntax without falling back to outlines.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-LNG-04

**Define shared graph facts and identity mappings.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Normalize only useful concepts such as file, declaration, reference, import, call site, contract, generated artifact, and documentation link; retain language-native node kind and provider payload. Record source/target revisions, configuration, producer, coverage, and whether a fact is syntactic, resolved, observed, or inferred. Names and byte ranges alone do not establish durable symbol identity. Represent FFI, schema-generated clients, and RPC relationships through explicit adapters/evidence rather than spelling matches. Keep the complete supported typed tree available behind the adapter; normalized graph facts are an index, not a replacement that discards operators, arguments, annotations, or extension fields. Named-field revisions can narrow edit conflicts, while semantic read/dependency sets still govern whether changes commute.

Prerequisites: `GO-LNG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define shared fact kinds while retaining provider-specific schemas and many-to-many relationships.
- [ ] Keep source, declaration, symbol, expansion and IR identities separate.

Acceptance evidence to produce:

- [ ] A generated symbol may map to multiple source occurrences without arbitrary collapse.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-LNG-05

**Schedule isolated reusable analysis workers.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Reuse bounded worker pools and caches keyed by compatible workspace, snapshot, language, and configuration; avoid one heavyweight language server per agent. Provide read-only input projections, controlled dependency access, request generation fences, deadlines, and restart recovery through ACT/MSG. Keep analysis outside open database transactions and isolate grammar scanners, plugins, macros, and build scripts as required by SEC. Denied project execution must produce explicit loss of analysis capability.

Prerequisites: `GO-LNG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement bounded reusable worker pools with snapshot leases and crash fences.
- [ ] Charge native memory and isolate build scripts/macros from ordinary parsing.

Acceptance evidence to produce:

- [ ] Killing one worker invalidates its ephemeral handles and leaves other snapshots consistent.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-LNG-06

**Build the language-server adapter.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Negotiate and pin the protocol/capabilities, map document identities and versions to harness revisions, and convert byte positions to the negotiated character encoding correctly. Bind requests to a consistent workspace/overlay generation; verify provider readiness and reject replies whose source context cannot be established. Convert returned edits into broker proposals, including file operations; server commands and apply-edit requests never bypass authority. Standard LSP operations supply only the information they expose, so full typed trees or IR need other adapters.

Prerequisites: `GO-LNG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Add LSP as an adjunct for diagnostics/navigation with negotiated capabilities and offset codecs.
- [ ] Mark facts unavailable through LSP and use rich provider APIs for full AST access.

Acceptance evidence to produce:

- [ ] LSP success cannot satisfy an unimplemented full-field export requirement.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-LNG-07

**Evaluate native rich syntax and semantic providers.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Compare Oxc's JS/TS AST, generated builders/visitors, and scope information through a purpose-built C ABI wrapper against the Babel reference operations. Treat schema conversion and plugin compatibility as separate work; no existing drop-in C binding is assumed. Evaluate syn/Rowan for distinct Rust syntax needs and LibCST for Python refactoring as workloads require. Keep ownership, arenas, exception/panic boundaries, provider dependencies, and unsupported nodes explicit. Use TypeScript or other compilers for deeper project semantics and optional SCIP indexes for navigation. Invalidate on configuration and dependency changes as well as source edits.

Prerequisites: `GO-LNG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Evaluate Go tools, current TypeScript APIs, Clang, rust-analyzer and LibCST against language-specific coverage.
- [ ] Choose helper, binding, fork or port with explicit maintenance and deployment evidence.

Acceptance evidence to produce:

- [ ] Each route has a rejected-alternatives record and a complete missing-capability list.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-LNG-08

**Support embedded languages and generated source.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Model Markdown fences, HTML scripts/styles, template regions, and selected embedded SQL as child analysis units with pinned host revisions and exact bidirectional mappings where possible. Handle indentation stripping, escapes, discontinuous ranges, and synthetic wrappers explicitly. A snippet may be syntactically useful but semantically incomplete. Map proposed edits back only when unambiguous; parse outer and inner documents again, and preserve generator provenance instead of editing derived output as its source of truth.

Prerequisites: `GO-LNG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Model embedded regions, generated files, macros and source maps as typed provenance graphs.
- [ ] Convert UTF-8/UTF-16/line offsets using tested per-revision maps.

Acceptance evidence to produce:

- [ ] An edit crossing a host/embedded-language boundary requires a valid composed transformation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-LNG-09

**Implement language-specific edit recipes and validation.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-09`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Begin with bounded structural operations and provider-assisted renames where supported. Each proposal carries exact source preconditions, observed dependencies, intended effects, recipe/provider revisions, and required checks. Reparse and run the applicable schema/type/build/test/contract validation on the combined candidate, then use TXN publication checks. Handle shadowing, overloads, macros, reflection, dynamic dispatch, and unknown dependencies conservatively; a successful parse does not prove the edit preserves behavior. Operate on named fields and validated language-specific structures. Preserve comments, whitespace, literal spelling, delimiters, and precedence where the chosen source-edit path promises it; code generation that reformats content must report that behavior. Invalidate or rebuild scope/binding metadata after transformations. AST-schema validity, source fidelity, and program behavior are distinct checks. Lossless inspection and unchanged-region preservation are required final capabilities. An explicit full-regeneration operation may reformat source, but its existence does not substitute for precise source-preserving edits.

Prerequisites: `GO-LNG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement recipes per language with preconditions, scope reads, source preimages and validation.
- [ ] Retain unsupported-case diagnostics instead of applying only easy parts.

Acceptance evidence to produce:

- [ ] Rename/move fixtures detect capture and configuration-dependent breakage.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-09`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-LNG-10

**Compare rich native and browser execution profiles.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-10`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Evaluate actual JS tooling in a native QuickJS-backed worker and a browser JS Worker reached through the C/Wasm host bridge; compare a same-engine Wasm profile or native C-ABI provider only when useful. Verify exact package, module, plugin, and host-API compatibility. Keep the C core and revision protocol stable across profiles; expose reduced capability when a provider is absent. Measure the entire bundle, runtime heap, live ASTs, bridge copies, startup, and concurrent workloads. If every implementation must be pure C, record the required port/development scope instead of relabeling an embedded JS or Rust dependency.

Prerequisites: `GO-LNG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build local-browser, browser-remote and native provider capability matrices.
- [ ] Test actual package closure and data-disclosure paths for each execution route.

Acceptance evidence to produce:

- [ ] Missing browser tooling is visible and cannot trigger an undeclared remote upload.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-10`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-LNG-11

**Define complete rich tooling acceptance coverage.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-11`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Inventory the full target Markdown and JS/TS syntax, fields, extensions, builders, visitors, path/scope APIs, transformations, and emission behaviors against pinned reference versions. Seed fixtures with links, fences, imports, destructuring, optional chaining, JSX, types, and binding-aware renames, then cover every inventory entry and meaningful interaction. Test lexical fidelity and semantics separately from tree equivalence. Report partial milestones accurately and keep missing capabilities open until implemented; apply the same complete-contract process to subsequent languages.

Prerequisites: `GO-LNG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Generate acceptance inventories from native schemas and hand-curated semantic cases.
- [ ] Include every required node/field plus edits, invalid input and configuration variants.

Acceptance evidence to produce:

- [ ] No language is marked complete with untested required schema fields.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-11`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-LNG-12

**Validate correctness concurrency and resource cost.**

Status: **open**. Route: Versioned Go protocol around native-rich providers.

C trace: `LNG-12`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Test incremental/full-parse equivalence, syntax errors, Unicode coordinate conversion, language and configuration changes, grammar upgrades, embedded mappings, stale server results, partial indexes, rename ambiguity, worker crashes, and cancellation. Verify semantic edits and concurrent conflicts against meaningful language fixtures; include AST/schema uncertainty in expected outcomes. Measure cold/warm parsing and semantic analysis, peak memory, disk/cache growth, rebuild time, and multi-agent contention on native and browser profiles. Compare pinned reference and candidate outputs for supported constructs without requiring unrelated AST formats to be byte-identical. Add unknown-node preservation, plugin/rule-order changes, invalid builder fields, stale visitor/path handles, shadowed names after transformation, minimal source edits, and cancellation inside hosted tooling. Measure end-to-end edits and AST bridge traffic, not parser speed alone. Tie validation to the completeness ledger: detect silently dropped fields, lossy adapter conversions, unsupported constructs disguised as complete support, and changed behavior across backend upgrades. Extend fixtures and differential checks across the full inventoried contract; a few successful demos cannot close coverage gaps.

Prerequisites: `GO-LNG-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Measure parse/query/edit latency, retained memory, worker concurrency and cancellation.
- [ ] Run provider upgrade and crash scenarios against pinned snapshots.

Acceptance evidence to produce:

- [ ] Performance results retain full fidelity and disclose remote/native runtime costs.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-LNG-12`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G11](../research/package-catalog.md), [G13](../research/package-catalog.md), [G14](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md).
Inherited theory: P09, P10, P11, P12 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

