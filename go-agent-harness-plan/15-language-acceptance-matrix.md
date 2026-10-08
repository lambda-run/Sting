# Full language acceptance matrix

The following is a required test inventory, not a declaration of implemented support. Each provider revision must report `pass`, `fail`, `incomplete`, `unsupported` or `not run` for each applicable cell. Required unsupported behavior blocks that profile's completion; it is not silently removed from scope.

| Layer | Markdown | Go | JS/TS | C/C++ | Rust | Python |
|---|---|---|---|---|---|---|
| Exact source | Markers, entities, escapes, trivia | Comments, directives, literal spelling | Tokens, comments, literals, proposal syntax | Preprocessor tokens, comments, inactive regions | Trivia, token trees, macro inputs | Whitespace, comments, encoding, parentheses |
| Native structure | Blocks/inlines/extensions and every field | Complete pinned go/ast schema | Complete selected Babel/plugin schemas | Required Clang schema including compiler-specific forms | Syntax and HIR schema versions | Complete selected LibCST schema |
| Identity | Blocks, references, repeated headings | Declarations, occurrences, packages | Occurrences, bindings, compiler entities | Declarations, expansions, symbols | Syntax, definitions, expansion instances | CST occurrences, scopes, inferred entities |
| Configuration | Dialect, plugins, renderer policy | Toolchain, modules, tags, cgo, tests | Parser plugins, tsconfig, module resolution | Target, macros, includes, compiler options | Crate graph, cfg/features, toolchain | Python version, imports, environment, type provider |
| Semantic facts | Typed links and document obligations | Types, scopes, methods, instances | Scope plus separate compiler facts | Types, scopes, templates, CFG | Resolution, types, traits, macro context | Scope plus explicit dynamic uncertainty |
| Editing | Structure/link/reference changes | Rename/move/signature and imports | Rename/move with source-preserving printing | Macro-aware edits and validation | Hygiene/configuration-aware edits | Source-preserving edits with import/type checks |
| Lowering/provenance | Embedded fences and render/source links | Analysis SSA and separate compiler evidence | Transforms/source maps/compiler facts | Expansion/CFG/IR/debug maps | Expansion/HIR/compiler evidence | Generated code and provider evidence |
| Failure | Unclosed constructs, extension errors | Partial packages, absent modules, syntax/type errors | Recovery limits, plugin mismatch | Missing headers, incompatible flags, compiler crash | Failed macros, incomplete crate graph | Invalid syntax, missing imports, dynamic unknowns |

## Common field-level corpus

For every native node kind, test scalar fields, optional fields, ordered children, empty versus absent collections, source spans, trivia, diagnostics and provider extensions. For every serializer, test unknown optional fields, unknown required fields, excessive lengths/depth and inconsistent references. Preserve every required field across export/import even when the generic inspector does not understand its semantics.

No-op source preservation is a separate assertion from semantic equivalence. Local edit tests declare the regions allowed to reprint. Format-normalization tests are explicit operations with pinned renderer versions. Test CRLF/LF, Unicode normalization differences, UTF-8/UTF-16 offsets, tabs, byte-order marks where relevant and invalid intermediate input.

## Identity corpus

Move, copy, split, merge, duplicate text, repeated heading/declaration names, generated regeneration, macro re-expansion, renamed files and parser upgrades. Expected output includes lineage and ambiguous/no-correspondence cases, not merely a chosen best match. Test many-to-many source/IR mappings and configuration-dependent symbol identity.

## Semantic conflict corpus

Rename plus move; introduction of an absent export; changing a scope while editing a use; import alias collision; build-tag changes affecting visibility; macro definition changes affecting remote expansions; generated artifact races; Markdown reference-definition replacement; embedded-language boundary edits; stale type facts after provider upgrade. Run both operation orders and combined-candidate validation.

## Profile corpus

For native, browser-local and remote-assisted routes, record where bytes execute, what is uploaded, what runtime artifacts are needed and which operations are unsupported. Compare results on identical fixtures only where capabilities match. A browser syntax parser does not automatically qualify full project type analysis.

## Acceptance report schema

Each row records language/feature, provider/version/schema, configuration manifest, source fixture digest, required status, observed status, diagnostics, completeness, source-preservation result, memory/time evidence and linked task IDs. The coverage report is itself revisioned and retained with releases. New upstream node kinds create new pending rows; they cannot disappear through a generic fallback node without an explicit compatibility policy.

## Expanded provider qualification

These are proposed routes with open implementation gates, not claims of completed language support. Every row also requires the common identity, revision, cancellation, provenance and source-preservation contracts.

| Language/configuration | Proposed rich provider | Additional semantic/ownership gate | Deep work |
|---|---|---|---|
| Java | JDT AST and bindings | Complete classpath/module manifest, parser reset, binding recovery | [JDT contract](implementation/06-java-csharp-kotlin-swift.md#gdx-031) |
| C# | Roslyn trees and semantic models | Tokens/trivia/directives, immutable solution lease, generators | [Roslyn contract](implementation/06-java-csharp-kotlin-swift.md#gdx-032) |
| Kotlin | PSI and Analysis API | Valid session lifetime and explicit pointer restoration uncertainty | [Kotlin contract](implementation/06-java-csharp-kotlin-swift.md#gdx-033) |
| Swift | SwiftSyntax plus qualified compiler semantic route | Toolchain/SDK/macro closure and source correspondence | [Swift contract](implementation/06-java-csharp-kotlin-swift.md#gdx-034) |
| Ruby | Prism | Dynamic behavior and runtime observations cannot imply universal call coverage | [Ruby contract](implementation/07-ruby-php-sql.md#gdx-037) |
| PHP | PHP-Parser plus separately qualified analyzer | Autoload/include closure and recipe-specific print preservation | [PHP contract](implementation/07-ruby-php-sql.md#gdx-039) |
| YAML | goccy/go-yaml | Anchors/aliases/tags/source style, bounded expansion and dialect policy | [YAML contract](implementation/04-markdown-configuration.md#gdx-023) |
| PostgreSQL SQL | pg_query_go/native parser worker | Catalog/search-path/role/version input; migration effects separate | [SQL contract](implementation/07-ruby-php-sql.md#gdx-041) |
