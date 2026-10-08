# Multilanguage Tooling and Provider Strategy

Status: target capability and evaluation plan. No listed backend is adopted merely by appearing here. Exact versions, extension sets, compatibility and footprint require pinning and fixtures.

## Governing requirement

The user wants the detailed tooling experience associated with Babel and markdown-it ecosystems, exposed through the C harness with revisioned structural operations. Tree-sitter alone is not the definition of support. The harness must retain complete language-native representations and operation semantics, including provider-specific extensions selected for support.

Separate syntax representation, source-preserving editing, scope/binding services, type analysis, transformations and runtime/compiler evidence. A language server can supply valuable services without exposing the complete AST. A syntax library can be excellent without providing project semantics. Evaluate each dimension independently.

## Provider candidates from the discussion

| Language or role | Candidates to evaluate | Evaluation question |
| --- | --- | --- |
| JavaScript and TypeScript | Babel tooling, TypeScript services, optional Oxc adapter | Can all selected syntax, builders, traversal, bindings and transformations be exposed faithfully? |
| Markdown | markdown-it reference ecosystem; native alternatives or custom layers | Can the chosen implementation preserve source and expose required block, inline and extension structure? |
| Rust | syn, Rowan and compiler or rust-analyzer services as distinct layers | Which layer supplies syntax, losslessness, macros, types and project semantics? |
| Python | LibCST plus a separate semantic/type provider | Can refactoring preserve source while checking project-level bindings and types? |
| Go | Compiler tooling and gopls-style services to evaluate | What complete typed representation and transformation contract will be exposed? |
| General syntax fallback | Tree-sitter and selected grammars | Which precise syntax capabilities does it supply, and what remains elsewhere? |
| Interoperability | LSP and optional SCIP ingestion | Which versioned facts and edits can be imported with validated provenance? |

The user's dissatisfaction with a tool is a design signal to demand richer capabilities and inspectable behavior; it is not itself a benchmark or a proof that every use of that tool is unsuitable.

## Embedded JavaScript tooling proposal

Prototype an isolated QuickJS-backed worker that runs the actual selected JavaScript tooling modules. The purpose is to test whether existing rich ecosystems can satisfy the C-facing contract without rebuilding all of their functionality immediately.

Pin exact packages, module resolution, transpilation or bundling, runtime assumptions, plugins, memory limits and exception behavior. Verify every required module rather than assuming arbitrary Node.js packages work in an embedded engine. Measure complete engine plus library footprint, startup, cross-boundary serialization and operation latency. Native and browser hosts may use different worker implementations while sharing a versioned logical protocol.

## Native provider proposal

An Oxc-backed C-facing service would require an adapter whose ABI, ownership, error and schema contracts we define. Do not assume an existing drop-in C ABI or exact Babel compatibility. Differential tests must identify deliberate semantic differences and missing extension support.

Likewise, Rust syntax and tree substrates need semantic providers for capabilities beyond their own scope. The C harness should be able to compose these layers while preserving provider provenance. A convenient generic wrapper must not discard syntax fields, macro information or source details.

## Language pack manifest

Each pack identifies language/dialect versions, provider binaries, schemas, extension modules, source encodings, configuration discovery, semantic dependencies, available operations, validation recipes and host profiles. Include a machine-readable completeness ledger and human-readable Markdown description.

Requests carry exact source and project snapshots, provider generation, configuration, requested capability and budgets. Replies carry typed output, diagnostics, completeness, provenance and cancellation status. A worker restart invalidates ephemeral handles. Long-lived results are immutable objects with explicit schema and provider references.

## LSP and imported edits

Map document versions and position encodings carefully to exact source revisions. Imported workspace edits cross the same broker as direct AST operations. Commands that may execute tools need separate capability checks. A language-server edit is a proposal, not an authorization to mutate the backing store.

Handle stale documents, virtual files, multi-file edits and unsupported coordinate mappings explicitly. Keep the provider's evidence about rename or reference coverage; do not interpret a partial result as a complete dependency graph.

## Embedded and cross-language regions

Markdown fences, templates, JSX-like regions, generated code and schema-derived clients need region ownership and source maps. A delimiter edit can change parsing across a large region. Recompute relevant maps and dependencies before accepting edits based on old embedded-language identities.

Cross-language contracts need explicit schema or ABI evidence. Link an FFI call, generated RPC client or serialization layout through the actual build/configuration path, not a matching name heuristic.

## Acceptance and packaging

For every pack, test all selected node kinds and fields, extension modules, builders, traversals, source-preserving transformations, semantic queries, invalid input, concurrency, cancellation and stale handles. Native/browser differences are visible in the capability manifest.

Keep strict all-C, C-core with bundled providers, and C-core with external services as separate possible packaging profiles. The final choice is open. None may advertise complete support while silently omitting operations to fit a footprint target.

Related: [full-fidelity contract](07-full-fidelity-language-model.md), [Markdown](10-markdown-documentation-and-search.md), [browser profiles](18-browser-and-deployment-profiles.md), [references](24-references-and-comparisons.md).
