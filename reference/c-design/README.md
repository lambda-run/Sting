# C design reference library

Local, pinned copies of every external repository, package, paper, spec and doc page named or linked in
`c-agent-harness-design/` (README, 01–28, research/* incl. papers.json P01–P31, reading-ledger, task-search-log,
tasks/*, spec/*, sources/original-backlog*). Everything except `manifest.tsv`, `fetch.sh` and this README is gitignored.

## Layout
- `repos/<owner>__<repo>/` — `git` shallow (depth 1) checkouts pinned to the commit in `manifest.tsv`.
  GitHub `blob/...` citations are covered by cloning the repo; the cited file path is in the `note` (`files=`).
- `papers/<ID>-<slug>.pdf` + `.txt` (`pdftotext -layout`); HTML-only works are kept as `.html` + `.md`.
  IDs: `P01`–`P31` = research/papers.json; `P00-cordis` = arXiv 2608.25512 (Cordis); `Q-<TASK>` = works named only in
  the per-task search queries (`research/task-search-log.json`, `research/tasks/<TASK>.md:13`).
- `docs/<host>/<path-slug>.html` + `.md` (`pandoc -f html -t gfm`) — web docs/specs cited by URL, and home/API pages for
  projects named without a URL (SQLite, LMDB).
- `manifest.tsv` — one row per reference: `id kind name canonical_url local_path pinned mentioned_in status note`.
  `pinned` = commit SHA (repos) or `sha256:` of the downloaded file. Note keys used by `fetch.sh`: `ref=` (tag/branch
  used when no pin), `sparse=` (cone sparse checkout + `--filter=blob:none`), `fetch=` (download URL when it differs
  from the canonical URL), `ua=` (User-Agent override).

## Refresh
`./fetch.sh [-j N]` — idempotent: existing repos at the pinned SHA and existing files are skipped; missing repos are
fetched by exact SHA (`git fetch --depth 1 origin <sha>`). To move to newer upstream revisions, blank the `pinned`
column for the rows to update, delete their directories, rerun, and record the new `git rev-parse HEAD`.
Requires git, curl, pdftotext (poppler), pandoc. Last full run: idempotent re-run reported only `skip` lines plus the
two known 403 failures below.

## Coverage (138 rows, 3,2G on disk)
- doc / failed: 1
- doc / ok: 30
- paper / failed: 2
- paper / not-found: 4
- paper / ok: 58
- paper / partial: 1
- repo / ok: 38
- repo / partial: 2
- spec / ok: 2

Verification done: every URL found by `grep -rhoE 'https?://…'` over the scope (77 distinct) maps to a row; GitHub repos were
checked via the GitHub API (`sourcegraph/scip` → `scip-code/scip`, `containers/podman` → `podman-container-tools/podman`
redirects recorded); `deepseek-ai/deepseek-harness` exists and both cited files (`docs/architecture.md`,
`docs/cordis-tutorial/02-lifecycle-and-effects.md`) are present at the pinned commit; arXiv `2608.25512` exists and is titled
"A Programming Paradigm for Spatiotemporal Composability" (matches the citation). Every downloaded paper's first page
was checked against its title. `smolmachines.com` (the provisional “small machines” identity) links to
`github.com/smol-machines/smolvm` and `smol-machines/docs`; QuickJS's home page links to `github.com/bellard/quickjs`.

## Failures / not found
- `Q-QRY-07` Serializable Isolation for Snapshot Databases (Cahill, Rohm, Fekete 2008) — https://doi.org/10.1145/1376616.1376690: named only in per-task search query; ACM DL PDF returns 403 (bot wall); OpenAlex OA link hdl.handle.net/2123/5353 is Cahill 2009 PhD thesis (different work, not substituted); UW course copy redirects to SSO login
- `Q-LIV-01` System Deadlocks (Coffman, Elphick, Shoshani 1971) — https://doi.org/10.1145/356586.356588: named only in per-task search query; ACM DL PDF returns 403 (bot wall); no other open copy found (OpenAlex locations: ACM, CiteSeerX summary only)
- `Q-XFM-01` "A Framework for the Definition of Safe Refactorings" (search query; no exact-title work found via OpenAlex/web search) — (no URL): named only in search query; no matching work verified
- `Q-PLN-03` "Acting and Planning in Hierarchical Refinement Models" (query; ambiguous: candidates Patra/Traverso/Ghallab/Nau AAAI 2019 "Acting and Planning Using Operational Models", Ghallab-Nau-Traverso book "Acting, Planning, and Learning" ch.14) — (no URL): named only in search query; ambiguous
- `Q-PLN-04` "Planning and Acting in Partially Observable Nondeterministic Domains" (query; ambiguous: candidates Bertoli et al. IJCAI 2001 symbolic model checking, Kaelbling et al. AIJ 1998 POMDP) — (no URL): named only in search query; ambiguous
- `Q-HUM-04` "Time of Check to Time of Use attacks defenses" (query names a topic, not a specific work) — (no URL): named only in search query; no matching work verified
- `X01` User private ChatGPT page (original backlog source) — https://chatgpt.com/space/page_afe93ffb08208191b57804680914f5c2: user private source page; intentionally not fetched (not fetchable / private); its content is preserved in c-agent-harness-design/sources/original-backlog.md

## Partial
- `R10` TypeScript compiler — https://github.com/microsoft/TypeScript.git: ref=v6.0.3;sparse=src,lib,doc; main branch root has go.work + tsc/ (Go port, no src/compiler), so latest 6.x tag v6.0.3 (src/compiler, src/services present) is pinned for the JS Compiler API cited via wiki; excluded: tests/ (baselines/cases), scripts/, .github etc.
- `R25` LLVM/Clang (libclang, Tooling, AST, docs) — https://github.com/llvm/llvm-project.git: sparse=clang/docs,clang/include/clang-c,clang/tools/libclang,clang/include/clang/AST,clang/include/clang/Tooling,clang/lib/Tooling,llvm/docs; excluded everything else (full llvm-project checkout is multi-GB)
- `Q-IDN-07` MLIR: Scaling Compiler Infrastructure for Domain Specific Computation — https://arxiv.org/abs/2002.11054: named only in per-task search query; fetch=https://arxiv.org/pdf/2002.11054; arXiv preprint titled "MLIR: A Compiler Infrastructure for the End of Moore's Law" (earlier version); CGO 2021 version (doi 10.1109/CGO51591.2021.9370308) is paywalled

## Sparse checkouts (exactly what was excluded)
- `R10` microsoft/TypeScript @ v6.0.3: only root files + `src/`, `lib/`, `doc/`; excluded `tests/` (~231 MB of baselines
  per GitHub tree API on release-6.0, tree listing truncated at >100k entries), `scripts/`, `.github/`, and all other
  top-level directories.
- `R25` llvm/llvm-project: only root files + `clang/docs`, `clang/include/clang-c`, `clang/tools/libclang`,
  `clang/include/clang/AST`, `clang/include/clang/Tooling`, `clang/lib/Tooling`, `llvm/docs`; everything else excluded.
All other repositories are complete shallow checkouts (largest: nodejs/node 853M).
