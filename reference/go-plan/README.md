# Go plan reference library

A local copy of every external package, repository, paper, document and specification that `go-agent-harness-plan/` names or links. That includes the G01–G90 package catalog, the G57/G58 papers, the inherited P01–P31 theory papers cited by URL, projects named only in research search logs, and C-baseline items quoted in the backlog. Everything here is fetched data. Only `manifest.tsv`, `fetch.sh` and `README.md` are tracked.

`../go.mod` (`module sting.reference`) keeps all cloned Go code under `reference/` out of the worktree's Go module.

## Layout

| Path | Contents |
|---|---|
| `repos/<owner>__<repo>[@ref]/` | Shallow `--depth 1 --single-branch` clones. Vanity hosts are prefixed with the host, e.g. `go.googlesource.com__tools` and `gitlab.com__cznic__sqlite`. |
| `papers/<ID>-<slug>.pdf` + `.txt` | Papers, with text extracted by `pdftotext -layout`. P20 (Venti) is an HTML paper stored as `.html` + `.txt`. |
| `docs/<host>/<path-slug>.html` + `.md` | Web docs and specs, converted with `pandoc -f html -t gfm`. RFC 8949 is stored as `.txt`. |
| `manifest.tsv` | One row per reference: `id kind name canonical_url local_path pinned mentioned_in status note`. |

ID prefixes:

- `G01`–`G90`: the plan's catalog (`research/sources.json`).
- `P01`–`P31`: inherited papers.
- `R*`: source repositories behind doc/module routes, and projects named without a URL.
- `D*`: extra docs and specs.
- `X01`: the DeepSeek Harness/Cordis paper.
- `N*`: references that could not be resolved.

Rows that cite a GitHub `blob/` file share their repository's clone and record `file=<path>` in the note. Examples: G30 and G29, G88 and G43, G38 and R79. Module paths were resolved to their source repositories with `GOPROXY=direct go list -m -json <module>@latest`. For example, `modernc.org/sqlite` resolves to `gitlab.com/cznic/sqlite`, `pgregory.net/rapid` to `flyingmutant/rapid`, and `turso.tech/database/tursogo` to `tursodatabase/turso`, subdirectory `bindings/go`, tag `bindings/go/v0.8.2`.

Pinned refs:

- Go is pinned to `go1.27.1` (the plan cites go1.27).
- The Turso Go driver (G67) uses tag `bindings/go/v0.8.2`.
- Wails v3 uses `v3.0.0-beta.28`, the latest v3 tag when fetched.
- Every other repository uses its default-branch HEAD. The SHA is recorded in `pinned`.

## Refresh

```sh
./fetch.sh            # idempotent: skips existing paths, pins clones to recorded SHAs, rewrites pinned/status
JOBS=16 ./fetch.sh    # more parallelism
REPIN=1 ./fetch.sh    # after deleting a clone: take the ref/HEAD tip instead of the recorded SHA
```

`fetch.sh` reads `manifest.tsv` directly. It understands these note keys: `ref=`, `sparse=`, `dl=` (alternate download URL), `fallback=` and `partial=`. File rows are pinned by `sha256:` and repository rows by commit SHA. To add a reference, add a manifest row and re-run the script. It was run several times, and the last runs changed nothing (idempotent).

## Coverage (220 rows, about 5.1 GB)

| Kind | ok | partial | not-found | failed |
|---|---|---|---|---|
| repo (116 distinct clones) | 114 | 5 | 2 | 0 |
| paper | 34 | 0 | 0 | 0 |
| doc | 56 | 2 | 1 | 0 |
| spec | 6 | 0 | 0 | 0 |

The 34 papers are P01–P31, G57, G58 and X01. For P01 and P04 the plan cites the arXiv HTML rendering, so the PDF of the same version was downloaded.

## Sparse / partial items

| ID | What | Included | Excluded |
|---|---|---|---|
| G13 | microsoft/TypeScript | `src`, `doc` | `tests/` (multi-GB baselines), scripts and other top-level directories |
| R10 | llvm/llvm-project (Clang tooling, libclang) | `clang/docs`, `clang/include/clang-c`, `clang/include/clang/Tooling`, `clang/lib/Tooling`, `clang/tools/libclang` | everything else in llvm-project |
| R24 | dotnet/roslyn | `docs`, `src/Compilers/Core/Portable`, `src/Compilers/CSharp/Portable/Syntax` | tests, IDE, Workspaces, VB and the remaining compiler layers |
| R26 | JetBrains/kotlin (Analysis API, PSI) | `analysis/analysis-api`, `analysis/analysis-api-platform-interface`, `compiler/psi` | the rest of the Kotlin repository |
| R75 | nodejs/node | `doc/api`, `lib` | `deps/`, `test/`, `src/`, `tools/` |
| G64 | v3.wails.io Linux build guide | — | The site returns HTTP 403 to non-browser clients. The page source `repos/wailsapp__wails@v3.0.0-beta.28/docs/mpress/content/guides/build/linux.md` stands in for it. |
| D14 | deepseek-harness.github.io | the HTML shell | The VitePress page has no body without JavaScript. Its Markdown source is `repos/deepseek-ai__deepseek-harness/docs`. |

All sparse clones use `--filter=blob:none --sparse` with cone mode.

## Failures and unresolved references

- **N01 `github.com/go-clang/clang`** (named in `research/search-log.json:253`): `git ls-remote` returns "Repository not found". The `go-clang` organization only has per-version repositories (`clang-v3.9` … `clang-v15`, `bootstrap`, `gen`). None was substituted.
- **N02 `github.com/go-tuf/go-tuf`** (named in `search-log.json:303`): "Repository not found". The plan's G60 points at `theupdateframework/go-tuf`, which is cloned.
- **N03 "Small Machines" product/API**: the plan itself (`00-go-decision-and-scope.md:45`, `17-open-decisions…:24`) says its identity is unresolved. The C design provisionally links it to smolmachines.com. That link is unconfirmed, so nothing was fetched.

Redirects verified by identical HEADs from `git ls-remote`:

- `podman-container-tools/podman` → `containers/podman`
- `feldera/dbsp` → `feldera/feldera`

The DeepSeek Harness identity and its linked paper (backlog REF-01, "DeepSeek Harness and Cordis revisions, the linked paper version") were resolved as follows:

- The repository `deepseek-ai/deepseek-harness` comes from the Sting C design references.
- Its README links `cordiverse/cordis` and arXiv 2608.25512.
