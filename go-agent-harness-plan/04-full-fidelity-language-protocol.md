# Full-fidelity language provider protocol

## A rich common envelope, not a reduced common tree

The common protocol describes identities, snapshots, source locations, schemas, capabilities, completeness, provenance and operations. Each language retains its complete native node vocabulary and field structure. Shared indexes expose useful cross-language facts without replacing those structures.

Each provider manifest identifies implementation digest, native library/toolchain versions, grammar/dialect/plugins, supported configurations, schema digest, renderer/editor versions, supported operations and known analysis limits. A request negotiates a required capability set. Failure to provide a required field or analysis is explicit `unsupported` or `incomplete`, not silently omitted success.

Use schema-generated descriptors for node kinds and fields: scalar, optional, ordered child, unordered relation, token/trivia span, provider extension and opaque payload. Unknown fields are retained or rejected according to schema policy. A Go struct that only represents familiar node kinds must not drop the rest during round-trip serialization.

## Identity domains

Distinct domains include source occurrence, syntax node in one parse, declaration occurrence, semantic entity under a configuration, expansion instance, generated source node, IR value/instruction and runtime evidence occurrence. Persistent logical lineage is assigned by the harness, not by pointer addresses or parser-local indexes.

Correspondence edges include exact-origin, expansion-of, generated-from, resolves-to, lowered-from, optimized-from, moved-from, copied-from and candidate-match. Each has source/target revisions, configuration predicate, evidence, confidence/ambiguity state and cardinality. Never choose one target merely because a UI expects a scalar.

Moves preserve logical identity only when the accepted transformation declares and validates that intent. Copies create new logical identity with derivation. Splits and merges create explicit lineage sets. Re-parsing unchanged content may reuse a correspondence after provider/schema validation; parser upgrades require a migration or new mapping with uncertainty preserved.

## Representation access

Offer bounded traversal pages and typed field lookup against a pinned snapshot. A page contains native node references and relationship metadata, not a lossy JSON outline. Large arrays stream by cursor with stable ordering and completeness markers. Cursors bind to snapshot, provider generation and projection schema; a restart invalidates ephemeral cursors while durable references remain usable.

Export full provider payloads into content-addressed blocks when offline history or cross-runtime replay requires them. Do not require every compiler-internal pointer graph to be serialized literally. Specify the complete logical field model that the harness needs, preserve unknown provider extensions, and retain raw source/configuration so a qualified provider can reconstruct additional derived state.

## Provider routes

| Language | Preferred investigation | Work still ours |
|---|---|---|
| Markdown | Goldmark qualification plus markdown-it fixture comparison | Stable identity, missing dialect/source fields, edit algebra, documentation gates |
| Go | Standard AST/types plus x/tools packages/SSA and optional dst | Lossless source layer, complete configuration, persistent identities and transformation receipts |
| JS/TS | Babel/Recast worker plus compiler semantic provider | Whole native schema export, semantic correspondence, invalidation and safe edits |
| C/C++ | Pinned Clang LibTooling helper | Macro/configuration model, native schema exporter and IR/source correspondence |
| Rust | Pinned rust-analyzer syntax/HIR helper | Public harness protocol, unstable API maintenance, macro provenance and compiler validation |
| Python | LibCST worker plus selected type analysis | Dynamic/unknown semantics, import environment, type/CST correspondence |
| Other languages | Capability-reviewed rich native provider | Explicit per-language coverage, build configuration and edit fixtures |

Tree-sitter can supply fast syntax/error recovery or an additional view; it cannot satisfy missing name resolution, types, macro semantics or rich editing by declaration alone. LSP can supply diagnostics and navigation, but does not by itself transport every native AST field.

## Embedded and generated languages

Represent Markdown fences, MDX/JSX, Vue/Svelte-like embedded regions, C preprocessor expansions, templates and generated bindings as region graphs. Each region has host bytes, language/configuration, offset codec and provenance. UTF-8 byte, UTF-16 code unit and line/column positions must be named explicitly and converted with tested maps. Edits crossing an embedding boundary require a host-language transformation, not a naïve offset patch.

## Worker failure and security

Provider requests carry bounded input manifests and leases. Workers cannot read arbitrary host paths to resolve imports; they request declared dependencies from a broker or receive a sealed materialized bundle. Build scripts, macro plugins and code generators execute under separate effect policies. A parser library is not an isolation boundary.

After a crash, archive diagnostics, fence its generation, release or expire leases and retry only under the original budget. Analysis results cannot turn a failed partial load into a complete negative answer.

Acceptance requires full-field schema coverage, untouched-byte preservation where promised, valid transformation behavior, configuration variants, invalid inputs, cancellation, concurrent snapshots and worker restart. See the [language acceptance matrix](15-language-acceptance-matrix.md) and [G05–G20](research/package-catalog.md).
