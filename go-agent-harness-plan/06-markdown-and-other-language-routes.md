# Markdown, JavaScript and other rich language routes

## Markdown as managed knowledge

Define document classes for goals, tasks, plans, evidence, design decisions, policy and ordinary notes. Their textual form is Markdown, but class-specific validation is enforced by the broker. A heading named “Policy” does not grant authority. Structural metadata records document class and authority separately from prose.

Qualify Goldmark against the required dialect [G08]. Build an inventory of every node kind, field, delimiter, raw spelling and extension. Compare with the exact markdown-it plugins the project requires [G09]. Missing functionality gets a measured gap record: extension parser, delimiter/source metadata, edit printer, semantic link extraction or plugin behavior. Choose an extension, upstream contribution, maintained fork or narrow port for each gap; avoid rewriting a parser before that inventory exists.

The source layer retains line endings, indentation, list marker spelling, fence markers and info strings, link/reference spelling, entities, escapes, raw HTML, front matter, tables and invalid intermediate input. The document graph contains typed references to tasks, goals, source symbols, evidence and decision revisions. Unresolved or ambiguous links remain explicit graph facts. A heading slug is a renderer convenience, not durable identity.

Documentation gates operate on semantic changes. An interface change identifies affected docs through declared dependencies and search receipts; completion requires either updated documentation evidence or an authorized, recorded “no documentation change needed” rationale. A generic “docs done” checkbox is insufficient.

Rendering must treat raw HTML, URLs and embedded code as untrusted. The browser renderer and Markdown parser are separate components with separate versions. Sanitization is a rendering policy and does not erase authoritative source bytes or provenance. Search indexes inherit confidentiality labels and freshness watermarks.

## JavaScript and TypeScript

Use an isolated Node provider with Babel parser/traverse/types and Recast as the initial fidelity reference. Pin the entire package graph, parser plugins, source mode, comments/tokens/ranges and printing behavior. Export every selected native schema field, including proposal-specific and TypeScript-specific forms. Compiler semantic facts come from a separately qualified TypeScript provider; map them to Babel occurrences without equating the two ASTs.

The native TypeScript implementation is a meaningful candidate, but a Go implementation does not automatically offer a stable embeddable Go API [G12/G13]. The detailed current source retrieval was incomplete. Add a source-inspection spike for the supported API/protocol, resource lifetime and release guarantees. If only internal packages expose required detail, compare a versioned helper, a maintained exporter fork and a public API before choosing. Any fork needs upstream fixture import, patch ownership and migration budget.

Goja/Sobek [G14/G15] are optional embedding experiments. Bundle the actual required plugin ecosystem, verify module resolution and host APIs, and compare exact AST/edit outputs with the Node reference. A successful toy parse does not qualify Babel, its plugins or Recast. Use a process boundary when hostile input or hard memory limits matter. Esbuild [G16] can package supported assets but does not replace rich semantic editing.

## C/C++

Retain C as a first-class analyzed language even if the broker is Go. Compare a narrow libclang adapter with a pinned C++ LibTooling worker [G17] against the full field inventory. Prefer the worker where it provides necessary macros, templates, source manager, CFG or IR detail. Record compiler options, include search, target, predefined macros, headers, generated files and inactive configurations. Do not attempt to recreate Clang semantics in Go merely to claim a pure-Go application.

## Rust

Use rust-analyzer's actual syntax and semantic layers as candidates [G18]. Its architecture supplies substantial structure beyond an LSP outline, while unstable internals create maintenance work. A Rust helper exports a stable harness schema, resolves cfg/features/crate graph, and isolates proc macros/build scripts. Compiler-backed validation remains separate. Map macro expansion and generated items with explicit one-to-many provenance. Refactoring must preserve hygiene and configuration coverage.

## Python

Use LibCST for source-preserving syntax and metadata [G19], with a separate qualified type-analysis service if required. Preserve whitespace, comments, encodings, import environment and version-specific syntax. Distinguish lexical scope facts from runtime binding certainty. Dynamic imports, monkey patching and generated attributes produce unknown or conditional semantics, not fabricated complete call graphs.

## Expansion policy

For Java/C#/Swift/Kotlin and other languages, begin with a coverage specification and upstream compiler/tooling survey. Prefer native rich providers behind the same protocol. Port a parser or semantic engine only when deployment needs justify its sustained compatibility cost. Support is a matrix of syntax, semantics, source fidelity, edits, build configurations and execution profiles. No language becomes fully supported by adding a file-extension switch.

For every route, retain an honest browser plan: actual browser-compatible provider, Wasm build qualification, or remote worker with explicit data disclosure and offline limitations. Missing local tooling never authorizes silently uploading private source.
