# Go package and primary-source catalog

Research date: **2026-10-07**. These are candidates and inspected design inputs, not installed dependencies or a lockfile. Exact production pins remain open. Native payloads, helper runtimes and system services are included in qualification scope.

Routes: **reuse** uses an existing public interface; **wrap** adds the harness contract; **bind** crosses a native ABI; **worker** executes a rich provider behind a versioned process protocol; **algorithm-port** reimplements understood algorithms with explicit semantic differences; **reference/port** requires a measured gap before copying or translating code; **experiment** has no support claim; **reject-default** records a considered but unsuitable default.

“Primary documentation inspected” means relevant API/architecture material was read. It does not mean a full source audit, compilation, independent proof, or benchmark. Discovery-only and blocked entries have weaker evidence and explicit next steps.

## Decision index

| ID | Candidate or source | Route | Proposed role |
|---|---|---|---|
| G01 | [Go toolchain](https://go.dev/dl/) | reuse | Qualification baseline |
| G02 | [Go release semantics](https://go.dev/doc/go1.27) | reuse | Toolchain compatibility input |
| G03 | [Go memory model](https://go.dev/ref/mem) | reuse | Concurrency contract |
| G04 | [Go GC guide](https://go.dev/doc/gc-guide) | reuse | Resource policy input |
| G05 | [go/packages](https://pkg.go.dev/golang.org/x/tools/go/packages) | wrap | Preferred Go project loader |
| G06 | [go/ssa](https://pkg.go.dev/golang.org/x/tools/go/ssa) | wrap | Preferred Go analysis IR |
| G07 | [dave/dst](https://github.com/dave/dst) | wrap | Go editing candidate |
| G08 | [Goldmark v2](https://github.com/yuin/goldmark) | wrap | Preferred Markdown qualification candidate |
| G09 | [markdown-it](https://github.com/markdown-it/markdown-it) | reference/port | Markdown behavior reference |
| G10 | [Babel parser](https://babeljs.io/docs/babel-parser) | worker | Rich JS/TS syntax baseline |
| G11 | [Recast](https://github.com/benjamn/recast) | worker | JS/TS source-preserving edit candidate |
| G12 | [TypeScript native staging repository](https://github.com/microsoft/typescript-go) | worker/fork | Historical migration evidence |
| G13 | [TypeScript current upstream](https://github.com/microsoft/TypeScript) | worker | Current compiler provider candidate |
| G14 | [Goja](https://github.com/dop251/goja) | wrap | Optional embedded JS experiment |
| G15 | [Sobek](https://github.com/grafana/sobek) | wrap | Alternative JS experiment |
| G16 | [esbuild Go API](https://esbuild.github.io/api/) | reuse | Provider/UI packaging helper |
| G17 | [Clang tooling interfaces](https://clang.llvm.org/docs/Tooling.html) | worker/bind | C/C++ full analysis route |
| G18 | [Rust-analyzer architecture](https://rust-analyzer.github.io/book/contributing/architecture.html) | worker | Rust syntax/semantic route |
| G19 | [LibCST metadata](https://libcst.readthedocs.io/en/latest/metadata.html) | worker | Python editing route |
| G20 | [Official Tree-sitter Go bindings](https://github.com/tree-sitter/go-tree-sitter) | bind | Supplementary parser only |
| G21 | [Turso Go driver](https://pkg.go.dev/turso.tech/database/tursogo) | bind | Preferred database qualification candidate |
| G22 | [Turso platform libraries](https://github.com/tursodatabase/turso-go-platform-libs) | bind | Native payload closure |
| G23 | [modernc SQLite](https://pkg.go.dev/modernc.org/sqlite) | wrap | Alternative database profile |
| G24 | [ncruces SQLite](https://github.com/ncruces/go-sqlite3) | wrap | Alternative database profile |
| G25 | [zombiezen SQLite](https://pkg.go.dev/zombiezen.com/go/sqlite) | wrap | Alternative direct SQLite API |
| G26 | [purego](https://github.com/ebitengine/purego) | bind | FFI dependency |
| G27 | [cgo rules](https://pkg.go.dev/cmd/cgo) | bind | Alternative explicit FFI route |
| G28 | [wazero](https://github.com/tetratelabs/wazero) | wrap | Optional native Wasm worker runtime |
| G29 | [go-git v6](https://github.com/go-git/go-git) | wrap | Preferred Git projection candidate |
| G30 | [go-git compatibility matrix](https://github.com/go-git/go-git/blob/main/COMPATIBILITY.md) | reference | Git acceptance input |
| G31 | [git2go/libgit2](https://github.com/libgit2/git2go) | bind | Alternative Git integration |
| G32 | [go-fuse](https://github.com/hanwen/go-fuse) | wrap | Optional filesystem projection |
| G33 | [Protoactor Go](https://github.com/asynkron/protoactor-go) | compare/wrap | Actor framework experiment |
| G34 | [Ergo](https://github.com/ergo-services/ergo) | compare/wrap | Actor framework experiment |
| G35 | [errgroup](https://pkg.go.dev/golang.org/x/sync/errgroup) | reuse | Structured worker helper |
| G36 | [Salsa algorithm](https://salsa-rs.github.io/salsa/reference/algorithm.html) | algorithm-port | Incremental engine reference |
| G37 | [Firecracker Go SDK](https://github.com/firecracker-microvm/firecracker-go-sdk) | wrap | MicroVM control candidate |
| G38 | [Podman Go bindings](https://github.com/podman-container-tools/podman/blob/main/pkg/bindings/README.md) | wrap | Container comparison backend |
| G39 | [gVisor Go SDK](https://gvisor.dev/docs/sdk/go/) | wrap | Experimental isolation candidate |
| G40 | [Go Landlock](https://github.com/landlock-lsm/go-landlock) | wrap | Linux defense layer |
| G41 | [os/exec](https://pkg.go.dev/os/exec) | reuse | Process adapter foundation |
| G42 | [creack/pty](https://github.com/creack/pty) | wrap | Unix PTY candidate |
| G43 | [OpenAI Go SDK](https://github.com/openai/openai-go) | wrap | Model transport candidate |
| G44 | [Anthropic Go SDK](https://github.com/anthropics/anthropic-sdk-go) | wrap | Model transport candidate |
| G45 | [Google GenAI Go SDK](https://github.com/googleapis/go-genai) | wrap | Model transport candidate |
| G46 | [Official MCP Go SDK](https://github.com/modelcontextprotocol/go-sdk) | wrap | Tool protocol candidate |
| G47 | [fxamacker CBOR](https://github.com/fxamacker/cbor) | wrap | Durable encoding candidate |
| G48 | [Protobuf canonicalization warning](https://protobuf.dev/programming-guides/serialization-not-canonical/) | reference | Transport/hash separation |
| G49 | [Pebble](https://github.com/cockroachdb/pebble) | wrap | Optional disposable-index store |
| G50 | [Bleve vector extension](https://github.com/blevesearch/bleve/blob/master/docs/vectors.md) | bind | Optional vector profile |
| G51 | [Go WebAssembly](https://go.dev/wiki/WebAssembly) | reuse | Browser Go runtime route |
| G52 | [SQLite Wasm persistence](https://www.sqlite.org/wasm/doc/trunk/persistence.md) | JS bridge | Browser database candidate |
| G53 | [TinyGo language support](https://tinygo.org/docs/reference/lang-support/) | experiment | Reduced runtime experiment |
| G54 | [coder/websocket](https://github.com/coder/websocket) | wrap | Browser/native stream transport |
| G55 | [testing/synctest](https://pkg.go.dev/testing/synctest) | reuse | Clock/concurrency test helper |
| G56 | [rapid](https://pkg.go.dev/pgregory.net/rapid) | reuse | Property-test candidate |
| G57 | [Gobra paper](https://arxiv.org/pdf/2105.13840) | research | Optional small-kernel verification |
| G58 | [Static race/deadlock analysis paper](https://arxiv.org/pdf/2004.12859) | research | Concurrency abstraction reference |
| G59 | [Go plugin package](https://pkg.go.dev/plugin) | reject-default | Self-update comparison |
| G60 | [go-tuf v2](https://github.com/theupdateframework/go-tuf) | wrap | Signed release metadata candidate |
| G61 | [Go security guidance](https://go.dev/doc/security/best-practices) | reuse | Supply-chain qualification input |
| G62 | [Niwa](https://github.com/secemp9/niwa) | reference/port | User-nominated design inspiration |
| G63 | [Bubble Tea v2](https://github.com/charmbracelet/bubbletea) | wrap | Optional native terminal UI |
| G64 | [Wails v3](https://v3.wails.io/guides/build/linux/) | wrap | Optional desktop shell |
| G65 | [OpenTelemetry Go](https://opentelemetry.io/docs/languages/go/) | wrap | Optional export adapter |

## Qualification records

### G01

**Go toolchain** — [primary source](https://go.dev/dl/).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Featured stable download observed as Go 1.27.1. This is an observation, not a committed project toolchain pin.

Proposed route: **reuse**. Role: Qualification baseline.

Open qualification gate: Pin archive checksum, target, GOTOOLCHAIN policy and license; rerun supported target builds.

### G02

**Go release semantics** — [primary source](https://go.dev/doc/go1.27).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Release notes describe language, formatter, runtime and JSON behavior changes. Treat toolchain upgrades as semantic input changes.

Proposed route: **reuse**. Role: Toolchain compatibility input.

Open qualification gate: Retain old decoders and formatter versions; compare canonical encodings independently of standard JSON behavior.

### G03

**Go memory model** — [primary source](https://go.dev/ref/mem).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Synchronization defines visibility; sharing a slice through a channel does not make its backing storage immutable.

Proposed route: **reuse**. Role: Concurrency contract.

Open qualification gate: Race-test snapshot and mailbox ownership; prohibit writable aliases after publication.

### G04

**Go GC guide** — [primary source](https://go.dev/doc/gc-guide).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: The memory limit is soft and excludes memory held outside Go's runtime. Non-memory resources need explicit lifecycle management.

Proposed route: **reuse**. Role: Resource policy input.

Open qualification gate: Measure process RSS, native allocations, stacks, mapped pages, pinned snapshots and worker totals under pressure.

### G05

**go/packages** — [primary source](https://pkg.go.dev/golang.org/x/tools/go/packages).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Provides configurable syntax/type loading and source overlays. Project loading can involve the Go build driver.

Proposed route: **wrap**. Role: Preferred Go project loader.

Open qualification gate: Pin x/tools with toolchain; capture module, build-tag, environment and overlay inputs; forbid implicit network access.

### G06

**go/ssa** — [primary source](https://pkg.go.dev/golang.org/x/tools/go/ssa).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Builds an analysis SSA representation from typed Go input. It is a separate interface from compiler optimization internals.

Proposed route: **wrap**. Role: Preferred Go analysis IR.

Open qualification gate: Qualify generics, source correspondence, partial programs and reflection boundaries; label incomplete call graphs.

### G07

**dave/dst** — [primary source](https://github.com/dave/dst).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Decorated syntax trees attach formatting information to syntax and convert to/from go/ast.

Proposed route: **wrap**. Role: Go editing candidate.

Open qualification gate: Test comment movement, directives and untouched-byte preservation; supplement with source patches where needed.

### G08

**Goldmark v2** — [primary source](https://github.com/yuin/goldmark).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: The current README exposes a v2 AST/CST design and source-aware values. Extension compatibility needs qualification.

Proposed route: **wrap**. Role: Preferred Markdown qualification candidate.

Open qualification gate: Enumerate native fields and dialect extensions; test byte round-trips, invalid input, source maps and semantic edits.

### G09

**markdown-it** — [primary source](https://github.com/markdown-it/markdown-it).

Evidence level: search-discovery; deeper qualification open. Inspected/discovered 2026-10-07.

Observed: User-nominated ecosystem reference; required plugin set is not yet specified or pinned.

Proposed route: **reference/port**. Role: Markdown behavior reference.

Open qualification gate: Pin parser and plugins; compare concrete fixtures; port only measured gaps with license and maintenance records.

### G10

**Babel parser** — [primary source](https://babeljs.io/docs/babel-parser).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Offers syntax options, tokens/ranges and recoverable parsing; Babel's representation has its own node conventions.

Proposed route: **worker**. Role: Rich JS/TS syntax baseline.

Open qualification gate: Export every supported field and plugin configuration; preserve diagnostics and unrecoverable outcomes.

### G11

**Recast** — [primary source](https://github.com/benjamn/recast).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Source reuse depends on its parse/copy metadata; changed regions can require generic printing.

Proposed route: **worker**. Role: JS/TS source-preserving edit candidate.

Open qualification gate: Keep provider-native provenance through transforms; record reprinted ranges and compare mappings.

### G12

**TypeScript native staging repository** — [primary source](https://github.com/microsoft/typescript-go).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: The staging repository is archived and points to the main TypeScript repository. Its API roadmap is not current qualification evidence.

Proposed route: **worker/fork**. Role: Historical migration evidence.

Open qualification gate: Do not adopt archived internals as a stable embedding API; inspect current supported interfaces before selection.

### G13

**TypeScript current upstream** — [primary source](https://github.com/microsoft/TypeScript).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Current upstream is the required qualification target. Direct retrieval of two detailed API/source paths failed in this research run.

Proposed route: **worker**. Role: Current compiler provider candidate.

Open qualification gate: Pin a release and verify supported compiler/API protocol locally; separate compiler facts from Babel edit structures.

### G14

**Goja** — [primary source](https://github.com/dop251/goja).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: A Go JS interpreter with explicit runtime concurrency restrictions and host-provided facilities.

Proposed route: **wrap**. Role: Optional embedded JS experiment.

Open qualification gate: Bundle actual required Babel/Markdown plugins; test syntax, module loading, interruption and process-level memory limits.

### G15

**Sobek** — [primary source](https://github.com/grafana/sobek).

Evidence level: search-discovery; deeper qualification open. Inspected/discovered 2026-10-07.

Observed: Discovered as a Goja-derived JS runtime; not deeply qualified in this pass.

Proposed route: **wrap**. Role: Alternative JS experiment.

Open qualification gate: Inspect current APIs/license and run the same dependency-closure corpus before comparing with Node and Goja.

### G16

**esbuild Go API** — [primary source](https://esbuild.github.io/api/).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: The public API covers building and transforming code, including browser Wasm use; it is not the chosen rich editing contract.

Proposed route: **reuse**. Role: Provider/UI packaging helper.

Open qualification gate: Use public APIs for bundling only; inventory dynamic imports and runtime assets left outside the bundle.

### G17

**Clang tooling interfaces** — [primary source](https://clang.llvm.org/docs/Tooling.html).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Clang offers different integration surfaces with different stability and AST-access tradeoffs.

Proposed route: **worker/bind**. Role: C/C++ full analysis route.

Open qualification gate: Prototype a pinned LibTooling helper for full detail; measure any libclang-only adapter's missing fields.

### G18

**Rust-analyzer architecture** — [primary source](https://rust-analyzer.github.io/book/contributing/architecture.html).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Documents syntax and HIR boundaries, configuration inputs and one-to-many syntax/semantic mappings.

Proposed route: **worker**. Role: Rust syntax/semantic route.

Open qualification gate: Pin a helper against internal APIs; preserve macro provenance, cfg variants and proc-macro isolation.

### G19

**LibCST metadata** — [primary source](https://libcst.readthedocs.io/en/latest/metadata.html).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Metadata providers associate information with immutable CST nodes; wrapper copying affects object identity.

Proposed route: **worker**. Role: Python editing route.

Open qualification gate: Export provider-local identities with snapshot mappings; combine with a separate type-analysis provider where needed.

### G20

**Official Tree-sitter Go bindings** — [primary source](https://github.com/tree-sitter/go-tree-sitter).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: The binding owns C allocations and explicitly requires Close on several object classes.

Proposed route: **bind**. Role: Supplementary parser only.

Open qualification gate: Audit every native lifetime and grammar license; never substitute its syntax tree for required semantic coverage.

### G21

**Turso Go driver** — [primary source](https://pkg.go.dev/turso.tech/database/tursogo).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Observed v0.8.2 uses purego to invoke a Rust implementation through a C ABI; no cgo does not remove native artifacts.

Proposed route: **bind**. Role: Preferred database qualification candidate.

Open qualification gate: Pin engine, driver and platform payloads together; verify commit, cancellation, sync, backup and crash semantics.

### G22

**Turso platform libraries** — [primary source](https://github.com/tursodatabase/turso-go-platform-libs).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Repository packages precompiled platform-specific libraries for the Go route.

Proposed route: **bind**. Role: Native payload closure.

Open qualification gate: Record extraction/loading, ABI, checksums, executable-directory permissions and unsupported targets.

### G23

**modernc SQLite** — [primary source](https://pkg.go.dev/modernc.org/sqlite).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Cgo-free translated SQLite; package documentation calls out libc version coupling and third-party code beyond the module graph.

Proposed route: **wrap**. Role: Alternative database profile.

Open qualification gate: Qualify exact engine/features, libc pairing, target support, footprint and backup behavior separately from Turso.

### G24

**ncruces SQLite** — [primary source](https://github.com/ncruces/go-sqlite3).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Current repository describes wasm2go translation and connection-level concurrency restrictions, rather than its older wazero backend.

Proposed route: **wrap**. Role: Alternative database profile.

Open qualification gate: Pin actual backend, VFS, connection ownership and memory profile; do not reuse assumptions from old releases.

### G25

**zombiezen SQLite** — [primary source](https://pkg.go.dev/zombiezen.com/go/sqlite).

Evidence level: search-discovery; deeper qualification open. Inspected/discovered 2026-10-07.

Observed: Discovery candidate for a cgo-free direct SQLite interface and backup operations.

Proposed route: **wrap**. Role: Alternative direct SQLite API.

Open qualification gate: Read exact version APIs and underlying engine closure; compare explicit transactions with database/sql behavior.

### G26

**purego** — [primary source](https://github.com/ebitengine/purego).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Provides native calls without cgo on supported targets; platform tiers and ABI restrictions differ.

Proposed route: **bind**. Role: FFI dependency.

Open qualification gate: Test callbacks, calling convention, library loading, Go pointer lifetimes and foreign-thread behavior per target.

### G27

**cgo rules** — [primary source](https://pkg.go.dev/cmd/cgo).

Evidence level: search-discovery; deeper qualification open. Inspected/discovered 2026-10-07.

Observed: Official pointer and call rules govern any cgo adapter; use them as a required audit input.

Proposed route: **bind**. Role: Alternative explicit FFI route.

Open qualification gate: Review runtime/cgo.Handle and Pinner use, retained pointers, callback reentrancy, cancellation and sanitizer builds.

### G28

**wazero** — [primary source](https://github.com/tetratelabs/wazero).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Repository redirects to wazero/wazero and describes a cgo-free runtime; compiler and interpreter target support differ.

Proposed route: **wrap**. Role: Optional native Wasm worker runtime.

Open qualification gate: Read go.mod before pinning the import path; qualify memory/time limits and every host capability.

### G29

**go-git v6** — [primary source](https://github.com/go-git/go-git).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Current README uses github.com/go-git/go-git/v6 and exposes plumbing plus custom storage.

Proposed route: **wrap**. Role: Preferred Git projection candidate.

Open qualification gate: Run compatibility fixtures for chosen features; keep the harness commit authority outside Git porcelain.

### G30

**go-git compatibility matrix** — [primary source](https://github.com/go-git/go-git/blob/main/COMPATIBILITY.md).

Evidence level: search-discovery; deeper qualification open. Inspected/discovered 2026-10-07.

Observed: Feature compatibility must be checked against the selected version and required Git operations.

Proposed route: **reference**. Role: Git acceptance input.

Open qualification gate: Test object format, shallow/partial repositories, submodules, filters, signatures, worktrees and atomic refs as applicable.

### G31

**git2go/libgit2** — [primary source](https://github.com/libgit2/git2go).

Evidence level: search-discovery; deeper qualification open. Inspected/discovered 2026-10-07.

Observed: Discovery candidate with native libgit2 coupling.

Proposed route: **bind**. Role: Alternative Git integration.

Open qualification gate: Pin matching library/binding revisions, thread/ownership rules and packaging; compare with a controlled Git CLI adapter.

### G32

**go-fuse** — [primary source](https://github.com/hanwen/go-fuse).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Provides a Go FUSE interface, including documented macOS considerations; deployment remains host-specific.

Proposed route: **wrap**. Role: Optional filesystem projection.

Open qualification gate: Verify kernel/userspace prerequisites and exact OS support; stress rename, mmap, fsync, invalidation and shutdown.

### G33

**Protoactor Go** — [primary source](https://github.com/asynkron/protoactor-go).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Provides actor messaging and supervision mechanisms.

Proposed route: **compare/wrap**. Role: Actor framework experiment.

Open qualification gate: Evaluate bounded bytes, fairness, durable turns and generation fences; do not infer harness recovery semantics from actor APIs.

### G34

**Ergo** — [primary source](https://github.com/ergo-services/ergo).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Current README presents a pure-Go actor framework with supervision and MIT licensing.

Proposed route: **compare/wrap**. Role: Actor framework experiment.

Open qualification gate: Pin the exact revision and all notices; evaluate queues, persistence boundaries, remote authority and footprint independently.

### G35

**errgroup** — [primary source](https://pkg.go.dev/golang.org/x/sync/errgroup).

Evidence level: search-discovery; deeper qualification open. Inspected/discovered 2026-10-07.

Observed: Discovery candidate for grouped goroutines and cancellation.

Proposed route: **reuse**. Role: Structured worker helper.

Open qualification gate: Verify SetLimit behavior, parent cancellation and nested waits; place global admission before goroutine creation.

### G36

**Salsa algorithm** — [primary source](https://salsa-rs.github.io/salsa/reference/algorithm.html).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Tracks query dependencies and revision changes, with reuse when outputs remain equivalent.

Proposed route: **algorithm-port**. Role: Incremental engine reference.

Open qualification gate: Implement a Go receipt engine for branching snapshots and negative predicates; document departures from Salsa's revision model.

### G37

**Firecracker Go SDK** — [primary source](https://github.com/firecracker-microvm/firecracker-go-sdk).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Controls Firecracker and documents networking/setup requirements; SDK feature coverage is not complete.

Proposed route: **wrap**. Role: MicroVM control candidate.

Open qualification gate: Pin VMM/jailer/guest artifacts; test KVM checks, network setup, fencing and full resource cleanup.

### G38

**Podman Go bindings** — [primary source](https://github.com/podman-container-tools/podman/blob/main/pkg/bindings/README.md).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Current examples use go.podman.io/podman/v6; bindings require a running Podman service.

Proposed route: **wrap**. Role: Container comparison backend.

Open qualification gate: Pin service/API versions; use remote build profile where qualified; restrict socket access and verify rootless behavior.

### G39

**gVisor Go SDK** — [primary source](https://gvisor.dev/docs/sdk/go/).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Official API reference labels the SDK experimental and requires runsc.

Proposed route: **wrap**. Role: Experimental isolation candidate.

Open qualification gate: Keep outside initial production claim; qualify runtime prerequisites and cancellation independently of examples.

### G40

**Go Landlock** — [primary source](https://github.com/landlock-lsm/go-landlock).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Wraps Linux Landlock restrictions, whose available rights depend on kernel support.

Proposed route: **wrap**. Role: Linux defense layer.

Open qualification gate: Read thread-synchronization and ABI behavior; fail closed when required restrictions cannot be installed.

### G41

**os/exec** — [primary source](https://pkg.go.dev/os/exec).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Supports context cancellation and WaitDelay, but complete descendant control needs a host-specific policy.

Proposed route: **reuse**. Role: Process adapter foundation.

Open qualification gate: Implement process-group/job/cgroup ownership, bounded output draining and explicit descendant settlement.

### G42

**creack/pty** — [primary source](https://github.com/creack/pty).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Provides pseudo-terminal support with platform-specific implementation files.

Proposed route: **wrap**. Role: Unix PTY candidate.

Open qualification gate: Test terminal resizing, blocked readers, signals and session cleanup; select a separate Windows ConPTY route.

### G43

**OpenAI Go SDK** — [primary source](https://github.com/openai/openai-go).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Current import path is github.com/openai/openai-go/v3; exposes streaming Responses APIs.

Proposed route: **wrap**. Role: Model transport candidate.

Open qualification gate: Pin SDK; inspect retry defaults and request IDs; route all tool calls through harness validation and effect journaling.

### G44

**Anthropic Go SDK** — [primary source](https://github.com/anthropics/anthropic-sdk-go).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Official Go SDK is available with its own minimum Go version and feature surface.

Proposed route: **wrap**. Role: Model transport candidate.

Open qualification gate: Implement normalized stream states and ambiguous-outcome policy; avoid implicit autonomous filesystem/tool execution.

### G45

**Google GenAI Go SDK** — [primary source](https://github.com/googleapis/go-genai).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Official module is google.golang.org/genai and supports Google's generative-model APIs.

Proposed route: **wrap**. Role: Model transport candidate.

Open qualification gate: Pin API family and SDK, capture usage and finish states, and isolate credential routing from durable requests.

### G46

**Official MCP Go SDK** — [primary source](https://github.com/modelcontextprotocol/go-sdk).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: SDK publishes protocol-version support and OAuth primitives; current documentation includes feature deprecations.

Proposed route: **wrap**. Role: Tool protocol candidate.

Open qualification gate: Negotiate exact protocol capabilities; keep authentication, tool authority and data provenance separate.

### G47

**fxamacker CBOR** — [primary source](https://github.com/fxamacker/cbor).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Supports deterministic encoding options and bounded decoding with duplicate-key checks.

Proposed route: **wrap**. Role: Durable encoding candidate.

Open qualification gate: Define the harness canonical subset and unknown-field rules; compare exact C/Go/browser golden bytes.

### G48

**Protobuf canonicalization warning** — [primary source](https://protobuf.dev/programming-guides/serialization-not-canonical/).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Official documentation states deterministic protobuf serialization is not a canonical content representation.

Proposed route: **reference**. Role: Transport/hash separation.

Open qualification gate: Use a separate versioned canonical object encoding for hashes; reserve protobuf for negotiated transport if chosen.

### G49

**Pebble** — [primary source](https://github.com/cockroachdb/pebble).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Offers snapshots and explicit on-disk format versions; format upgrades constrain compatibility.

Proposed route: **wrap**. Role: Optional disposable-index store.

Open qualification gate: Avoid a second authoritative store initially; test snapshot closure, compaction and recoverable cache rebuilds.

### G50

**Bleve vector extension** — [primary source](https://github.com/blevesearch/bleve/blob/master/docs/vectors.md).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Documented vector integration requires a FAISS native library and build configuration.

Proposed route: **bind**. Role: Optional vector profile.

Open qualification gate: Separate lexical and vector dependency closure; benchmark exact scoped search before adding this profile.

### G51

**Go WebAssembly** — [primary source](https://go.dev/wiki/WebAssembly).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Documents js/wasm and the compiler-matched wasm_exec.js support file.

Proposed route: **reuse**. Role: Browser Go runtime route.

Open qualification gate: Pin runtime script with binary; test workers, async callbacks, storage limits and cancellation on real browsers.

### G52

**SQLite Wasm persistence** — [primary source](https://www.sqlite.org/wasm/doc/trunk/persistence.md).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Documents OPFS VFS choices and worker/browser constraints.

Proposed route: **JS bridge**. Role: Browser database candidate.

Open qualification gate: Qualify locking, quotas, private mode, durability and abrupt tab termination; advertise unsupported operations explicitly.

### G53

**TinyGo language support** — [primary source](https://tinygo.org/docs/reference/lang-support/).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: The retrieved support page is old and explicitly warns of incomplete details; compilation alone does not establish behavior.

Proposed route: **experiment**. Role: Reduced runtime experiment.

Open qualification gate: Pin a current release and execute the complete required package/semantic corpus before any support claim.

### G54

**coder/websocket** — [primary source](https://github.com/coder/websocket).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Repository documents context integration, close handling and Wasm support.

Proposed route: **wrap**. Role: Browser/native stream transport.

Open qualification gate: Test bounded messages, reconnect cursors, origin checks and backpressure; durable delivery stays in the harness.

### G55

**testing/synctest** — [primary source](https://pkg.go.dev/testing/synctest).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Provides a test bubble with fake time and durable-blocking rules; real I/O is outside parts of that model.

Proposed route: **reuse**. Role: Clock/concurrency test helper.

Open qualification gate: Combine with explicit transition scheduling; do not call it exhaustive interleaving exploration.

### G56

**rapid** — [primary source](https://pkg.go.dev/pgregory.net/rapid).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Provides generated inputs and shrinking for Go tests.

Proposed route: **reuse**. Role: Property-test candidate.

Open qualification gate: Build model-based operation sequences with retained seeds; distinguish test framework from protocol proof.

### G57

**Gobra paper** — [primary source](https://arxiv.org/pdf/2105.13840).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Permission-based specifications connect Go state, interfaces and concurrency to a verification backend.

Proposed route: **research**. Role: Optional small-kernel verification.

Open qualification gate: Start with bounded broker ownership examples; report supported language subset and assumptions separately from the full system.

### G58

**Static race/deadlock analysis paper** — [primary source](https://arxiv.org/pdf/2004.12859).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Studies behavioral models combining Go shared-memory and channel communication for safety/liveness analysis.

Proposed route: **research**. Role: Concurrency abstraction reference.

Open qualification gate: Extract finite broker/worker protocols; validate abstraction correspondence and leave unsupported Go features explicit.

### G59

**Go plugin package** — [primary source](https://pkg.go.dev/plugin).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Plugins have strict build compatibility requirements and cannot be unloaded.

Proposed route: **reject-default**. Role: Self-update comparison.

Open qualification gate: Use staged process replacement and durable frame migration instead of in-process plugin upgrades.

### G60

**go-tuf v2** — [primary source](https://github.com/theupdateframework/go-tuf).

Evidence level: primary documentation inspected. Inspected/discovered 2026-10-07.

Observed: Current project distinguishes v2 from deprecated legacy code and implements TUF metadata/update mechanisms.

Proposed route: **wrap**. Role: Signed release metadata candidate.

Open qualification gate: Add harness version-set compatibility and authority checks; test expiry, rollback, key rotation and offline recovery.

### G61

**Go security guidance** — [primary source](https://go.dev/doc/security/best-practices).

Evidence level: search-discovery; deeper qualification open. Inspected/discovered 2026-10-07.

Observed: Official guidance is an input to dependency and vulnerability maintenance.

Proposed route: **reuse**. Role: Supply-chain qualification input.

Open qualification gate: Pin tools, retain SBOM/native payload provenance and run govulncheck on the actual build profile.

### G62

**Niwa** — [primary source](https://github.com/secemp9/niwa).

Evidence level: retrieval blocked. Inspected/discovered 2026-10-07.

Observed: Direct source retrieval failed in this run; no new implementation claim is made about the repository.

Proposed route: **reference/port**. Role: User-nominated design inspiration.

Open qualification gate: Obtain an accessible pinned snapshot, map constrained-object behavior, and check licenses before porting code.

### G63

**Bubble Tea v2** — [primary source](https://github.com/charmbracelet/bubbletea).

Evidence level: search-discovery; deeper qualification open. Inspected/discovered 2026-10-07.

Observed: Discovery results use charm.land/bubbletea/v2; not required by the broker.

Proposed route: **wrap**. Role: Optional native terminal UI.

Open qualification gate: Pin current module and terminal support; keep state transitions in the broker, not the UI event loop.

### G64

**Wails v3** — [primary source](https://v3.wails.io/guides/build/linux/).

Evidence level: search-discovery; deeper qualification open. Inspected/discovered 2026-10-07.

Observed: Discovery documentation lists native webview/toolchain requirements; do not call the whole application dependency-free.

Proposed route: **wrap**. Role: Optional desktop shell.

Open qualification gate: Verify release maturity and OS runtime closure; compare with browser UI before adopting.

### G65

**OpenTelemetry Go** — [primary source](https://opentelemetry.io/docs/languages/go/).

Evidence level: search-discovery; deeper qualification open. Inspected/discovered 2026-10-07.

Observed: Official Go observability documentation is available; telemetry is not the authoritative event log.

Proposed route: **wrap**. Role: Optional export adapter.

Open qualification gate: Bound queues/cardinality, redact labels and test exporter failure without blocking cancellation.

## Evidence limits

Detailed current TypeScript API source paths and Niwa source retrieval were blocked. No stable current TypeScript Go embedding API or new Niwa implementation detail is asserted. TinyGo's retrieved support page is older than this research date; actual current-package qualification remains necessary. Search results with irrelevant content were discarded. Upstream performance and security descriptions were not adopted as harness measurements.

License labels in observations are preliminary source facts, not a complete transitive license audit. Every selected dependency needs an exact pin and complete notices inventory. Browser support, no-cgo support and native-library-free deployment are separate qualifications.

<!-- revision-2-start -->

## Revision 2: deeper API and language qualification

25 additional records bring this catalog to 90. Recorded 2026-10-08 Europe/Paris; the original records retain their earlier dates/evidence status. Primary API documentation and selected source sections inform the proposed adapters; they are not implementation or benchmark results.

### G66 — database/sql lifecycle API

- Source: [database/sql lifecycle API](https://pkg.go.dev/database/sql).
- Route / role: **wrap** / Connection/transaction adapter.
- Inspected observation: Transactions bind to one connection; Raw access is limited to its callback. Cancellation support also depends on the driver.
- Qualification gate: Bound connections/rows and distinguish driver guarantees from requested options.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G67 — Turso v0.8.2 driver implementation

- Source: [Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go).
- Route / role: **source-audit/wrap** / Pinned storage implementation input.
- Inspected observation: The inspected BeginTx ignores TxOptions and issues BEGIN; Commit calls execution with a background context. These facts do not establish the engine isolation level.
- Qualification gate: Reject unsupported options, define publication settlement and test the exact pinned engine/driver pair.
- Evidence: pinned implementation sections inspected; recorded 2026-10-08.

### G68 — purego callback and ABI API

- Source: [purego callback and ABI API](https://pkg.go.dev/github.com/ebitengine/purego).
- Route / role: **bind** / Native-call lifecycle.
- Inspected observation: NewCallback allocations are documented as unreleased and limited per process. RegisterFunc cannot verify matching native signatures or struct layout.
- Qualification gate: Use bounded stable callbacks, explicit native ownership and ABI fixtures; recycle isolated workers if needed.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G69 — errgroup execution API

- Source: [errgroup execution API](https://pkg.go.dev/golang.org/x/sync/errgroup).
- Route / role: **reuse** / Structured task helper.
- Inspected observation: Go can block waiting for configured capacity; TryGo provides nonblocking admission. The derived context is cancelled when Wait returns.
- Qualification gate: Keep global admission outside nested group submission and test join/cancellation ownership.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G70 — Weighted semaphore API

- Source: [Weighted semaphore API](https://pkg.go.dev/golang.org/x/sync/semaphore).
- Route / role: **reuse** / Single-resource reservation helper.
- Inspected observation: Acquire waits for weight or cancellation; failed acquisition leaves the semaphore unchanged.
- Qualification gate: Implement vector admission separately and release acquired resources on partial reservation failure.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G71 — Traversal-resistant Go file access

- Source: [Traversal-resistant Go file access](https://go.dev/blog/osroot).
- Route / role: **reuse** / Workspace path operations.
- Inspected observation: os.Root constrains traversal through relative paths/symlinks but does not itself exclude mount traversal.
- Qualification gate: Combine descriptor-relative access with mount policy, writable-layer ownership and platform tests.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G72 — Go Landlock enforcement API

- Source: [Go Landlock enforcement API](https://pkg.go.dev/github.com/landlock-lsm/go-landlock/landlock).
- Route / role: **wrap** / Host enforcement qualification.
- Inspected observation: BestEffort may return success without available restrictions. Documented thread and network limitations depend on ABI and setup.
- Qualification gate: Require the actual enforced rights set, fail closed for mandatory capabilities and test native-thread initialization order.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G73 — wazero runtime configuration

- Source: [wazero runtime configuration](https://pkg.go.dev/github.com/tetratelabs/wazero).
- Route / role: **wrap** / Bounded Wasm execution.
- Inspected observation: Memory limits apply per memory; cancellation-triggered module closure requires explicit configuration and is disabled by default.
- Qualification gate: Charge aggregate memory and compiled caches, bound host calls and discard cancelled module handles.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G74 — Go AST inspector Cursor API

- Source: [Go AST inspector Cursor API](https://pkg.go.dev/golang.org/x/tools/go/ast/inspector).
- Route / role: **reuse** / Go syntax traversal.
- Inspected observation: Cursor supports parent/child/sibling traversal and source-position lookup over Go syntax trees.
- Qualification gate: Treat indexes and cursors as snapshot-local, and retain all non-AST source information separately.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G75 — Eclipse JDT ASTParser

- Source: [Eclipse JDT ASTParser](https://help.eclipse.org/latest/topic/org.eclipse.jdt.doc.isv/reference/api/org/eclipse/jdt/core/dom/ASTParser.html).
- Route / role: **worker** / Java provider.
- Inspected observation: Bindings require project/environment and source-unit configuration; parser settings reset after tree creation.
- Qualification gate: Reapply immutable configuration per job, export complete required structure/bindings and validate rewrites.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G76 — Roslyn syntax model

- Source: [Roslyn syntax model](https://learn.microsoft.com/en-us/dotnet/csharp/roslyn-sdk/work-with-syntax).
- Route / role: **worker** / C# provider.
- Inspected observation: Syntax includes nodes, tokens and trivia, including malformed-input representations, with immutable trees.
- Qualification gate: Export tokens/trivia explicitly, bind semantic models to project snapshots and measure retained solution memory.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G77 — SwiftSyntax

- Source: [SwiftSyntax](https://github.com/swiftlang/swift-syntax).
- Route / role: **worker** / Swift syntax provider.
- Inspected observation: Provides source-accurate syntax and macro-related structures; releases align with language/tooling versions.
- Qualification gate: Add separate compiler semantic evidence and expansion provenance; qualify exact toolchain pairing.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G78 — Kotlin Analysis API

- Source: [Kotlin Analysis API](https://kotlin.github.io/analysis-api/fundamentals.html).
- Route / role: **worker** / Kotlin semantic provider.
- Inspected observation: KaSession and dependent objects have analysis/read-action lifetimes; symbol pointers can restore into another session with possible absence.
- Qualification gate: Export durable facts within valid sessions and treat restoration failure as unresolved correspondence.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G79 — PHP-Parser

- Source: [PHP-Parser](https://github.com/nikic/PHP-Parser).
- Route / role: **worker** / PHP syntax/edit provider.
- Inspected observation: Supports partial ASTs, locations, traversal and formatting-preserving transformations for selected edits.
- Qualification gate: Pair with a separately qualified semantic analyzer; test required language versions and printer fallbacks.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G80 — Ruby Prism API

- Source: [Ruby Prism API](https://ruby.github.io/prism/rb/Prism.html).
- Route / role: **worker/bind** / Ruby syntax provider.
- Inspected observation: Offers AST/token parsing, comments and source-referenced serialization interfaces.
- Qualification gate: Pin serialization and encoding, preserve dynamic-semantic uncertainty and compare C-binding versus Ruby-worker closure.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G81 — goccy/go-yaml

- Source: [goccy/go-yaml](https://github.com/goccy/go-yaml).
- Route / role: **wrap** / Structured configuration provider.
- Inspected observation: Exposes tokenizer/parser interfaces and source-oriented editing facilities beyond plain decode/encode.
- Qualification gate: Test aliases, anchors, comments, tags, merge behavior and exact source preservation per operation.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G82 — pg_query_go

- Source: [pg_query_go](https://github.com/pganalyze/pg_query_go).
- Route / role: **bind/worker** / PostgreSQL SQL syntax provider.
- Inspected observation: Uses PostgreSQL parser source through a cgo extension and returns its native parse structure.
- Qualification gate: Pin PostgreSQL grammar/version, retain original tokens and add catalog-aware semantics separately.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G83 — go-git reference storage API

- Source: [go-git reference storage API](https://pkg.go.dev/github.com/go-git/go-git/v6/plumbing/storer).
- Route / role: **wrap** / Conditional Git projection.
- Inspected observation: ReferenceStorer exposes CheckAndSetReference; its value comparison is distinct from harness generation identity.
- Qualification gate: Keep projection journal and ABA protection in the harness; test backend atomicity and multi-ref behavior.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G84 — JSON Schema Go compiler

- Source: [JSON Schema Go compiler](https://pkg.go.dev/github.com/santhosh-tekuri/jsonschema/v6).
- Route / role: **wrap** / Tool-schema validation.
- Inspected observation: Compiler supports custom resource loaders; some assertions are opt-in depending on schema draft.
- Qualification gate: Use an immutable allowlisted loader, explicit draft/assertions and bounded validation under hostile inputs.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G85 — CEL-Go evaluation API

- Source: [CEL-Go evaluation API](https://pkg.go.dev/github.com/google/cel-go/cel).
- Route / role: **wrap** / Optional plan predicate evaluator.
- Inspected observation: CostLimit bounds an operation-cost metric rather than memory; context checks and extensions need separate configuration.
- Qualification gate: Supply immutable receipt-bearing inputs, forbid ambient I/O and preserve unknown/error as distinct from false.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G86 — Connect Go streaming

- Source: [Connect Go streaming](https://connectrpc.com/docs/go/streaming/).
- Route / role: **wrap** / Optional broker RPC transport.
- Inspected observation: Streaming depends on HTTP/proxy behavior; bidirectional streams require end-to-end HTTP/2 support.
- Qualification gate: Use application receipts/cursors for delivery semantics and qualify browser-client features separately.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G87 — Go module reference

- Source: [Go module reference](https://go.dev/ref/mod).
- Route / role: **reuse** / Hermetic dependency closure.
- Inspected observation: Module resolution, proxy configuration, vendoring and toolchain directives affect build inputs and network access.
- Qualification gate: Separate acquisition from offline build; pin local replacements and verify provider/native assets beyond modules.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G88 — OpenAI Go request options

- Source: [OpenAI Go request options](https://github.com/openai/openai-go/blob/main/option/requestoption.go).
- Route / role: **wrap** / Retry and timeout policy.
- Inspected observation: The SDK exposes request retry controls and limits; source-level behavior is an input to harness retry decisions.
- Qualification gate: Own the retry budget in the operation protocol and record every transport attempt separately.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G89 — MCP Go operation API

- Source: [MCP Go operation API](https://pkg.go.dev/github.com/modelcontextprotocol/go-sdk/mcp).
- Route / role: **wrap** / Protocol operation lifecycle.
- Inspected observation: Provides tool/session/cancellation interfaces and versioned protocol types.
- Qualification gate: Map cancellation to harness settlement rather than assuming external work was undone.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

### G90 — Sobek runtime API

- Source: [Sobek runtime API](https://pkg.go.dev/github.com/grafana/sobek).
- Route / role: **wrap** / Embedded JS qualification.
- Inspected observation: Runtime use is single-goroutine; Interrupt affects JavaScript execution but not native Go callbacks, and interruption affects pending jobs.
- Qualification gate: Use a runtime event loop, fenced host completions and process containment for hard limits.
- Evidence: primary API documentation inspected; recorded 2026-10-08.

