# Java, C#, Kotlin and Swift provider contracts

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Wrap the native rich tooling in workers; implement stable harness exporters rather than porting entire compilers.

**API surface to qualify:** JDT ASTParser and binding resolution; Roslyn SyntaxTree/Compilation/SemanticModel; Kotlin PSI/KaSession/KaSymbolPointer; SwiftSyntax plus separately qualified compiler semantics.

## Proposed design

Use a shared worker transport but independent schemas and configuration adapters per language. Each provider owns a native project snapshot and exports complete syntax, tokens/trivia where required, semantic facts and source correspondence. Source completeness and semantic completeness are separate capabilities. A worker can provide a useful syntax snapshot while reporting missing classpath or build configuration for semantics.

Java/JDT [G75](https://help.eclipse.org/latest/topic/org.eclipse.jdt.doc.isv/reference/api/org/eclipse/jdt/core/dom/ASTParser.html): configure language level, unit name, source/class paths, encodings, module/project model and binding resolution from the immutable manifest for every parse. Export comments and source gaps alongside AST and bindings. Missing bindings remain unresolved, including recovery placeholders. A parser reuse pool must reapply configuration because parsing resets settings. Annotation processors and build plugins execute separately under effect policy.

C#/Roslyn [G76](https://learn.microsoft.com/en-us/dotnet/csharp/roslyn-sdk/work-with-syntax): preserve nodes, tokens, structured/unstructured trivia, skipped/missing tokens and directive context. A node-only traversal is incomplete. Bind semantic models to a Compilation/Solution revision with project references, language version, defines, nullable settings, generated source and analyzer/generator closure. Native immutability helps concurrent reads but does not eliminate memory retained by old solution snapshots.

Kotlin [G78](https://kotlin.github.io/analysis-api/fundamentals.html): PSI source structure and Analysis API semantic entities have different roles. Export facts inside valid read/analysis sessions. Store durable harness identities outside the session; use native symbol pointers only as a provider-local restoration mechanism, with null/ambiguous restoration represented explicitly. Include module/platform/friend dependencies and compiler plugins. Do not carry a KaSymbol object in a Go actor frame.

Swift [G77](https://github.com/swiftlang/swift-syntax): use the source-accurate tree for syntax and transformation, while a separately qualified compiler/SourceKit route supplies semantic facts. Pin language/tooling compatibility and build flags, SDK/target, package graph and macro plugins. Macro-generated syntax needs explicit invocation/expansion/source lineage. Syntax fidelity alone does not establish name resolution or safe cross-module refactoring.

All four providers need cancellation, resource reservations, bounded traversal pages and restart fences. Generated-source callbacks and compiler plugins are external effects unless proven pure within a sealed input closure. Acceptance includes the same scope-capture, copy/move identity and negative-binding races as C/Go.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-031

**Build a JDT project snapshot adapter** — status: open.

**Entry prerequisites:** [GO-LNG-02](../backlog/lng.md#go-lng-02), [GO-LNG-07](../backlog/lng.md#go-lng-07).

**Implementation work:**

- [ ] Translate immutable Java project/classpath/module/language inputs into a fresh complete ASTParser configuration per job.
- [ ] Export native structure, comments and bindings with explicit unresolved/recovered states and sealed dependency requests.

**Failure cases to exercise:** Configuration reset, missing classpath, annotation processor output, recovered binding.

**Acceptance gate:**

- [ ] Reused parser workers cannot retain another project's settings or report missing bindings as absent symbols.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G75 — Eclipse JDT ASTParser](https://help.eclipse.org/latest/topic/org.eclipse.jdt.doc.isv/reference/api/org/eclipse/jdt/core/dom/ASTParser.html): primary API documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-032

**Build a Roslyn full-fidelity exporter** — status: open.

**Entry prerequisites:** [GO-LNG-04](../backlog/lng.md#go-lng-04), [GO-LNG-11](../backlog/lng.md#go-lng-11).

**Implementation work:**

- [ ] Traverse nodes, tokens and trivia including directives and missing/skipped syntax, retaining exact source and native field descriptors.
- [ ] Bind semantic facts to a pinned Compilation/Solution and analyzer/generator closure with leased snapshot ownership.

**Failure cases to exercise:** Inactive preprocessor branch, generated document, nullable configuration, retained old solutions.

**Acceptance gate:**

- [ ] Node-only omissions are detected and changing project references invalidates the correct semantic facts.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G76 — Roslyn syntax model](https://learn.microsoft.com/en-us/dotnet/csharp/roslyn-sdk/work-with-syntax): primary API documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-033

**Build a Kotlin session-safe exporter** — status: open.

**Entry prerequisites:** [GO-IDN-03](../backlog/idn.md#go-idn-03), [GO-MEM-01](../backlog/mem.md#go-mem-01).

**Implementation work:**

- [ ] Perform semantic queries inside valid analysis/read scopes and serialize immutable fact records before leaving them.
- [ ] Treat symbol pointers as provider-local restoration aids and record restoration failure/ambiguity as new correspondence evidence.

**Failure cases to exercise:** Session expiry, module visibility change, pointer restores no symbol, concurrent PSI mutation.

**Acceptance gate:**

- [ ] No session-bound semantic object escapes into durable actor state or a later invalid read action.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G78 — Kotlin Analysis API](https://kotlin.github.io/analysis-api/fundamentals.html): primary API documentation inspected.

**Inherited theoretical basis:** [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P17 — Hazard Pointers: Safe Memory Reclamation for Lock-Free Objects](https://www.cs.otago.ac.nz/cosc440/readings/hazard-pointers.pdf), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-034

**Build a Swift syntax and semantic pair** — status: open.

**Entry prerequisites:** [GO-LNG-07](../backlog/lng.md#go-lng-07), [GO-CMP-07](../backlog/cmp.md#go-cmp-07).

**Implementation work:**

- [ ] Export SwiftSyntax fields/source maps and separately qualify compiler semantic queries under the same project manifest.
- [ ] Model macro invocation, plugin execution, generated syntax and compiler evidence as distinct linked revisions.

**Failure cases to exercise:** SDK/target drift, macro plugin crash, source-accurate tree with unresolved types.

**Acceptance gate:**

- [ ] A syntax-only provider cannot satisfy a semantic rename gate, and macro changes invalidate dependent facts.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G77 — SwiftSyntax](https://github.com/swiftlang/swift-syntax): primary API documentation inspected.

**Inherited theoretical basis:** [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P31 — Finding and Understanding Bugs in C Compilers](https://users.cs.utah.edu/~regehr/papers/pldi11-preprint.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-035

**Define foreign build-environment manifests** — status: open.

**Entry prerequisites:** [GO-CMP-02](../backlog/cmp.md#go-cmp-02), [GO-OBJ-08](../backlog/obj.md#go-obj-08).

**Implementation work:**

- [ ] Specify classpaths, project files, compiler flags, generated inputs, SDK references and plugin digests for each provider.
- [ ] Acquire dependencies separately, then analyze a sealed view with explicit missing-input diagnostics.

**Failure cases to exercise:** Hidden SDK lookup, build daemon cache contamination, undeclared generated file.

**Acceptance gate:**

- [ ] Native tooling cannot silently inspect a mutable host project or fetch undeclared dependencies.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G75 — Eclipse JDT ASTParser](https://help.eclipse.org/latest/topic/org.eclipse.jdt.doc.isv/reference/api/org/eclipse/jdt/core/dom/ASTParser.html): primary API documentation inspected.
- [G76 — Roslyn syntax model](https://learn.microsoft.com/en-us/dotnet/csharp/roslyn-sdk/work-with-syntax): primary API documentation inspected.
- [G77 — SwiftSyntax](https://github.com/swiftlang/swift-syntax): primary API documentation inspected.
- [G78 — Kotlin Analysis API](https://kotlin.github.io/analysis-api/fundamentals.html): primary API documentation inspected.

**Inherited theoretical basis:** [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P07 — Serializable Snapshot Isolation in PostgreSQL](https://arxiv.org/pdf/1208.4179), [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf), [P31 — Finding and Understanding Bugs in C Compilers](https://users.cs.utah.edu/~regehr/papers/pldi11-preprint.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-036

**Add cross-language identity and edit fixtures** — status: open.

**Entry prerequisites:** [GO-IDN-07](../backlog/idn.md#go-idn-07), [GO-LNG-12](../backlog/lng.md#go-lng-12), [GDX-031](../implementation/06-java-csharp-kotlin-swift.md#gdx-031), [GDX-032](../implementation/06-java-csharp-kotlin-swift.md#gdx-032), [GDX-033](../implementation/06-java-csharp-kotlin-swift.md#gdx-033), [GDX-034](../implementation/06-java-csharp-kotlin-swift.md#gdx-034), [GDX-035](../implementation/06-java-csharp-kotlin-swift.md#gdx-035).

**Implementation work:**

- [ ] Test overloaded/generic symbols, directives, macros, generated members and cross-module moves with native validators.
- [ ] Record exact provider schema/configuration coverage and ambiguous many-to-many correspondence.

**Failure cases to exercise:** Identical syntax in different projects, overload ambiguity, stale semantic model after edit.

**Acceptance gate:**

- [ ] Rich language support is gated per field and semantic operation rather than by file extension.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G75 — Eclipse JDT ASTParser](https://help.eclipse.org/latest/topic/org.eclipse.jdt.doc.isv/reference/api/org/eclipse/jdt/core/dom/ASTParser.html): primary API documentation inspected.
- [G76 — Roslyn syntax model](https://learn.microsoft.com/en-us/dotnet/csharp/roslyn-sdk/work-with-syntax): primary API documentation inspected.
- [G77 — SwiftSyntax](https://github.com/swiftlang/swift-syntax): primary API documentation inspected.
- [G78 — Kotlin Analysis API](https://kotlin.github.io/analysis-api/fundamentals.html): primary API documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P11 — Combinators for Bi-Directional Tree Transformations](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P31 — Finding and Understanding Bugs in C Compilers](https://users.cs.utah.edu/~regehr/papers/pldi11-preprint.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
