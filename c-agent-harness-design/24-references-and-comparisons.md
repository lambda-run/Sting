# Reference Register and Comparison Plan

Status: inherited reference register and proposed evaluation work. These links identify the materials already discussed; exact repository commits, package versions and paper versions must be pinned before implementation or comparison claims. This file does not establish compatibility or benchmark results.

## Design inspirations

The user's Niwa project motivates constrained collaboration and managed object writes. Git inspires immutable objects and movable references; Nix inspires declared input closures and reproducible build reasoning. DeepSeek Harness and the Cordis material in the existing backlog motivate component lifecycle, self-modification and a comparison of failure boundaries. These are influences, not assertions that our proposed system already has their behavior or improves on it.

Babel and markdown-it are the user's reference points for rich granular tooling. Their role is to make the desired capability inventory concrete: typed node fields, traversal, construction, extensions, context/scope services where applicable and transformations. Source preservation, semantics and extension compatibility still need their own acceptance criteria.

## Comparison procedure

1. Pin the exact repository or package revision, build configuration, model configuration, host and workload.
2. Read the relevant implementation paths as well as public architecture notes. Record where claimed behavior is enforced and where it relies on conventions.
3. Define equivalent useful tasks, concurrency, resources, tool access and evaluation criteria.
4. Reproduce the user's failure only with its actual steps and environment. Label a separately constructed representative failure as representative.
5. Compare source edits, component replacement, lifecycle cleanup, state migration, effect handling, semantic conflict management and recovery separately.
6. Report complete profile size, memory, disk, build time, useful throughput and failed outcomes with raw evidence.
7. Distinguish observed defects from architectural limits and configuration differences.

The company described as “small machines” is provisionally associated with the smol machines reference below. Confirm the identity before selecting an integration. Meeting a founder does not imply a technical commitment or authorization for outreach.

## Reference materials

These references inform the baseline and tooling evaluation. They do not establish that the proposed system is implemented or that its performance or recovery claims are already proven. Pin exact revisions and versions during REF-01 and BLD-06.

- [Turso SDK kit and native C ABI](https://github.com/tursodatabase/turso/blob/main/sdk-kit/README.md)

- [Turso Database engine and compatibility scope](https://github.com/tursodatabase/turso)

- [Niwa collaborative planning and conflict workflow](https://github.com/secemp9/niwa)

- [DeepSeek Harness architecture](https://github.com/deepseek-ai/deepseek-harness/blob/master/docs/architecture.md)

- [Cordis paper A Programming Paradigm for Spatiotemporal Composability](https://arxiv.org/abs/2608.25512)

- [Cordis component lifecycle and effects](https://github.com/deepseek-ai/deepseek-harness/blob/master/docs/cordis-tutorial/02-lifecycle-and-effects.md)

- [Clang tooling interface choices](https://clang.llvm.org/docs/Tooling.html)

- [libclang C interface](https://clang.llvm.org/docs/LibClang.html)

- [Clang AST introduction](https://clang.llvm.org/docs/IntroductionToTheClangAST.html)

- [LLVM source level debugging](https://llvm.org/docs/SourceLevelDebugging.html)

- [libgit2](https://libgit2.org/)

- [libgit2 reference transactions](https://libgit2.org/docs/reference/main/transaction/index.html)

- [libfuse API](https://libfuse.github.io/doxygen/)

- [Firecracker](https://github.com/firecracker-microvm/firecracker)

- [Firecracker performance specification](https://github.com/firecracker-microvm/firecracker/blob/main/SPECIFICATION.md)

- [Podman documentation](https://docs.podman.io/en/latest/markdown/podman.1.html)

- [smol machines agent quickstart](https://smolmachines.com/docs/guides/agent-quickstart)

- [Emscripten runtime environment](https://emscripten.org/docs/porting/emscripten-runtime-environment.html)

- [WebAssembly security model](https://webassembly.org/docs/security/)

- [Git object model and history](https://git-scm.com/book/en/v2/Git-Internals-Git-Objects)

- [Nix derivations and declared build inputs](https://nix.dev/manual/nix/2.35/store/derivation/)

- [CommonMark specification 0.31.2](https://spec.commonmark.org/0.31.2/)

- [cmark C parser and AST](https://github.com/commonmark/cmark)

- [MD4C C parser and callbacks](https://github.com/mity/md4c)

- [markdown-it parser architecture](https://github.com/markdown-it/markdown-it/blob/master/docs/architecture.md)

- [Tree-sitter C runtime and syntax model](https://tree-sitter.github.io/tree-sitter/index.html)

- [Tree-sitter edits embedded languages and concurrency](https://tree-sitter.github.io/tree-sitter/using-parsers/3-advanced-parsing.html)

- [Tree-sitter browser bindings and grammar compatibility](https://github.com/tree-sitter/tree-sitter/blob/master/lib/binding_web/README.md)

- [Language Server Protocol](https://microsoft.github.io/language-server-protocol/)

- [TypeScript compiler API](https://github.com/microsoft/TypeScript/wiki/Using-the-Compiler-API)

- [Pyright Python type checker](https://github.com/microsoft/pyright)

- [rust-analyzer](https://github.com/rust-lang/rust-analyzer)

- [gopls Go language server](https://go.dev/gopls/)

- [SCIP code intelligence protocol](https://github.com/scip-code/scip)

- [Babel typed node schemas and builders](https://babeljs.io/docs/babel-types)

- [Babel traversal](https://babeljs.io/docs/babel-traverse)

- [Babel code generation and formatting limits](https://babeljs.io/docs/babel-generator)

- [QuickJS embedded engine and packaged compiler examples](https://bellard.org/quickjs/)

- [QuickJS C API and runtime controls](https://bellard.org/quickjs/quickjs.html)

- [Oxc typed AST builders and visitors](https://oxc.rs/docs/contribute/parser/ast)

- [syn Rust syntax construction traversal and folds](https://docs.rs/syn/latest/syn/)

- [Rowan lossless syntax trees](https://docs.rs/rowan/latest/rowan/)

- [LibCST Python refactoring model](https://libcst.readthedocs.io/en/latest/)

## Source preservation

The [original backlog](sources/original-backlog.md) preserves the reference register and task text from the existing Page. Its [structured snapshot](sources/original-backlog-snapshot.json) records the observed block identities and hashes for provenance. The detailed design files develop the agreed requirements and proposed mechanisms; they do not replace version pinning or claim that reference integrations were tested.

Related: [language provider strategy](09-multilanguage-tooling.md), [decisions](23-open-decisions-and-risks.md), [benchmarks](21-validation-benchmarks-and-demos.md).

