# Environment vectors

Conformance data for `spec/env.md`. Every value here was read from real artifacts (cache.nixos.org, hydra.nixos.org, dl-cdn.alpinelinux.org, the pinned clones under `reference/ram-env/repos/`) on 2026-10-08 and checked with independent tools as described per family; nothing is a placeholder. Families marked **generated later** need an implementation and are produced by the Go build, then reproduced byte for byte by the C build, like `spec/vectors/bash/` and `spec/vectors/config/`.

TSV files: one record per line, fields separated by one TAB, a first line starting with `#` naming the columns.

## Runner

`run.sh /abs/path/to/sting [/abs/path/to/alpine__apk-tools]` runs the families that need only the binary and the pinned apk-tools clone (default `reference/ram-env/repos/alpine__apk-tools` of this checkout; `reference/ram-env/fetch.sh` fetches it): `apk-version` and `apk-solver` (120 cases: 1 + 119). Both builds' test suites run it. The other families are data files each build's unit tests read directly.

## Families

### decode (pinned suites, both builds)

`sting __decode FORMAT` (`spec/env.md` section 6) on every file of:

| Suite | Path under `reference/ram-env/repos/` | Expected |
| --- | --- | --- |
| zstd good | `facebook__zstd/tests/golden-decompression/*.zst` (4) | exit 0, stdout = `zstd -dc` of the file built from the pinned v1.5.7 sources |
| zstd bad | `facebook__zstd/tests/golden-decompression-errors/*.zst` (3) | exit 1, stderr one line `sting: zstd: <message>` from the section 6 list |
| xz good | `tukaani-project__xz/tests/files/good-*.xz` (22) | exit 0, stdout = `xz -dc` (v5.8.1) |
| xz bad | `tukaani-project__xz/tests/files/bad-*.xz` (42) | exit 1, `sting: xz: <message>` |
| xz unsupported | `tukaani-project__xz/tests/files/unsupported-*.xz` (5) | exit 1: `sting: xz: unsupported check` (check id 0x02), `sting: xz: unsupported filter` (filter id 0x7F), and `sting: xz: corrupt input` for the other three (non-zero Block Header padding, a chain of Delta alone, two LZMA2 filters), which section 6 has no `unsupported` message for |
| bzip2 | `bzip2/sample{1,2,3}.bz2` | exit 0, stdout = `sample{1,2,3}.ref` |

The `.lz` and `.lzma` files of the xz suite are not xz files: `sting __decode xz` reports `corrupt input` for them. On every suite file and on randomly mutated copies, the Go and C builds produce byte-identical stdout, stderr and exit status.

### apk-version (pinned, runner)

`sting __apk-version < reference/ram-env/repos/alpine__apk-tools/test/unit/version.data` (788 lines of validity checks and comparisons) prints nothing and exits 0.

### apk-solver (pinned, runner)

For each of the 119 `reference/ram-env/repos/alpine__apk-tools/test/solver/*.test`, `sting __apk-test FILE` prints exactly the lines after `@EXPECT` (apk-tools v3.0.8's own expectations, `test/solver.sh`).

Repository tags and pinning (`spec/env.md` sections 3.1 and 3.5) are covered by 15 of these files, all already in the 119, using `pinning-basic.repo` (untagged), `pinning-overlay{1,2,3}.repo` (tagged) and installed databases carrying `s:testing`:

| Test | What it exercises |
| --- | --- |
| `pinning1.test` | untagged `add a` ignores the `@testing` repository |
| `pinning2.test`, `pinning3.test`, `pinning13.test` | `add name@testing` takes the tagged versions (`Installing a@testing (3)`) |
| `pinning4.test` | pinning inherited by a dependency (`c@testing` pulls `a@testing`) |
| `pinning5.test`, `pinning9.test` | world `c@testing` against installed pinned packages (`s:testing`); `pinning5.test` with two repositories sharing the tag |
| `pinning6.test`, `pinning8.test` | upgrades inside the tag (`Upgrading a@testing (3 -> 3.1)`); in `pinning8.test`, `upgrade -a` also downgrades the untagged `b` |
| `pinning7.test` | re-pinning to another tag over the same repository (`Updating pinning a@testing2 (3)`) |
| `pinning10.test` | `add a` replaces the world's `a@testing`: purge and downgrade back to untagged |
| `pinning11.test` | a constraint only the tagged repository satisfies fails with `masked in: @testing` |
| `pinning12.test` | two repositories with the same tag plus an install_if package from the tag |
| `pinning14.test` | `name@tag=version` with `-t` is an invalid package dependency (apk's message) |
| `pinning15.test` | a tagged name that no repository has (`missing (no such package)`, `required by: world[missing@tag]`) |

### apk/packages.tsv (real packages, fetched by URL)

Columns: arch, URL, size, SHA-256 of the file, the three gzip member spans, identity, datahash, signature entry, signature result. Seven Alpine 3.24 packages (six x86_64, one aarch64) fetched from dl-cdn.alpinelinux.org. For each, checked with Python `zlib` (member boundaries), `hashlib` and `openssl dgst -sha1 -verify` against the key in `spec/keys/alpine/<arch>/`: exactly 3 members; Q1 + base64 SHA-1 of the compressed control member equals the `C:` of the live APKINDEX (and `S:` the size); SHA-256 of the compressed data member equals `.PKGINFO`'s `datahash`; the RSA signature over the compressed control member verifies. Tests fetch each URL and compare the SHA-256 before using the file. Alpine removes superseded package files from its mirrors; when a URL stops resolving, replace the row with the current build of the same package, recomputed the same way.

### apk index (live check)

Not a fixed vector, because APKINDEX files are rebuilt continuously. On 2026-10-08, `https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64/APKINDEX.tar.gz` (528370 bytes, ETag `"6ac7ff2b-80ff2"`) had 2 gzip members (0-747, 747-528370); member 1 holds a pax header and `.SIGN.RSA.alpine-devel@lists.alpinelinux.org-6165ee59.rsa.pub`, whose RSA SHA-1 signature over the compressed bytes of member 2 verifies with that key and fails after flipping one bit of member 2; member 2 holds `DESCRIPTION` (`v3.24.2-99-gb6d19fe5cb6`) and `APKINDEX`. The aarch64 index verified with `…-616ae350.rsa.pub`. A build's tests repeat this check against the current index.

### nix/nix32.tsv, nix/nix32-invalid.tsv

`nix32.tsv`: hex bytes and their nix32 text; encoding must produce the text and decoding the bytes (including the empty row). Sources: Nix/snix test vectors (`1f`↔`0z`, the 20-byte snix vector), store path hash parts, and the NarHash/FileHash values below (hex computed with `sha256sum` of the fetched files). `nix32-invalid.tsv`: inputs whose decoding fails with the given reason (`invalid length`, `invalid character`, `non-zero carry`, as `spec/env.md` section 4.1 defines them).

### nix/narinfo/, nix/narinfo-bad/, nix/fingerprints.tsv

`narinfo/` holds six narinfos exactly as cache.nixos.org served them: the closure of `hello` 2.12.3 (Hydra `nixpkgs/trunk/hello.x86_64-linux` latest-finished = build 347137367; `hello`, `glibc-2.44-25`, `xgcc-16.2.0-libgcc` (no `References` line), `libidn2-2.3.8`, `libunistring-1.4.2`) and the 2022 `curl-7.82.0-bin` path that Nix and snix use as their test vector (xz, NAR named by FileHash). `narinfo-bad/` holds three copies of the hello narinfo with one change each: `NarSize` + 1, the `References` line removed, the signature's key name changed to `cache.nixos.org-2`.

`fingerprints.tsv` columns: narinfo file, trusted keys (`env.nix_keys`), the fingerprint string, and whether verification succeeds. Checked with Go's `crypto/ed25519` and, for the hello row, independently with `openssl pkeyutl -verify -rawin` (OpenSSL 3.0.2): all six real narinfos verify; the three bad ones do not.

### nix/nar.tsv (real NARs, fetched by URL)

Columns: store path base, URL relative to https://cache.nixos.org, compression, FileSize, FileHash, NarSize, NarHash. The three NARs were downloaded, their SHA-256 and size compared with FileHash/FileSize, decompressed with `zstd -dc`/`xz -dc`, and the result's size and SHA-256 compared with NarSize/NarHash: all match. A build's tests fetch them, decode them with `sting __decode`, and check the same values; they also feed the NAR parser and the generated manifest family below.

### dbus/private.hex, dbus/bus.hex

The exact byte streams Sting writes to request the sandbox scope (`spec/env.md` section 8.5) for euid 1000, template pid 4242 and a budget of 8 GiB (8589934592): `private.hex` = SASL `\0AUTH EXTERNAL 31303030\r\nBEGIN\r\n` (32 bytes) + StartTransientUnit (serial 1, flags 0, 360 bytes); `bus.hex` = the same authentication + Hello (serial 1, 128 bytes) + AddMatch (serial 2, 294 bytes) + StartTransientUnit (serial 3, flag 0x02). Lowercase hex, 16 bytes per line. Marshalled from the D-Bus specification 0.43 (type alignment, header fields, SASL EXTERNAL) and checked against an independent hand layout of the same messages: header field array 182 bytes, StartTransientUnit body 160 bytes, Hello field array 109 bytes. The message signature and property types are those systemd v249 accepts (`src/core/dbus-manager.c` StartTransientUnit `ssa(sv)a(sa(sv))`, `src/core/dbus-scope.c` PIDs `au`, `src/core/dbus-cgroup.c` Delegate `b`, MemoryMax/MemorySwapMax `t`).

### store/ (manifest grammar, generated by the Go build)

The text rules of `spec/env.md` sections 2.4-2.5 and 2.9, independent of any package source. Inputs are hand-written; the expected files are written by the Go build (`go test ./env/store -run Vector -update`) and reproduced byte for byte by the C build.

- `esc.tsv`: input bytes (hex) and `esc(input)` (hex), including every escaped byte class and bytes ≥ 0x80 passed through.
- `fmtsize.tsv`, `duration.tsv`: `fmtsize(n)` and the duration format of section 7 (truncation, unit boundaries, the int64 maximum).
- `refnames.tsv`: ref names and `ok` or the exact error of section 2.9.
- `ramname.tsv`: disk-tier absolute paths and their RAM-tier directory name `<D>` (section 2.1), computed with `sha256sum`.
- `manifests/<case>.in` → `<case>.txt` (the canonical text) and `<case>.id` (its id and `\n`): package (Alpine, Nix, an empty metadata field), layer (`scripts`, `commit`, with `w` and `o`) and tree manifests (setuid/setgid/sticky modes, an empty tree). Entries in the inputs are unsorted; the texts are sorted by unescaped path bytes (`usr` < `usr-x` < `usr.d` < `usr/…`), with paths and targets holding spaces, tabs, newlines, `%`, 0x7f, UTF-8 and invalid UTF-8.
- `apply/<case>.in` → `.txt`/`.id`: the tree manifest after applying the input manifests in order to an empty root (section 2.5): missing ancestors as `d 0755`, a directory that stays a directory keeping its contents and taking the new mode, type changes replacing subtrees, `w` (also of a missing path), `o`.
- `env/<case>.in` → `.txt`, `.id` and `.key` (the build key of section 2.6): a built env with tagged repositories, `nix:` entries and `nix-cache`, one without scripts, and a committed env.

Input format (`.in`): manifests separated by a line `---`; per manifest the lines `kind pkg|layer|tree|env`, `meta <key> <field>…` and `entry <t> <MODE> <size|-> <sha256|-> <path> [<target>]`, where every field, path and target is the hex of its bytes and `=` stands for an empty field. An `env` input has only `meta` lines, in env-object order.

### manifests/ (generated by the Go build)

From the pinned `.apk` files of `apk/packages.tsv` (fetched, SHA-256 checked) and the NARs of `nix/nar.tsv`. Regenerate from `worktrees/go` with `STING_GEN_VECTORS=1 go test -run ManifestVectors ./env/alpine` and `go test -run ManifestVectors ./env/nix -update` (both need the network); the C build must reproduce every file byte for byte.

- `manifests/apk/<arch>/<P>-<V>`: the Alpine package manifest text (section 2.4) of each package; `<P>-<V>.index`: the APKINDEX record it was built from. `manifests/apk/packages.tsv`: arch, label and manifest id.
- `manifests/nix/<base>` and `manifests/nix.tsv`: the Nix package manifest text and id of each NAR of `nix/nar.tsv`.
- `manifests/apk/env-scripts-false/`: an env built with `env.scripts = false` from the x86_64 packages (world `alpine-baselayout-data`, `alpine-keys`, `ca-certificates-bundle`, `musl`, given directly to the solver, so without the `bash` that section 3.5 appends, and the single repository `main`): `env` (env object), `layer` and `tree` (manifest texts), `ids` (lines `env`, `build-key`, `layer`, `tree` with their ids), and the files of section 3.7: `installed`, `scripts.tar.gz`, `triggers`, `world`.

`env.scripts = true` is not a fixed vector (busybox `adduser` writes the current day into `etc/shadow`): both builds build the same world on the same day and compare trees, and both are compared with `apk.static` as `spec/env.md` section 10 describes.

### store layout (generated later)

`sting env build`, `ls`, `show`, `diff`, `gc`, `verify` output on a fixed store built from the manifest family, with the variable parts (durations) masked: the Go build writes the expected outputs, the C build reproduces them.
