# Go syntax, types, SSA and structural editing

## Required representations

Preserve original bytes, scanner tokens, comments/directives, `go/ast` structure, `go/types` identities and information, package/import graph, analysis SSA, diagnostics and build evidence. These are related representations, not one interchangeable tree. Keep compiler optimization IR as a separately versioned optional provider; do not label x/tools SSA as the exact IR that generated a binary.

The Go adapter is new scope beyond retaining C as an analyzed language. It should inspect and safely modify its own Go source, but the evaluator and activation supervisor retain separate authority.

## Configuration closure

The analysis identity includes source snapshot; Go toolchain; GOOS/GOARCH and architecture feature settings; build tags; cgo mode; module/workspace files; replacements; vendor mode; selected dependencies and checksums; overlays; tests and external-test packages; relevant environment; build driver; generated files; and parser/type-checker options. Local replacements and symlinks must resolve through the managed workspace policy.

Use go/packages [G05] as the project-loading candidate. Capture any build-driver subprocess and dependency request. Disable implicit dependency downloads for hermetic analysis. Missing modules return explicit partial results with dependency diagnostics. An overlay must cover every intended managed file, including build metadata where supported; unsupported overlay behavior requires controlled materialization rather than reading a mutable worktree.

## Syntax/source layer

Assign every file a stable logical identity and immutable byte revision. `token.Pos` belongs to a particular file set and is never a persistent node ID. Record exact byte spans, comment groups, directive attachment, delimiter tokens, literal spelling, semicolon insertion boundaries and invalid/recovered syntax. Preserve build constraints, `//go:embed`, `//go:generate`, line directives, cgo preambles and compiler directives as semantically significant where applicable.

Qualify dst [G07] for edits that benefit from attached decorations. Keep native go/ast and dst node correspondences, and preserve original source chunks. Neither formatting nor AST reconstruction should silently rewrite an entire file when the operation promises a local edit. A formatting operation is a separate explicit transformation with its own declared effect and formatter version.

## Type and symbol layer

Export declarations, uses, selections, scopes, implicit objects, instantiated types, generic parameters/constraints, method sets, assignability/conversion facts and type errors. Bind every fact to the same package universe and toolchain configuration. Do not compare `types.Object` pointers from separate loads as persistent identity. Package IDs for test variants and vendored/replaced modules need explicit mapping.

Name resolution queries carry scope membership receipts, including absent declarations. An exported-name rename must inspect package clients and build configurations covered by the operation. If coverage excludes some tags or platforms, the operation cannot claim global safety without an explicit narrower acceptance policy.

## SSA and runtime correspondence

Capture SSA function/block/instruction IDs within a provider snapshot, source spans, def-use edges and call targets with completeness labels. Dynamic dispatch, reflection, unsafe operations, plugins, assembly and cgo require conservative unknown effects where precise analysis is unavailable. Record which analysis algorithm generated call edges; a missing edge is not proof of absence.

For debugging, connect build ID, source revision, toolchain/options, line tables and stack evidence. Compiler-generated instructions and inlining produce many-to-many mappings. Preserve ambiguity rather than assigning each runtime event to a single convenient AST node.

## Editing protocol

An edit recipe declares semantic intent, selected node lineage, positive and negative reads, source preimages, writes, effects, invalidated analyses and required evidence. Steps are: build candidate against a pinned snapshot; resolve structural selectors; apply typed changes; patch source or invoke an explicit renderer; reparse; type-check affected closure; validate combined candidate; attach documentation and test evidence; submit conditional publication.

Initial recipes: rename local/package symbol; move declaration with import repair; extract function; change signature with caller migration; add actor-frame state; update capability descriptor; change documentation for an interface. Each recipe must list unsupported cases rather than partially applying them.

Example: agent A moves a function to a package while agent B renames it. Text ranges may be disjoint. Reconciliation must recompute scope, import aliases, unexported access, method receiver legality and client calls on the combined candidate. A clean textual merge is insufficient.

## Generated durable frames

Start with handwritten tagged frames and explicit transitions. Later qualify an AST-based generator for a constrained actor DSL or annotated Go subset. Specify suspension points, captured locals, version migration and unsupported control flow. Do not promise arbitrary goroutine serialization. Generated code and generator version are build inputs and must be inspectable like handwritten source.

## Acceptance corpus

Include generics, interfaces, embedding, aliases, closures, build tags, tests, Unicode identifiers, mixed line endings, directive comments, cgo, generated files, incomplete source, assembly boundaries, local module replacements and large repositories. Test moves/copies/splits, parser upgrades, concurrent reads, cancellation and memory retention. Record every supported Go language/toolchain version instead of assuming the standard library's API compatibility implies identical analysis output.

## Deeper implementation work

The [revision-2 dossier](implementation/03-go-analysis-edit-engine.md) specifies API-level integration, state transitions, failure fixtures and additional open tasks for this area. Its current source observations qualify the proposed adapter; they do not constitute implemented behavior.
