# Go Agent Harness — detailed alternative architecture and backlog

Design revision 2 · Research records: 2026-10-07 UTC / 2026-10-08 Europe/Paris · Status: **proposed architecture; implementation open**.

This is the Go counterpart to the [C Agent Harness design](../c-agent-harness-design/README.md). It preserves the complete AST, actor, revision, storage, isolation, self-modification, context, planning, documentation and recovery requirements. It adds concrete Go integration routes and qualification work rather than substituting a list of libraries for the contracts.

**431 open tasks: all 299 C obligations mapped explicitly, plus 48 initial Go tasks and 84 deeper implementation tasks.** The package catalog contains **90 candidate/source records**, with evidence levels, reuse/wrap/bind/worker/port decisions and open qualification gates. The research log records 125 query strings, plus the catalog's direct primary-source inspections. Counts describe this research package, not implemented features.

## Start here

**New:** [14 implementation dossiers](implementation/README.md) deepen the package/API contracts, algorithms, failure cases and acceptance work. Read the [revision-2 research findings](research/revision-2-findings.md) and [change history](CHANGELOG.md).

1. [Go decision and scope](00-go-decision-and-scope.md) — architecture recommendation and C-versus-Go implications.
2. [Reuse, port and custom decisions](12-reuse-port-and-custom-decisions.md) — what to adopt, wrap, bind, port or write.
3. [Package and primary-source catalog](research/package-catalog.md) — current API/package observations and their limits.
4. [Implementation order](14-implementation-order.md) — integration waves and concrete exit gates.
5. [Complete backlog](backlog/README.md) — 38 inherited workstreams and additional Go work.

## Architecture files

| File | Scope |
|---|---|
| [00 — Decision and scope](00-go-decision-and-scope.md) | Requirements, deployment claims and language decision gate |
| [01 — Modules and contracts](01-modules-and-contracts.md) | Packages, process boundaries, atomicity and ownership |
| [02 — Actors and progress](02-runtime-actors-and-progress.md) | Durable turns, messages, scheduling, cancellation and admission |
| [03 — Storage and Git](03-revisions-storage-and-git.md) | Turso, alternatives, packed graphs, history and projection |
| [04 — Language protocol](04-full-fidelity-language-protocol.md) | Native schemas, identity, correspondence and worker lifecycle |
| [05 — Go AST/types/SSA](05-go-ast-types-ssa-and-edits.md) | Go project configuration and semantic editing in depth |
| [06 — Other language routes](06-markdown-and-other-language-routes.md) | Markdown, Babel/TS, C/C++, Rust, Python; expanded providers in the dossiers |
| [07 — Queries and transforms](07-incremental-queries-and-transformations.md) | Negative reads, cache validity, composition and conflicts |
| [08 — Context and plans](08-context-plans-and-documentation.md) | Invocation manifests, compaction, planning and docs enforcement |
| [09 — Operations and isolation](09-operations-isolation-and-authority.md) | SDKs, tools, PTYs, descendants, workspaces and permissions |
| [10 — Memory and browser](10-memory-browser-and-deployment.md) | GC, aliases, native memory, JS bridge and deployment profiles |
| [11 — Upgrades and restore](11-upgrades-recovery-and-version-sets.md) | Version sets, activation, backup closure and clean-host recovery |
| [12 — Reuse/port/custom](12-reuse-port-and-custom-decisions.md) | Component decisions and dependency qualification |
| [13 — Verification](13-verification-and-benchmark-contract.md) | Shared state model, fault outcomes and benchmark evidence |
| [14 — Implementation order](14-implementation-order.md) | Entry dependencies, integration waves and exit gates |
| [15 — Language acceptance](15-language-acceptance-matrix.md) | Full-field, semantic, edit and profile coverage |
| [16 — Interface sketches](16-interface-and-protocol-sketches.md) | Concrete proposed Go types and protocol algorithms |
| [17 — Open decisions](17-open-decisions-and-research-limits.md) | Unresolved choices, blocked sources and evidence limits |

## Backlog and research data

- [Task index](backlog/README.md), [48 initial Go tasks](backlog/go-specific.md), and [84 deeper tasks](implementation/tasks.json).
- [Machine-readable tasks](backlog/tasks.json) and [C-to-Go coverage](backlog/coverage.json).
- [Package catalog](research/package-catalog.md), [source records](research/sources.json), and [query log](research/search-log.json).
- [Go-specific papers and inherited theory](research/go-specific-papers.md).
- [Artifact validation report](validation-report.json).

The 77 original contract-gap research notes remain linked per task in the combined package. Their theory is reused with explicit Go adaptations. This pass does not claim to have independently reproduced every paper or installed/tested every dependency.

## Proposed architecture

Use Go for the control plane and explicit durable state machines. Use rich language providers through versioned interfaces, retaining every required native field and correspondence. Keep selected objects inaccessible to raw-file writes. Validate positive and negative query receipts before publication. Replace running executables through independent supervision and compatible checkpoints; preserve clean-host restoration separately from local history.

“Pure Go,” “no cgo,” “one executable,” “offline,” and “no external runtime dependencies” are separate properties in this plan. Each profile must prove its own closure and capabilities. No measured footprint, build speed, throughput or production security result is claimed yet.

## Validation and reproducibility

The validator checks all 299 mappings, 431 unique task IDs, open status, prerequisite references/acyclicity, research references and local links. It does not execute the proposed Go harness. The interface snippets are design sketches; the workspace had no Go compiler. Full implementation, package qualification, fault testing and benchmarking remain open tasks.

The combined archive preserves the C design beside this directory so cross-links and inherited research remain usable. Run `python3 tools/build_backlog.py`, then `python3 tools/build_revision2.py`, then `python3 tools/validate_plan.py` from this directory to regenerate and validate the backlog. Files in `tools/` reproduce the backlog and validate the planning artifact; they are authoring utilities, not harness code.
