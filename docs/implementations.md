# Working with both implementations

Sting keeps Go and C in one repository so a change to the shared contract can be
reviewed and tested alongside both implementations. `main` is the integration
branch; feature branches can change either or both implementations.

## Layout and commands

- `impl/go/`: Go module, packages, tests and Go-specific developer tools.
- `impl/c/`: C sources, headers, tests and C-specific developer tools.
- `spec/`: canonical contract, vectors, shell bootstrap, defaults and signing keys.
- `docs/`, `reference/`, `bench/`: shared documentation, research and benchmarks.
- `tools/`: tools that compare the implementations.

Run `make build-go`, `make build-c`, or `make build-all` from the repository root.
The binaries are `bin/sting-go` and `bin/sting-c`; the default `make build` also
provides the Go binary as `bin/sting`. Each implementation retains its own
Makefile and local build outputs, so rebuilding one does not overwrite the other.

Run `make test-go` or `make test-c` for the complete implementation suites.
`make conformance` runs their shared-vector checks and compares both executables
against the committed Bash AST vectors and configuration defaults. `make check`
also checks Go formatting, vet and style. CI runs these checks for pull requests.
Full suites require user namespaces and, for some cases, delegated cgroups.
Go tests may skip when these are unavailable; some C and UI integration tests
fail instead. `python3 tools/fetch-test-references.py` fetches the four pinned
external suites required by the C apk and codec tests. It uses the existing
research manifest and never falls back to an unpinned revision. If Alpine’s
canonical server rejects a runner, it fetches the same commit from Alpine’s
GitHub mirror. Missing required
fixtures fail those tests. CI installs the build prerequisites and enables user
namespaces on its disposable runner. Skipped tests do not establish sandbox or
external-suite correctness.

For focused Go work, change to `impl/go` and run normal Go commands there. Its
module path remains `github.com/lambda-run/Sting`. A local dependency on the small
`github.com/lambda-run/Sting/spec` module embeds shared files directly from
`spec/`; C generates its headers from the same files. Do not copy those assets
into either implementation. Run the corpus generator from `impl/go` with
`go run ./tools/bashcorpus`; its default inputs and outputs point to the shared
root directories. The comparison scripts in `tools/` default to the root named
binaries and accept explicit paths as before.

## Migration baseline

This migration imports the committed implementations from:

- Go: `08381c206aca2c6e528e9a6ec7509039881fbee4`.
- C: `c190b7db6882a264395705c383b79b70f87c08e8`.
- Shared documentation and specification: main at
  `bfbd8efe61a22baa71bb0f536e21fd328bf13699`.

The shared specification and documentation matched the Go baseline apart from
its embedding adapter. The C specification matched as well. Both implementations
therefore use the existing shared contract without selecting competing versions.
Path adjustments and build integration are the migration's code changes; new
product features are outside its scope. Uncommitted authentication, setup and
documentation work in an existing checkout is not included or modified.

The old `go` and `c` branches remain available as historical baselines. Start
new work from `main`; do not synchronize shared files between
long-lived implementation branches. Historical benchmark reports retain their
original branch names and commands so recorded experiments remain interpretable.

The completed standalone measurement sources are archived at
`evidence/go-auth-browser-7233afe` and `evidence/c-auth-browser-a8669ff`.
These evidence tags preserve reproducibility without rewriting the historical
implementation branches or making them a second active source layout.


## Complete runtime and authentication package

The integrated implementations include the later runtime/store optimizations,
isolated agent file tools, private credential resolver and full provider/auth
parity. Their prior exact-byte measurements remain historical evidence rather
than being relabeled as measurements of this directory migration.

`authengine/` is the single shared helper source. Root `auth-helper` builds the
executable, unchanged baseline native addon and schema-2 provenance as one
dependency-aware output group. `build-go` and `build-c` compile their respective
`build-native` targets and publish named root binaries beside that complete
package; parallel builds do not race two helper producers.

Focused implementation `build`/`all`, tests and installs obtain the same shared
package and place all three runtime files beside their local `bin/sting`.
`make install` installs both named implementations, the Go default and the
complete shared helper; `PREFIX`, `BINDIR` and `DESTDIR` select the destination.
`make test-auth` runs isolated credential/gateway/browser-lifecycle and pending
remote-transport cancellation checks, without real-user grants or paid inference.

`browser-linux/` builds from `impl/go`, `impl/c`, canonical `spec/` and the shared
root auth helper. It no longer depends on sibling implementation worktrees.
The Linux kernel, emulator, complete native packages and transport/storage
boundaries remain independently pinned and exercised in Chromium.
The source-build manifest hashes the canonical shared `spec` tree as well as
both native implementation trees.

Explicit browser host-auth mode now uses native Go/C public WebSocket clients.
The complete helper remains installed for guest-owned credential lifecycle,
refresh and gateway behavior; the optimization removes only unused guest Bun
transport startup. `Resolver.CLI`/`st_auth_cli` own the mode selection and exit
status. Go bridge `Resolver.Run` accepts files or bounded `Len() int` memory
readers, rejecting uninterruptible generic readers rather than closing a
caller's input or leaving a blocked reader goroutine behind.

Run `bun impl/go/auth/bridge-proof.ts bin/sting-auth impl/go/bin/sting impl/c/bin/sting`
for the actual isolated host server/engine, both native frontends, complete
provider equality, fake device/PKCE flows and fresh relay-bound capability
mint/bind/revoke checks. It deliberately supplies a nonexistent guest helper
path. `make check` also covers the ordinary complete-engine path and both
implementations' shared contracts. These consumers do not authorize paid calls
or importing any real user's credential store.


