# Builds Dependencies and Packaging

Status: proposed C17 native/Wasm foundation. Numerical build and footprint budgets will be selected from measured baselines.

## Build boundaries

Separate the shared runtime, native/browser host adapters, object broker, database integration, compiler/language workers, protocol generation, tests and examples. The everyday core edit loop should not rebuild every optional compiler stack without a dependency reason.

Fast incremental builds and complete tooling can coexist through explicit dependency boundaries, cached artifacts and correct invalidation. Report clean toolchain builds separately from ordinary harness rebuilds. A prebuilt dependency still contributes installation, provenance and maintenance obligations.

## Build manifest

Record source revisions, generated inputs, compiler/linker identities, targets, flags, dependencies, schema generators, environment inputs and artifact hashes. Include the selected Turso build and each language provider. Capture include/define/configuration inputs that affect semantic analysis as well as binary output.

Nix-style declared inputs and Git-style content/history inspire the design; adoption of Nix itself is not required. A manifest is only as complete as its captured inputs. Mark external and non-hermetic observations explicitly and scope reproducibility claims accordingly.

## Incremental correctness

Cache keys incorporate all relevant build inputs. Header, flag, target, generator and dependency changes invalidate the appropriate outputs. Query caches and build caches are related but distinct: a source edit can leave one artifact unchanged while invalidating documentation or semantic facts.

Test both cache reuse and required invalidation. An impressive rebuild time obtained by using stale outputs fails the requirement. Preserve raw build logs and manifests with benchmark evidence.

## C and ABI conventions

Choose diagnostics, warning policy, error representation, ownership notation, allocation APIs and thread assumptions. Define ABI versioning, struct size negotiation where used, integer widths, byte order for serialization, and feature detection. Do not serialize in-memory C structs as a portable wire format without an explicit encoding.

Generate bindings and validators from versioned schemas where appropriate. Treat generated files as build outputs with source/generator provenance. A generator update can affect runtime compatibility even when handwritten C source did not change.

## Dependency accounting

Inventory execution, build-time, optional and remote dependencies separately. Include libraries, language grammars/plugins, runtime engines, compilers, TLS/HTTP facilities, database engines, loaders, guest images and host prerequisites. Record licenses, provenance, patch process and packaging constraints.

Static linking can improve deployment convenience but does not remove dependencies. A C interface can wrap Rust or JavaScript implementations without making the entire distribution C. Keep these facts visible in profiles and claims.

## Distribution profiles

Package a defined runtime profile, optional language-tooling bundles, development tools and recovery materials. Include manifests describing capabilities and unsupported operations. A clean-host installation fixture should use a documented compatible host and report any downloaded or separately provisioned components.

The CLI should cover run, inspect, validate, history, export, candidate review, activation and rollback, with structured output suitable for automation. Operator actions need the same authenticated revision-aware semantics as other mutations.

## Release and recovery provenance

Decide artifact integrity/signing policy, trusted update roots, version-set compatibility and rollback retention. Keep the launcher and recovery path usable independently of a failed main runtime. Release upgrades must test state and schema compatibility, not just whether the new executable starts.

Distribute operation and recovery documentation in Markdown with the exact release. Retain decoding information for supported historical checkpoints. Define the supported migration window explicitly.

## Measurements

Measure cold clean build, warm clean build where useful, incremental C edit, shared header edit, schema change, language-provider update, packaging, native startup, browser startup and sandbox startup separately. Report hardware, parallelism, cache state, flags and variance. Set budgets from evidence, then gate meaningful regressions.

Related: [storage dependencies](06-storage-turso-and-git.md), [browser profiles](18-browser-and-deployment-profiles.md), [validation](21-validation-benchmarks-and-demos.md), [references](24-references-and-comparisons.md).
