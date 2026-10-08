# C Preprocessor AST and IR Integration

Status: required C analysis depth, with the tooling boundary still to be selected. The C execution core and compiler tooling need not have the same process or dependency footprint.

## Compilation context is part of identity

A C source file has meaning under a compilation configuration. Capture compiler version, target, ABI, language mode, flags, defines, include paths, generated headers and relevant environment inputs. Different translation units can interpret the same header differently. Query and cache keys must include those differences.

Import compile commands where useful, but verify that the manifest also includes generated and external inputs. A stale build description must not make a semantic result look current merely because the source file hash is unchanged.

## Tooling boundary

Evaluate a narrow libclang-based interface against a richer Clang tooling worker for the actual required AST, preprocessor, analysis and transformation capabilities. Do not assume a convenient C interface exposes every detail required by the full-fidelity contract. An isolated worker can use another implementation language behind a versioned C-facing protocol, with its cost disclosed.

The harness owns durable identities, candidate transactions, authorization and completeness reporting. A compiler provider owns its native analysis representation and must export enough typed detail and provenance for the agreed contract. Provider crashes and malformed responses must not corrupt the authoritative state store.

## Preprocessor fidelity

Retain spelling and expansion locations, macro definitions and invocations, arguments, expansion chains, includes, conditional branches and configuration-sensitive inactive text. Account for token pasting, stringification, line directives and generated includes in mapping and edit rules.

An edit to expanded tokens may not correspond to one writable source range. Some changes belong in a macro definition, some in an invocation, and some require a deliberate rewrite. Expose ambiguity and required authority rather than silently editing whichever byte range is easiest to obtain.

## Typed AST and bindings

Represent declarations, expressions, statements, attributes, qualifiers, types and source relationships with complete named fields for the selected C contract. Record canonical and spelled forms separately where relevant. Link declarations and references under exact translation-unit configuration; names and offsets alone do not establish identity.

Transforms must consider shadowing, linkage, storage duration, qualifiers, alignment, layout and calling conventions. A header-layout change can affect serializers, foreign bindings and persistent state even when those files have no textual overlap with the edit.

## Flow effects and ownership

Expose CFG and applicable data-flow facts as derived analyses with explicit precision. Track declared or observed copy/borrow/transfer contracts, resource acquisition/release, callback lifetimes and effect boundaries. Unresolved calls, function pointers, aliasing and external code remain uncertainty, not absent dependencies.

Contracts can be generated or checked against code where possible. Where a contract is an author assertion, preserve that status and require appropriate runtime or independent validation. Never turn an unverified declaration into a proof by storing it in the graph.

## IR and runtime correspondence

Retain source-to-lowered-form and source/AST-to-IR mappings with compiler and optimization configuration. Inlining, elimination, merging and other transformations can make correspondence partial or many-to-many. Debug information and trace correlation must refer to the exact built artifact, not the latest source head.

IR inspection can explain cost, failures and transformations. IR modification is a separate experimental operation requiring artifact validation and an explicit path back to retained source or an acknowledged generated artifact. It must not silently cause the source history to misrepresent the executing binary.

## Actor frame generation

Generating explicit resumable actor frames from C AST or compiler transformations is a later capability. First define the manual frame ABI, continuation semantics, local lifetimes, cleanup and effect boundaries. A generator must preserve observable behavior and describe migration compatibility between generated frame schemas.

Address-taken locals, callbacks, cleanup on cancellation, and code-version transitions need concrete handling. Keeping an old actor on its old code version can be preferable to attempting an invalid migration; the placement and retention rules must support that choice.

## Incremental work and validation

Cache by source, full compilation context, provider revision and query. Invalidate include dependents, generated headers, ABI contracts and downstream analyses when their meaning changes. Avoid rebuilding every project indiscriminately, but never obtain speed by omitting known dependencies.

Fixtures include macro edits, conditional compilation, multiple configurations, generated headers, symbol moves, layout-versus-serializer conflicts, copy-versus-borrow changes, stale diagnostics, optimized source maps, invalid intermediate source and provider failure. Measure compiler startup, warm query latency, index size and candidate validation separately from core runtime performance.

Related: [language representation](07-full-fidelity-language-model.md), [contracts and conflicts](13-transformations-and-conflicts.md), [builds](19-builds-dependencies-and-packaging.md), [observability](20-observability-and-debugging.md).
