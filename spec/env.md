# Agent environments (normative)

An environment ("env") is a root filesystem built from Alpine packages (plus optional Nix binary-cache paths), stored content-addressed like git, kept in RAM, and used as the read-only lower layer of every agent sandbox when `sandbox.root = "env"` (`spec/protocol.md` section 9). Both builds produce byte-identical manifests, ids, installed databases and command output from the same inputs; where an upstream format is already defined precisely, this file names the pinned upstream source and adds only Sting's decisions.

Pinned sources (`reference/ram-env/repos/`, `manifest.tsv` E19-E31): `alpine__apk-tools` (apk-tools v3.0.8, cited `AT/`), `alpine__aports` (3.24-stable, `AP/`), `NixOS__nix` (`NX/`), `facebook__zstd` v1.5.7, `tukaani-project__xz` v5.8.1, `bzip2`. Research digests: `reference/ram-env/README.md`.

Notation: **size** values printed by Sting use `fmtsize(n)`: `n B` when n < 1024, otherwise n divided by the largest of 1024 (KiB), 1024² (MiB), 1024³ (GiB), 1024⁴ (TiB) not exceeding n, printed with exactly one decimal computed by integer truncation (`d = n*10/unit`, printed `d/10 "." d%10`), e.g. `52.1 MiB`. **Durations** are measured in microseconds and printed as milliseconds with one truncated decimal (`us/1000 "." (us%1000)/100 " ms"`, e.g. `393.1 ms`). **esc(s)** replaces every byte ≤ 0x20, 0x7f and `%` with `%XX` (uppercase hex) and leaves every other byte (including ≥ 0x80) as is.

## 1. Model

| git | Nix | Sting |
| --- | --- | --- |
| blob | file in a store path | **object**: file content; id = SHA-256 of the bytes; the physical object is keyed by (id, mode) because hardlinks share inode metadata |
| tree | store path / castore Directory | **package manifest** (one package), **layer manifest** (changes on top of a tree) and **tree manifest** (a whole root); id = SHA-256 of the canonical text |
| commit | profile generation / closure | **env object**: inputs (arch, release, repositories, world, resolved packages), layer, tree and optionally a parent; id = SHA-256 of its text; no timestamps |
| ref + reflog | profile symlinks + generations | `refs/<name>` (current env id, atomic rename) and `refs/<name>.log` (numbered generations); rollback |
| working tree | – | an agent: overlay(lower = materialized tree, upper = the agent's tmpfs) |
| commit of a working tree | – | `/commit`: the agent's root upper becomes objects, a layer and a new env whose parent is the old env |
| remote | binary cache / substituter | sources: Alpine repositories (default), Nix binary caches (`nix:` packages), host paths (read-only binds) |
| gc | `nix-store --gc` | mark from refs (current + `env.keep` generations) and live roots, sweep envs, manifests, trees, objects |

## 2. Store

### 2.1 Tiers and locations

Two tiers with the same relative layout:

- **Disk tier** `$XDG_CACHE_HOME/sting/store`, where an unset, empty or relative `$XDG_CACHE_HOME` means `$HOME/.cache`. It is persistent (the "save layer") and always holds every `pkgs/`, `envs/`, `refs/`, `keys/`, `cache/` and `logs/` file.
- **RAM tier** `$XDG_RUNTIME_DIR/sting/<D>`, used when `$XDG_RUNTIME_DIR` is set, absolute, a directory, and `statfs` reports `TMPFS_MAGIC` (0x01021994). Otherwise `/dev/shm/sting-<euid>/<D>` when `/dev/shm` is a tmpfs and `/dev/shm/sting-<euid>` is (or can be created as) a directory that `lstat` shows is owned by the euid with mode 0700. `<D>` is the first 16 lowercase hex digits of the SHA-256 of the disk tier's absolute path (as the bytes of the path, no trailing `/`), so a RAM tier caches exactly one disk tier: two stores with different `$XDG_CACHE_HOME` never share RAM trees, and gc of one never touches the other's. The RAM tier holds `objects/`, `trees/`, `roots/`, `tmp/` and `lock`; it survives Sting restarts until the tmpfs is cleared (logout or reboot).
- `env.store = "ram"` (default) uses both tiers; `"disk"` uses only the disk tier. With `"ram"` and no usable RAM tier, Sting uses the disk tier and prints once per process `sting: env: no tmpfs for the RAM store ($XDG_RUNTIME_DIR <why>, /dev/shm <why>); using the disk store`, where `<why>` is `is not set`, `is not absolute`, `is not a directory`, `is not a tmpfs` or `is not usable` (ownership or mode check failed, or creation failed).
- `$HOME` unset or empty when the disk tier is needed: error `$HOME is not set`.

Store directories are created with mode 0700. Pages written to the RAM tier are charged to the Sting process that wrote them, not to the sandbox scope (section 8.5), so the store does not count against `sandbox.ram_budget`; the store holds public package data only.

### 2.2 Layout

| Path (relative to a tier) | Tier | Contents |
| --- | --- | --- |
| `objects/<2 hex>/<62 hex>-<MODE>` | both | file contents; the name is the SHA-256 split after 2 hex digits, then `-` and the 4-octal-digit mode; the file's permission bits equal MODE |
| `pkgs/<id>` | disk | package and layer manifests |
| `trees/<id>/` | both | materialized hardlink farms; also `trees/<id>.manifest`, the tree manifest text (disk tier) |
| `envs/<id>` | disk | env objects |
| `refs/<name>`, `refs/<name>.log` | disk | refs and their generation logs |
| `keys/apk-<hex>`, `keys/nix-<hash>`, `keys/build-<hex>` | disk | lookup keys (2.6) |
| `cache/` | disk | downloaded indexes, narinfos, Hydra answers (sections 3.2, 4.1) |
| `logs/<env id>.log` | disk | output of the build's scripts and triggers |
| `roots/<pid>-<starttime>-<env id>` | the tier holding the tree | temp roots (2.9) |
| `tmp/` | both | staging; entries are named `<pid>-<starttime>-<16 random hex>[-<purpose>]` |
| `lock` | both | `flock`: shared while publishing, exclusive for gc |

`<starttime>` is field 22 of `/proc/<pid>/stat` (clock ticks since boot); the pair identifies a process across pid reuse.

### 2.3 Objects

An object is a regular file's content with its permission bits: MODE = `st_mode & 07777` as exactly 4 octal digits (setuid, setgid and sticky kept). No owners, xattrs, ACLs or timestamps are stored (the Nix data model); owners from Alpine packages exist only in the package manifest's `tar` lines and the installed database (3.7). Agents are root in the env and must be able to change `/etc` files through overlay copy-up, so modes are kept exactly as packaged. Device nodes, FIFOs and sockets are never objects.

### 2.4 Manifest text

Common rules for package, layer and tree manifests and env objects:

- Bytes, not necessarily UTF-8. Lines end in `\n`; fields are separated by one space; no other whitespace.
- Line 1 is the type: `sting-pkg-v1`, `sting-layer-v1`, `sting-tree-v1` or `sting-env-v1`.
- Then metadata lines `<key> <value>…` in the order each type defines below; every value field is `esc()`d.
- Package, layer and tree manifests then have one empty line, then the entry lines. An env object has no empty line and no entries.
- The text ends with `\n` (a manifest without entries ends with the empty line).
- Id = lowercase hex SHA-256 of the text.

Entry lines:

| Line | Meaning |
| --- | --- |
| `d MODE - - PATH` | directory |
| `f MODE SIZE SHA256 PATH` | regular file: decimal size (no leading zeros), lowercase hex SHA-256; object `SHA256-MODE` |
| `l 0777 - - PATH TARGET` | symbolic link |
| `w 0000 - - PATH` | layer only: PATH and everything below it are deleted |
| `o MODE - - PATH` | layer only: PATH becomes a directory with MODE whose lower contents are deleted (an overlayfs opaque directory) |

PATH is relative to the root: no leading or trailing `/`, no empty, `.` or `..` component, not empty; PATH and TARGET are `esc()`d. Entries are sorted by unescaped PATH bytes (memcmp, a proper prefix first) and each PATH appears once. A tree manifest is complete: the parent of every entry is a `d` entry; the root directory itself is never an entry (it is always 0755). Package and layer manifests need not list parents; applying them creates missing ancestors as `d 0755`.

**Alpine package manifest** metadata, in this order:

```
source alpine
name <P>
version <V>
arch <A>
identity <C: value from the index>
datahash <64 hex>
index <line>                    one per line of the package's APKINDEX record, in record order (e.g. "index C:Q1…", "index P:busybox")
pkginfo <line>                  one per .PKGINFO line whose key is replaces, replaces_priority or triggers, in file order, the whole line ("pkginfo replaces%20=%20foo")
script <type> <sha256> <size>   one per script in the control member, in apk's type order: pre-install post-install pre-deinstall post-deinstall pre-upgrade post-upgrade trigger; the content is object <sha256>-0755
tar <t> <uname> <gname> <sha1> <path>   one per kept data entry, in tar order; t is d, f, l or h (hardlink); sha1 = the APK-TOOLS.checksum.SHA1 pax value (40 lowercase hex) for f and l (when a package lacks it: the SHA-1 of the content, or of the link target as apk computes it), the target's value for h, "-" for d
```

Entries: the data member's directories, regular files, hardlinks (as `f` with the target's mode, size and SHA-256) and symlinks.

**Nix package manifest** metadata:

```
source nix
path /nix/store/<base>
narhash sha256:<52 nix32>
narsize <decimal>
reference <base>                one per narinfo reference (self included when listed), sorted by bytes
```

Entries: the NAR's nodes under `nix/store/<base>` (section 4.3).

**Layer manifest** metadata: `kind scripts` (a build's layer) or `kind commit`, then `base <tree id>` (the tree the layer applies to).

**Tree manifest**: no metadata lines.

**Env object** metadata. A built env:

```
arch <x86_64|aarch64>
alpine <v3.24|edge>
mirror <env.mirror>
repository <@tag|-> <v2|ndx> <url>   one per repository after expanding env.repositories (3.1), in repository-index order; "-" when untagged
world <spec>                    one per world entry (3.5), in order
scripts <true|false>
nix-cache <env.nix_cache>       only when the world has a nix: entry
pkg <id> <label>                Alpine packages in install order (label <name>-<version>), then Nix paths sorted by base (label /nix/store/<base>)
layer <id>                      the build's scripts layer
tree <id>
```

A committed env: `parent <env id>`, `layer <id>`, `tree <id>`.

### 2.5 Applying manifests

The tree of a built env is computed by applying, in order: every Alpine package manifest in install order under the file-conflict rules of 3.6, every Nix package manifest, then the layer. Applying a layer: `w` removes PATH and its subtree; `o` removes PATH's subtree and sets PATH to a directory with MODE; `d`, `f`, `l` set PATH (replacing whatever was there, including a subtree when the type changes). The layer of a build is defined as the difference between the union of its package manifests and the final root after scripts, triggers and Sting's own files (3.6-3.8): every added or changed path as `d`/`f`/`l`, every removed path as `w` (only the topmost removed path of a removed subtree), and `o` where a directory's lower contents were all replaced. A committed env's tree is its parent's tree with the commit layer applied.

### 2.6 Lookup keys

`keys/` files contain one id and `\n`:

- `keys/apk-<identity as lowercase hex>` → Alpine package manifest id (the identity is the raw SHA-1 or SHA-256 of `C:`, 3.3).
- `keys/nix-<32-char hash part>` → Nix package manifest id.
- `keys/build-<build key>` → env id. The build key is the lowercase hex SHA-256 of the env text with its `layer` and `tree` lines removed, so a build whose inputs and resolved packages are unchanged reuses the env (and its tree) without running scripts again, even when scripts are not reproducible (busybox `adduser` writes the current day into `etc/shadow`).
- `keys/resolve-<resolve key>` → build key (this file holds the 64-hex build key instead of an id). The resolve key is the lowercase hex SHA-256 of these lines, each ending in `\n`, in this order: `arch <arch>`, every `repository …` line and every `world …` line of the env text, `scripts <true|false>`, `nix-cache <url>` when the world has a `nix:` entry, then `index <sha256>` for every repository in index order (the SHA-256 of its verified index file, read from the `sha256` line of the cache `.meta`, or computed for a local repository), then `hydra <attr> <store path>` for every `nix:<attr>` world entry in world order (the cached answer). Indexes and Hydra answers are immutable inputs to the solver, so equal resolve keys give equal resolutions; the solver does not run on a hit.

### 2.7 Publishing, locking, materialization

- Everything is written into the tier's `tmp/` and renamed into place; an existing name is never replaced (ids name contents). Disk-tier files are made durable before their rename: either `fsync` of the file, or, for a batch of files, one `syncfs(2)` on the tier's filesystem after every file of the batch is written and before any of them is renamed. Writers hold `lock` shared (`flock(LOCK_SH)`); gc holds it exclusive.
- Objects are written once: concurrent writers of the same (id, mode) keep the first rename (`renameat2(RENAME_NOREPLACE)`; `EEXIST` discards the copy).
- **Materialize** a tree into `trees/<id>/` of a tier: build it in `tmp/<…>-tree`, 8 worker threads, work split by directory (a worker creates its directory's entries and queues its subdirectories). Directories are created 0700, files are `linkat` of the tier's object (on `EMLINK` the object is copied instead, with the same mode), symlinks are `symlinkat`. When every worker is done, every directory gets its recorded mode, deepest first, and the directory is renamed to `trees/<id>`. A tree lives on one filesystem (hardlinks). Published trees keep the recorded modes; overlayfs already keeps agents from writing to lower layers. The tree manifest is written to the disk tier as `trees/<id>.manifest`.

### 2.8 Tiering and fit

- With `env.store = "ram"`, extraction writes objects into the RAM tier and a background writer copies every new object (and `logs/`) to the disk tier (write-behind: copy batches of objects to the disk `tmp/` with 8 threads, one `syncfs` per batch, then the renames). A process exits only after its write-behind queue is empty.
- **Capacity** of the RAM tier = min(`env.ram_store_max` resolved against MemTotal, U + `f_bavail × f_bsize` of its filesystem), where U = Σ `st_blocks × 512` over every file in the RAM tier.
- **Need** of a tree = Σ ⌈size / 4096⌉ × 4096 over its objects that are absent from the RAM tier (for a build: Σ of the `I:` sizes of packages not yet in the store, plus the NarSize of new Nix paths).
- **Fit**: U + need ≤ capacity. When it does not fit, evict RAM trees not held by a live root, least recently used first (a tree's mtime, which Sting sets to now whenever it takes a root on it), then delete RAM objects with `st_nlink == 1` whose disk copy exists, and re-check. This is Puppy's copy-to-RAM-if-it-fits rule.
- **Load** an env: if its tree is materialized in the RAM tier, use it; else if it fits, copy its missing objects from the disk tier into the RAM tier (8 threads) and materialize there; else materialize it in the disk tier from disk objects (served from the page cache).
- An object missing from both tiers is re-fetched from its package's source (an Alpine package by name, version and identity; a Nix path by narinfo, verified as in sections 3 and 4). An object only a layer references cannot be re-fetched: error `object <sha256>-<MODE> is missing (needed by env <id>)`.
- With `env.store = "disk"` the RAM tier is not used at all.

### 2.9 Refs, generations, rollback

- Ref names: `[A-Za-z0-9][A-Za-z0-9._-]{0,63}`, not ending in `.log`; otherwise `"<name>" is not a valid environment name`. The session and `sting env build` use the ref `default` unless told otherwise.
- `refs/<name>` contains `<env id>\n`. `refs/<name>.log` has one line per change: `<N> <env id> <unix seconds> <reason>`, reason `build`, `commit <agent>` or `rollback`.
- Updating a ref: lock `refs/<name>.log` (`flock(LOCK_EX)`), write the ref through `tmp/` and rename, append the log line, `fsync` both. A build or commit appends generation N = 1 + the largest N in the log; if the ref already names that env, nothing changes (no new generation).
- `rollback NAME`: the target is the line with the largest N below the current line's N; the ref moves to its env and a line `<that N> <env id> <now> rollback` is appended. No such line: error `<name> has no generation before <N>`.
- **Temp roots**: a process using a tree creates `roots/<pid>-<starttime>-<env id>` in the tier holding the tree and removes it when done; a root whose process is gone (no `/proc/<pid>/stat` or a different starttime) is dead.

### 2.10 Garbage collection

`sting env gc` takes each tier's `lock` exclusive, then:

1. **Mark** envs: for every ref, the current env and the envs of its `env.keep` highest generation numbers; the env of every live root. From each marked env mark its parent (recursively), its `pkg` manifests, its layer, its tree; from manifests mark their objects (`SHA256-MODE` of `f` entries, script objects).
2. **Sweep**: unmarked `envs/`, `pkgs/` (and `keys/` pointing to them), `trees/` in both tiers, objects in both tiers, dead roots, and `tmp/` entries whose process is gone. `cache/` entries older than `env.index_ttl` are removed; `logs/` of removed envs too. Directories with read-only modes are made writable before removal.
3. Print one line per tier (disk first, then ram when used): `<tier>: removed <a> envs, <b> manifests, <c> trees, <d> objects, <fmtsize> freed`.

Independently, when a RAM-tier fit fails, the eviction in 2.8 runs without the exclusive lock (it removes only trees without live roots and objects with one link).

## 3. Alpine source

### 3.1 Repositories and architecture

- Arch = `uname -m` when it is `x86_64` or `aarch64`; otherwise error `unsupported architecture "<m>" (x86_64 and aarch64 are supported)`.
- **Repositories** (`env.repositories`, in order). An element that is a single word matching `[a-z0-9][a-z0-9._-]*` other than `set`, `v2`, `v3` and `ndx` is a **repository name** R: one untagged v2 repository with base URL `<env.mirror>/<dir>/<R>`, where `<dir>` = `v<env.alpine>` (`edge` for `"edge"`) and `env.mirror` has no trailing `/`. Any other element is **one line of apk's repositories file**, parsed exactly as apk-tools v3.0.8 `apk_repoparser_parse` does with keywords allowed (AT/src/repoparser.c:150-221; AT/doc/apk-repositories.5.scd): `set [-default] key=value` (defines a variable for the elements after it), `ndx [@tag] url`, or `[v2|v3] [@tag] url [component…]`; the type defaults to `v2` (`ndx` when url ends in `.adb` or `.tar.gz`); `${name}` in url and components is expanded with the variables defined so far plus the built-in `APK_ARCH` (= arch); a trailing `/` is removed from url; url must be `http://…`, `https://…`, `file://…` or an absolute path; each component yields one repository `<url>/<component>`. Elements are checked when the configuration is loaded (`spec/config.md`); `v3` and `.adb` indexes are refused there (`"<v>": v3 (Packages.adb) repositories are not supported`), since Alpine serves v2 indexes only and Sting implements the v2 formats.
- **Repository index** i = position after expansion (0-based; apk's repository number for the solver), at most 32 repositories (`APK_MAX_REPOS`). **Tags**: tag 0 is "untagged"; every distinct `@tag` gets the next tag id in order of first appearance, at most 15 named tags (`APK_MAX_TAGS` 16, AT/src/apk_defines.h:146-147); a tag's allowed repositories are those declared with it (AT/src/database.c:1554-1680, 2382-2416).
- **Index URL**: v2 `<url>/<arch>/APKINDEX.tar.gz`; ndx: url itself. **Package URL**: v2 `<url>/<A>/<P>-<V>.apk`; ndx: `<url with its last component removed>/<P>-<V>.apk`. The package is fetched from the first repository, by index, whose index lists it with the same identity, local repositories (`file://` or an absolute path) first, as `apk_db_select_repo` (AT/src/database.c:2667-2679). Local repositories are read from the filesystem.
- Trusted keys: the files in `spec/keys/alpine/<arch>/` (embedded by both builds), copied from `AP/main/alpine-keys/` and checked against that APKBUILD's `sha512sums`: x86_64 `alpine-devel@lists.alpinelinux.org-{4a6a0840,5261cecb,6165ee59}.rsa.pub`, aarch64 `…-{58199dcc,616ae350}.rsa.pub`. Keys are matched by file name, as apk v2 does.

### 3.2 Index cache and verification

- Cache files in the disk tier, for every remote repository whatever its form (name, URL, tagged or not): `cache/APKINDEX.<first 8 hex of SHA-1(index URL)>.tar.gz` (apk's naming, keyed by the full index URL) and `.meta` next to it with lines `url <url>`, `etag <value>` (when given), `last-modified <value>` (when given), `sha256 <lowercase hex SHA-256 of the cached index file>`, `fetched <unix seconds>`. Local repositories are not cached: their index is read and verified on every load, and a read error is the error `<path>: <system error>`.
- **Fresh**: `now − fetched < env.index_ttl` → used with no request. Otherwise a GET with `If-None-Match` / `If-Modified-Since` from the meta: 304 updates `fetched`; 200 is verified, then replaces the cache file and meta atomically. A failed request (network error or HTTP status other than 200/304) with a cached verified index prints `sting: env: <url>: <error>; using the index fetched <age> ago` (`<age>` = `<n>s`, `<n>m`, `<n>h` or `<n>d`, the largest unit with n ≥ 1) and uses the cache; without a cache it is the error `<url>: <error>` where `<error>` is `HTTP <status>` or the system error text.
- **Verification** (AT/src/extract_v2.c:89-274, io_gunzip.c): exactly 2 gzip members. Member 1 is a tar (no end-of-archive) of signature entries named `.SIGN.<TYPE>.<keyname>`, pax `x` headers allowed; types are tried in apk's order RSA512 (SHA-512), RSA256 (SHA-256), RSA (SHA-1); DSA entries are ignored; within a type the first entry whose `<keyname>` is a trusted key file wins. The RSA PKCS#1 v1.5 signature must verify over the compressed bytes of member 2. Member 2 is a tar holding `APKINDEX` and optionally `DESCRIPTION` (any dot-entry is an error). Errors: `<url>: no signature by a trusted key`, `<url>: signature does not verify`, `<url>: corrupt index (<detail>)` with `<detail>` one of `expected 2 gzip members, found <n>`, `no APKINDEX`, `dot entry in index`, or a decoder message (section 6).
- APKINDEX text: records separated by an empty line, lines `X:value`, field letters and the uninstallable rules of AT/src/package.c:456-538 and database.c:936-958. The parsed index of each repository is kept in memory for the life of the process.

### 3.3 Package fetch and verification

Packages are verified in apk's identity mode (AT/src/database.c:3189-3191, extract_v2.c:169-274): signatures inside packages are not checked. A package must have exactly 3 gzip members; the SHA-1 (`Q1`/`X1`) or SHA-256 (`Q2`/`X2`) of the compressed bytes of member 2 (control) must equal the index `C:` (AT/src/blob.c:567-614); .PKGINFO must contain `datahash`, and the SHA-256 of the compressed bytes of member 3 (data) must equal it. Control entries: `.PKGINFO` and the scripts named in AT/src/package.c:383-405 (at most 262144 bytes each); `.INSTALL` is an error; other dot names are ignored. Errors (prefix `<P>-<V>: `): `identity mismatch`, `datahash mismatch`, `corrupt package (<detail>)` with `<detail>` one of `expected 3 gzip members, found <n>`, `no .PKGINFO`, `no datahash`, `.INSTALL is not supported`, `script larger than 262144 bytes`, `<path>: invalid path`, `<path>: hardlink to a missing entry`, or a decoder message. Downloaded `.apk` files are not kept after extraction.

### 3.4 Tar dialect and extraction

The data member is read with apk's tar rules (AT/src/tar.c: header offsets, `ustar` magic prefix, octal numbers, no header-checksum check, `prefix/name`, GNU `L`, pax `x` records `path`, `linkpath`, `SCHILY.xattr.*`, `APK-TOOLS.checksum.SHA1`, mode masked with 07777, end of archive drained). Sting's decisions: a trailing `/` is removed from names; paths are rejected as apk does (AT/src/fs_fsys.c:264-285: a component with a byte < 0x20 or 0x7f, an empty, `.` or `..` component, a path ≥ PATH_MAX−10); dot-files at the top of the data section are skipped; xattrs are dropped; character/block devices and FIFOs are skipped (as apk's usermode does) and appear nowhere; hardlinks (`1`) become `f` entries of their target; owner names are kept in the `tar` lines. Each regular file is hashed with SHA-256 while it streams and written once per (id, mode) (2.7). Extraction of the packages runs on min(online CPUs, 8) threads.

### 3.5 World, solver, versions

- **World** = `env.packages` followed by the `PKG` arguments of `sting env build`, duplicates (same string) removed keeping the first, then `bash` appended when no Alpine entry names `bash` (agent shells need it). An Alpine entry is one apk world dependency, parsed exactly as `apk_blob_pull_dep` with tags allowed (AT/src/package.c:143-245, 193-227; ctype.c): `[!]name[@tag][op version]` (the tag follows the name and precedes the operator; `op` from `< > = ~` combinations, `version` per AT/src/version.c). A Nix entry is `nix:<attr>` or `nix:/nix/store/<hash>-<name>` (section 4). Anything else: `"<spec>" is not a package (name[@tag][op version], nix:<attribute> or nix:/nix/store/<hash>-<name>)`.
- **Pinning** is apk's: an untagged world entry may be satisfied only from untagged repositories; `name@tag` pins the name to `@tag`, its packages may come from the tag's repositories or the untagged ones and the tag's are preferred, and the pinning is inherited by the dependencies the pinned package pulls in (`inherit_pinning_and_flags`, AT/src/solver.c:284-306; `apk_db_get_pinning_mask_repos`, database.c:2653-2665). A world tag that no repository declares makes the build fail with apk's lines, on stderr: `WARNING: The repository tag for world dependency '<name>@<tag>' does not exist` per such entry, then `ERROR: Not committing changes due to missing repository tags.` (`apk_db_check_world`, database.c:2572-2588; commit.c:967-970), exit 1.
- **Solver** = a literal port of apk-tools v3.0.8 `src/solver.c` with `version.c`, the dependency syntax and `commit.c`'s error reporting, run as `apk add --initdb --no-cache` of the world's Alpine entries into an empty root with the repositories and tags of 3.1. Its failure output is apk's text exactly (e.g. `ERROR: unable to select packages:` and the indented lines), printed on stderr by `sting env build` (exit 1).
- **Version comparison** = AT/src/version.c (`apk_version_compare`, `apk_version_match`, `apk_version_validate`).
- **Install order** = the changeset order of `generate_changeset` (AT/src/solver.c:887-1040).
- Hidden conformance commands (both builds):
  - `sting __apk-version` reads lines in the format of AT/test/unit/version.data on stdin and applies `version_test_one` of AT/test/unit/version_test.c to each: a line that fails prints `FAIL: <line as trimmed>`; exit 0 when nothing failed, else 1.
  - `sting __apk-test FILE` runs one solver test in the format read by AT/test/solver.sh (`@ARGS`, `@REPO [@tag] file`, `@INSTALLED file`, `@WORLD deps`, `@CACHE file`, `@EXPECT`; files relative to FILE's directory; repository files are APKINDEX text) and writes on stdout exactly what `apk --allow-untrusted --simulate --root-tmpfs=no [--no-cache] ARGS` writes (stdout and stderr in apk's order) in the root solver.sh prepares; `--no-cache` is added unless the test has `@CACHE`. Exit 0 when apk would exit 0, else 1. Every applet and option used by the pinned `test/solver/*.test` files is supported (`add`, `del`, `fix`, `upgrade`; `-a`, `-t`, `-v`, `--available`, `--depends`, `--force-broken-world`, `--ignore`, `--latest`, `--no-network`, `--preupgrade-depends`, `--preupgrade-only`, `--prune`, `--root-tmpfs=yes`, `--self-upgrade-only`, `--upgrade`); anything else prints `sting: __apk-test: unsupported option <arg>` and exits 2. An unreadable FILE or an unknown `@` line prints `sting: __apk-test: <file>:<line>: <reason>` and exits 2.

### 3.6 Installation with scripts (`env.scripts = true`)

The result equals installing the changeset with apk-tools v3.0.8 into an empty root, package by package in install order (AT/src/database.c:3201-3279), with these semantics:

- **File conflicts and replaces**: `apk_pkg_replaces_file` (AT/src/package.c:949-993); a conflict is the error `<P>-<V>: trying to overwrite <path> owned by <P2>-<V2>.`. Shared directories get the mode of the owner chosen by `apk_pkg_replaces_dir` (package.c:917-947).
- **Protected paths** (AT/src/database.c:1391-1430, 2110-2121; defaults `+etc`, `@etc/init.d`, `!etc/apk`, plus `etc/apk/protected_paths.d/*.list` of the root): a file a package ships at a path where an earlier script already created or changed a file stays as the script left it, and the package's version is written as `<path>.apk-new` unless identical; outside protected paths the package's version replaces it.
- **Scripts**: pre-install runs before the package's files appear (only when `I:` is non-zero), post-install after them; `argv` = [`lib/apk/exec/<P>-<V>.<type>`, `<V>`]; the script is a sealed memfd executed as `/proc/self/fd/<n>`; environment exactly `PATH=/usr/sbin:/usr/bin:/sbin:/bin`, `APK_SCRIPT=<type>`, `APK_PACKAGE=<P>`; umask 022; cwd `/` of the root; stdin `/dev/null`; stdout and stderr appended to `logs/<env id>.log` under a line `* <P>-<V>.<type>`.
- **Triggers** after all packages, once per package with triggers in changeset order, with argv [script, matched directories…] as AT/src/database.c:2418-2450 and commit.c:241-264 compute them for a fresh install.
- A script that exits non-zero, is killed, or runs longer than 300 s (then killed with SIGKILL) is recorded as broken (`f:s` in the installed database), the build continues, and `sting env build` prints `sting: env: <P>-<V>.<type>: <exit status N|killed by signal N|timed out after 300 s>` on stderr.
- **Build sandbox** (normative, so both builds behave alike): a user namespace (caller mapped to uid 0 and gid 0), mount, PID and network namespaces (no network). The root is an overlay whose lower layers are hardlink farms of the packages installed so far and whose upper is a directory in the tier's `tmp/`; consecutive packages without scripts share one farm, and the overlay is remounted with one more farm before each pre-install and post-install that needs it (the upper is only modified while unmounted, which overlayfs allows). The protected-path rule is applied to the upper while unmounted. The root gets a fresh `/proc` and `/dev/{null,zero,full,random,urandom,tty}` bind mounts, and the scripts run `chroot`ed into it.
- **Captured outputs**: after the triggers, the upper's contents under `dev/`, `proc/`, `sys/`, `tmp/`, `var/tmp/`, `run/` and `lib/apk/exec/` are discarded; FIFOs, sockets and device nodes other than whiteouts are dropped; owners are not kept. Every other upper entry (files, directories, symlinks, whiteouts, opaque directories) becomes part of the build's scripts layer, its files objects.

### 3.7 Installed database and Sting's files

After the scripts (or the fixups of 3.8) Sting writes, as files of the scripts layer, what apk-tools v3.0.8 would leave in the root, so `apk` works inside an agent (writes land in its RAM upper):

- `lib/apk/db/installed`: packages sorted by name, each written as `apk_db_fdb_write` (AT/src/database.c:1100-1189) does: the index header lines from the manifest's `index` lines, `r:`/`q:` from its `pkginfo` lines, `s:<tag without @>` when the solver installed the package pinned to a tag (the tag `get_tag` of AT/src/solver.c:65-80 assigns it), `f:` flags, then `F:`/`M:` per directory and `R:`/`a:`/`Z:` per file in the order of the `tar` lines. Owners: a `tar` line's uname/gname are resolved against the root's `etc/passwd` and `etc/group` as they are after the scripts (names not found keep id 0); `a:`/`M:` are written when owner, group or mode differ from the defaults (0:0:644 files, 0:0:755 directories). `Z:` is `Q1` + base64 of the `tar` line's SHA-1. No xattr hashes.
- `lib/apk/db/scripts.tar` (uncompressed, which apk keeps as is; database.c:1352-1356): one entry per script in the `script` line order, packages sorted by name, named `<P>-<V>.X1<40 hex of the SHA-1 identity>.<type>` (`apk_db_scriptdb_write`, database.c:1191-1230, `apk_blob_push_hash_hex`), mode 0755, mtime = the package's `t:`, written as `apk_tar_write_entry` (AT/src/tar.c:322-350) writes, then the two-block end of archive. A package with scripts whose identity is not SHA-1 is the error `<P>-<V>: scripts need a SHA-1 identity`, since apk cannot record it either.
- `lib/apk/db/triggers`: per package with triggers, `<C: identity> <pattern>…` (database.c:1272-1288).
- `lib/apk/db/lock`: empty, mode 0600.
- `etc/apk/world`: the Alpine world entries (tags included) sorted by name, one per line, then a final `\n` (apk's `apk_deps_write_layer` format).
- `etc/apk/arch`: `<arch>\n`. `etc/apk/repositories`: one line per `env.repositories` element in order: a repository name becomes its base URL, any other element is written verbatim (so `set` lines, types and `@tag`s reach `apk` inside the env).
- `etc/apk/keys/<keyname>`: each pinned key of the arch that no package installs at that path.

All these files have mode 0644 except the lock.

### 3.8 Without scripts (`env.scripts = false`)

Nothing is executed; the result equals `genrootfs.sh` (AP/scripts/genrootfs.sh:31-59) for the same package set: `apk add --no-script` semantics (no scripts, no triggers; conflicts and protected paths as in 3.6), then the fixups: for every line of `etc/busybox-paths.d/busybox` (shipped by busybox) a symlink `<line>` → `/bin/busybox` unless the path exists (error `busybox has no etc/busybox-paths.d/busybox` when busybox is installed without it); in `etc/shadow` the prefix `root::` of the root line becomes `root:*:`. The group of `etc/shadow` (gid 42) is recorded in the installed database only. Then 3.7.

## 4. Nix source

### 4.1 Package specs and Hydra

- `nix:<attr>`, attr matching `[A-Za-z0-9_][A-Za-z0-9_.+-]*`: GET `https://hydra.nixos.org/job/nixpkgs/trunk/<attr>.<system>/latest-finished` with `Accept: application/json`, following up to 10 redirects (it redirects to the `unstable` jobset), `<system>` = `x86_64-linux` or `aarch64-linux`. The store path is the JSON's `buildoutputs.out.path`. Answers are cached as `cache/hydra/<attr>.<system>.json` with a `.meta` (`fetched <unix seconds>`) and are fresh for `env.index_ttl` seconds. HTTP 404 or no `out` path: `nix:<attr>: no finished Hydra build of nixpkgs/trunk/<attr>.<system>`.
- `nix:/nix/store/<hash>-<name>`: that path; hash = 32 nix32 characters, name per NX/src/libstore/path.cc (1-211 bytes of `[0-9A-Za-z+-._?=]`, not `.`/`..`, not starting `.-`/`..-`).
- nix32 = Nix's base-32 (alphabet `0123456789abcdfghijklmnpqrsvwxyz`, NX/src/libutil/base-nix-32.cc): encoding of n bytes has ⌈8n/5⌉ characters, character k = alphabet[((in[i] >> j) | (i+1 < n ? in[i+1] << (8−j) : 0)) & 31] with b = 5(len−1−k), i = b/8, j = b%8. Decoding rejects a length L with ⌈8⌊5L/8⌋/5⌉ ≠ L (`invalid length`), a character outside the alphabet (`invalid character`) and non-zero leftover bits (`non-zero carry`).

### 4.2 narinfo and signatures

- `cache/nix-cache-info.<first 8 hex of SHA-1(cache URL)>` caches `<env.nix_cache>/nix-cache-info`; its `StoreDir` must be `/nix/store` (error `<cache>: StoreDir is "<x>", not /nix/store`).
- narinfo = `<env.nix_cache>/<hash>.narinfo`, cached as `cache/narinfo/<hash>.narinfo` (immutable once verified). Syntax per NX/src/libstore/nar-info.cc: lines `Key: value\n`, unknown keys ignored; required `StorePath` (must equal the requested path), `URL`, `NarHash`, `NarSize` (non-zero); `References` absent means none; `Compression` absent or empty means `bzip2`; `Sig` may repeat. Errors: `<path>: no narinfo in <cache>` (HTTP 404), `<path>: corrupt narinfo (<detail>)`.
- **Fingerprint** (NX/src/libstore/path-info.cc:49-56): `1;<StorePath>;<NarHash>;<NarSize>;<references as /nix/store/<base>, sorted by bytes, joined by ",">`. **Verification**: some `Sig` `<name>:<base64 of 64 bytes>` whose name equals the name of an `env.nix_keys` entry `<name>:<base64 of 32 bytes>` verifies as Ed25519 over the fingerprint bytes; otherwise `<path>: no valid signature from a trusted key`. Unsigned content-addressed paths are not accepted.
- `Compression` must be `none`, `zstd`, `xz` or `bzip2` (else `<path>: unsupported compression "<c>"`); the NAR is fetched from `<cache>/<URL>`. When `FileSize`/`FileHash` are present they are checked against the compressed bytes (`file size mismatch`, `file hash mismatch`); the decompressed stream's length and SHA-256 must equal `NarSize` and `NarHash` (`NarSize mismatch`, `NarHash mismatch`); all prefixed `<path>: `.

### 4.3 Closure, NAR, placement, profile

- The closure of the world's Nix paths is walked over `References` (self-references skipped), narinfos and NARs fetched in parallel with the Alpine pipeline.
- NAR = NX/doc/manual/source/protocols/nix-archive/index.md and the parser limits of NX/src/libutil/archive.cc (entries strictly ascending, names non-empty without `/` or NUL and not `.`/`..`, at most 255 bytes, symlink targets 1-4095 bytes without NUL, depth below 64, `executable` followed by an empty string). Violations: `<path>: corrupt NAR (<detail>)`.
- Placement: the root node becomes `nix/store/<base>`; entries map to `d 0555`, `f 0444` (`f 0555` when executable) and `l 0777`, Nix's on-disk normal form. Missing ancestors `nix` and `nix/store` are `d 0755`.
- Profile: for each world `nix:` entry in world order, each name `<x>` directly under `nix/store/<base>/bin` (any type) becomes `l 0777 - - nix/profile/bin/<x> /nix/store/<base>/bin/<x>` unless an earlier entry already took `<x>`; `nix/profile` and `nix/profile/bin` are `d 0755`. These entries are part of the scripts layer.
- PATH inside every env sandbox: `/nix/profile/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin`.

## 5. Host paths

Each `env.host_paths` entry is bound read-only at the same path inside every env sandbox (host toolchains, datasets). The bind is not part of any tree or commit. A path that does not exist when the template starts is the error `env.host_paths: <path>: no such file or directory`.

## 6. Decoders

Both builds implement the decompressors natively: gzip/DEFLATE (C only; Go uses the standard library), zstd (RFC 8878), xz (the xz file format with LZMA2 and every BCJ/Delta filter), bzip2 (C only; Go uses `compress/bzip2`).

- `sting __decode FORMAT` (hidden), FORMAT `gzip`, `zstd`, `xz` or `bzip2`: reads stdin, writes the decompressed bytes to stdout, exit 0. Concatenation: gzip members, zstd frames (skippable frames skipped), xz streams (with stream padding) and bzip2 streams all decode to the concatenated output.
- On error: stdout keeps what was already produced, stderr is exactly one line `sting: FORMAT: MESSAGE`, exit 1. MESSAGE is one of: `unexpected end of input` (input ended inside a member/frame/stream, including empty input), `checksum mismatch` (gzip CRC32/ISIZE, zstd content checksum (XXH64), xz block check (CRC32, CRC64, SHA-256) and index/footer CRC32s, bzip2 block and stream CRCs), `corrupt input` (anything else malformed, including trailing bytes that do not start a valid member/frame/stream), `unsupported dictionary` (zstd frame with a dictionary id), `unsupported window size` (zstd window > 2^27 bytes), `unsupported dictionary size` (xz LZMA2 dictionary > 2^30 bytes), `unsupported filter` (xz filter id not defined by the xz file format), `unsupported check` (xz check id other than 0x00, 0x01, 0x04, 0x0A).
- xz: every filter defined in the xz file format specification (LZMA2, Delta, BCJ x86, PowerPC, IA-64, ARM, ARM-Thumb, SPARC, ARM64, RISC-V), all four checks.
- Conformance: the pinned suites (`reference/ram-env/repos/facebook__zstd/tests/golden-decompression` and `golden-decompression-errors`, `tukaani-project__xz/tests/files` `good-*` and `bad-*` (`unsupported-*` where applicable), `bzip2` `sample1-3`) give the expected result per file; Go and C produce byte-identical stdout, stderr and exit status on every suite file and on randomly mutated copies.
- Libraries: Go package `codec` (subpackages `codec/zstd`, `codec/xz`; gzip and bzip2 via the standard library with errors mapped to the same messages); C `include/sting/codec.h` + `src/codec_*.c` (inflate/gzip with per-member compressed-byte spans for apk hashing, zstd, xz, bzip2, CRC32, CRC64, XXH64; SHA-256 through the existing OpenSSL loader).
- Speed: measure against the system tools (`gzip -dc`, `zstd -dc`, `xz -dc`, `bzip2 -dc`) on the same inputs and report MB/s; C decoders target within 2x of the reference C implementations, Go within 3x.
- Inside the env pipeline a decoder error is reported as `<P>-<V>: corrupt package (<FORMAT>: <MESSAGE>)`, `<url>: corrupt index (<FORMAT>: <MESSAGE>)` or `<path>: corrupt NAR (<FORMAT>: <MESSAGE>)`.

## 7. Build pipeline

`sting env build` and every session that needs an env run the same pipeline:

1. **index**: bring each repository's index cache up to date (3.2), in parallel; an index is parsed only when the solver runs.
2. **resolve**: when every index is fresh and every `nix:<attr>` answer is fresh, compute the resolve key (2.6) from the `.meta` files and cached answers without parsing any index; a `keys/resolve-*` hit gives the build key directly. Otherwise run the solver (3.5) and, in parallel, the Hydra lookups for `nix:<attr>` entries, then write `keys/resolve-<key>`. With the resolved package list the env text without `layer` and `tree` is known; if `keys/build-<key>` names an existing env, steps 3-8 are skipped (no network access at all when the indexes are fresh).
3. **fetch**: packages whose `keys/apk-<identity>` manifest exists are not fetched; the others are downloaded in parallel (Go: HTTP/2 multiplexed on one connection per host; C: 8 keep-alive HTTP/1.1 connections per host), streamed into
4. **verify** (3.3) and
5. **extract** (3.4), writing objects and package manifests.
6. **nix**: closure walk, narinfo verification, NAR download, decoding, verification and extraction (4.2, 4.3), concurrently with 3-5.
7. **scripts**: 3.6 or 3.8, then 3.7 and the Nix profile; the layer manifest.
8. **tree**: the tree manifest; the env object; `keys/build-<key>`.
9. **ref**: update the ref (2.9).
10. **materialize** in the tier chosen by 2.8.
11. **persist**: wait for the write-behind (only `sting env build`, only with a RAM tier).

Report (`sting env build`, stdout): one line per phase that ran, in this order: `index`, `resolve`, `fetch`, `verify`, `extract`, `nix`, `scripts`, `tree`, `materialize`, `persist`, `total`. A line is the phase name left-aligned in 12 columns, the duration right-aligned in 10 columns, then, when there is a detail, two spaces and the detail. A phase's duration runs from the start of its first work item to the end of its last; fetch, verify, extract and nix overlap, so phases do not add up to `total`. Details:

| Phase | Detail |
| --- | --- |
| `index` | `<n> repositories, <k> downloaded` |
| `resolve` | `<n> packages` (plus `, <m> nix paths` when the world has `nix:` entries, m = closure size) |
| `fetch` | `<n> packages, <fmtsize> downloaded` |
| `verify` | none |
| `extract` | `<f> files, <o> new objects, <fmtsize> written` |
| `nix` | `<p> paths, <k> downloaded, <fmtsize>` (line omitted without `nix:` entries) |
| `scripts` | `<s> scripts, <t> triggers, <e> failed`, or `off` with `env.scripts = false` |
| `tree` | `<n> entries, <fmtsize>` (Σ file sizes) |
| `materialize` | `ram` or `disk` |
| `persist` | `<n> objects, <fmtsize>` |
| `total` | none |

The last line is `<ref> <env id>`, followed by ` (unchanged)` when the ref already named that env. A build-key hit prints `index`, `resolve`, `materialize` (when it ran), `total` and the last line.

Example (illustrative, not a vector):

```
index          41.3 ms  2 repositories, 0 downloaded
resolve         6.0 ms  33 packages
fetch         310.4 ms  31 packages, 52.1 MiB downloaded
verify          4.0 ms
extract       393.1 ms  1395 files, 1203 new objects, 48.0 MiB written
scripts        85.2 ms  5 scripts, 2 triggers, 0 failed
tree            6.3 ms  1517 entries, 47.9 MiB
materialize     4.3 ms  ram
persist       120.9 ms  1203 objects, 48.0 MiB
total         902.6 ms
default 0d5c…(64 hex)
```

## 8. Sandboxes in env mode

`sandbox.root = "env"` (default) runs every sandbox (agents, the judge's checks, `sting sandbox`, `sting env run|shell`) on an env; `"host"` keeps the host root (`spec/protocol.md` section 9). Both modes use the template and the pool. Errors of this section are printed by the commands as `sting: sandbox: <message>` (exit 1) and reach session members as `error{code:"sandbox", message}`; an agent whose sandbox cannot start ends in state `failed` with the message as detail.

### 8.1 Template process

One per session (and one per `sting sandbox`, `sting env run` or `sting env shell` process). C: a forked helper; Go: the sting binary re-executed as `sting __env-template` (hidden; its arguments and control protocol are internal to each build). It has its own user namespace (the caller's uid/gid mapped to 0 when `env.user = "root"`, to themselves when `"self"`; `setgroups` denied) and mount namespace, and is single-threaded while it clones. Mount plan, in order:

1. `/` made `MS_REC|MS_PRIVATE`.
2. tmpfs (`mode=0755,size=16m`) mounted on a directory `tmp/<…>-template` of the tier that holds the trees; this is the new root R.
3. In R: `.sting/ram` and `.sting/disk` read-only binds of the tier roots (the RAM one only when it exists); `.sting/id` the identity layer (8.3); `.sting/dev/{null,zero,full,random,urandom,tty}` binds of the host nodes; `proc` a recursive bind of the host `/proc` (a fully visible proc, so agents can mount their own); `.sting/a` an empty directory; each project directory an agent uses, non-recursive bind at its real path (added on demand before an agent of that project starts); each `env.host_paths` entry, read-only bind at its real path; the template's own executable kept open (Go).
4. Kernel probe: `setxattr("<R>/.sting/a", "user.sting.probe", "y")`. On failure: `Linux 6.6 or later is needed: tmpfs on Linux <uname release> cannot store the user.* extended attributes overlayfs keeps in a RAM upper layer`.
5. `pivot_root(R, R/.sting/old)`, `umount2("/.sting/old", MNT_DETACH)`.

A project or host path under `/.sting`, `/proc` or `/dev` is refused: `<path>: reserved inside the sandbox`. No `/sys` is mounted in env mode.

### 8.2 Agent sandbox

`clone3(CLONE_NEWNS|CLONE_NEWPID[|CLONE_NEWNET]|CLONE_INTO_CGROUP|CLONE_PIDFD)` from the template (`CLONE_NEWNET` when the sandbox has no network; `CLONE_INTO_CGROUP` only with cgroups, 8.5). The new process is the sandbox init. C: the template forks it directly and the forked template code runs steps 1-7. Go: the template starts its own open executable as `sting __sandbox-init` through the standard library (`syscall.ForkExec` with `SysProcAttr` clone flags, `UseCgroupFD`/`CgroupFD` and `PidFD`), and that process runs steps 1-7 before anything else. This is the re-exec pattern runc and podman use; it costs one Go runtime start per cold sandbox, which the pool (8.4) keeps off the critical path.

1. tmpfs `size=<S>,mode=0755` on `/.sting/a`, S = the sandbox size (8.5); directories `u`, `w`, `pu`, `pw`, `r` in it.
2. Root overlay on `/.sting/a/r`: `lowerdir=/.sting/id:<tree>,upperdir=/.sting/a/u,workdir=/.sting/a/w,userxattr`, `<tree>` = `/.sting/ram/trees/<id>` or `/.sting/disk/trees/<id>`.
3. Project: `mkdir -p` of the project path in `r`, then overlay `lowerdir=<project>,upperdir=/.sting/a/pu,workdir=/.sting/a/pw,userxattr` on it (Diff and Apply as in protocol section 9 work on `pu`).
4. `r/proc`: a new proc (`nosuid,nodev,noexec`). `r/dev`: files created as mount points for the six nodes, each bound from `/.sting/dev`; `r/dev/pts` devpts (`newinstance,ptmxmode=0666,mode=0620`); symlinks `dev/ptmx` → `pts/ptmx`, `dev/fd` → `/proc/self/fd`, `dev/stdin|stdout|stderr` → `/proc/self/fd/0|1|2`; directory `dev/shm`. `tmp`, `var/tmp` and `dev/shm` are directories of the root overlay (their writes land in the agent tmpfs) with mode 1777. `$HOME` (8.3) is created mode 0700 when the tree lacks it.
5. Each host path: a mount point created in `r`, then a read-only bind from the template's copy.
6. `pivot_root` into `r`, the old root detached (`umount2(MNT_DETACH)`).
7. Every capability dropped (effective, permitted, inheritable, ambient, bounding) and `PR_SET_NO_NEW_PRIVS`. The init then reaps orphans, keeps the namespaces alive when a shell is replaced after a timeout (`spec/shell.md`), and starts the agent shell `/bin/bash --rcfile /proc/self/fd/5 -i` from the env (for `sting sandbox` and `sting env run|shell`: their command). PID 1 is this init rather than bash itself, because the death of a PID namespace's init ends the namespace and would discard the sandbox's changes.

Environment of every process started in an env sandbox (no host variable passes through): `PATH` (4.3), `HOME`, `USER`, `LOGNAME`, `SHELL=/bin/bash`, `LANG=C.UTF-8`, `TERM` (agent shells: `dumb`; `sting env shell` and `sting sandbox`: the caller's `TERM` when set), plus the variables `spec/shell.md` adds for agent shells. `HOME`/`USER` are `/root`/`root` with `env.user = "root"` and the caller's `$HOME` path and user name with `"self"`.

Containment as protocol section 9 (own PID namespace, fresh `/proc`, no capabilities, no new privileges, `--no-net` network namespace); the host `$XDG_RUNTIME_DIR`, `$HOME` and every other host path except the project and `env.host_paths` are simply absent.

### 8.3 Identity layer

A directory per session, top lower layer of every root overlay, created by the template at start (no credentials):

- `etc/hosts` and `etc/resolv.conf`: the host files' contents (symlinks followed; skipped when unreadable).
- With `env.user = "self"`: `etc/passwd` = the env's `etc/passwd` plus `<name>:x:<uid>:<gid>:<name>:<home>:/bin/bash\n` and `etc/group` = the env's plus `<group>:x:<gid>:\n`, unless the env already has an entry with that name or id; `<name>`/`<group>` from the host's passwd/group (else `$USER`, else `user`). With `"root"` the env's own files are used.
- `env.home_files`: each `$HOME/<f>` that is a regular file (symlinks followed) is copied to `<inside HOME>/<f>` with its mode; missing files are skipped.

### 8.4 Warm pool

`sandbox.pool` parked sandboxes are kept per key (env id, project directory, network, size) for the key a new agent of the session would get now. A parked sandbox has done 8.2 completely and its shell is blocked reading its command pipe. Taking one hands the parent ends of its pipes (or PTY) to Sting over the template's control socket (`SCM_RIGHTS`); the pool is refilled in the background. Parked sandboxes of any other key, or of an env the ref no longer names (after a build, commit or rollback), are destroyed. The judge's sandboxes and the one-shot commands use the same path (without parking when `sandbox.pool = 0` or when the key differs).

The session uses the ref `default`. It starts the template, loads the env and fills the pool in the background after the first prompt; an agent that needs them waits. The env is built on demand (section 7, without the report) when the ref does not exist, or when its current env has no `parent` and its `arch`, `alpine`, `mirror`, `repository`, `world`, `scripts` or `nix-cache` lines differ from those the configuration gives now; an env that came from `/commit` is never rebuilt automatically. A failed build is an `error{code:"env"}` with the message of section 9 and agents of that session fail to start with it; there is no fallback to the host root.

### 8.5 Cgroups and the RAM budget

- **Budget** B = `sandbox.ram_budget` resolved against MemTotal. **Sandbox size** S = `sandbox.size` (`N%` of MemAvailable at creation, or bytes), capped at B; S is both the tmpfs size and the leaf's `memory.max`.
- **Scope**: before the template clones anything, Sting asks the systemd user manager for a transient scope holding the template, using the D-Bus wire format (D-Bus specification 0.43; little-endian, protocol version 1):
  - **Private socket** `$XDG_RUNTIME_DIR/systemd/private`: one write of `\0AUTH EXTERNAL <hex of the decimal euid>\r\nBEGIN\r\n` followed by the call (serial 1, flags 0), then read `OK <32 hex>\r\n`.
  - **Fallback**, when that socket is missing or refuses the connection: the user bus (`$DBUS_SESSION_BUS_ADDRESS`, first `unix:path=` address, else `unix:path=$XDG_RUNTIME_DIR/bus`): write the same authentication, read `OK`, then write `Hello` (serial 1), `AddMatch` (serial 2) with the rule `type='signal',sender='org.freedesktop.systemd1',path='/org/freedesktop/systemd1',interface='org.freedesktop.systemd1.Manager',member='JobRemoved'`, and the call (serial 3, flag `NO_AUTO_START` 0x02).
  - **Call**: `org.freedesktop.systemd1.Manager.StartTransientUnit` on `/org/freedesktop/systemd1`, destination `org.freedesktop.systemd1`, header fields in the order PATH, INTERFACE, MEMBER, DESTINATION, SIGNATURE, body `("sting-<template pid>.scope", "fail", [("PIDs", au [template pid]), ("Delegate", b true), ("MemoryMax", t B), ("MemorySwapMax", t 0)], [])`. Sting then reads messages, skipping everything else, until the method return (an `o` job path) and a `JobRemoved` signal for that job; its result must be `done`. An error reply or another result is a failure (below).
  - `spec/vectors/env/dbus/` holds both byte streams for euid 1000, template pid 4242 and B = 8 GiB.
- **Layout**: D = `/sys/fs/cgroup` + the template's `0::` line of `/proc/<pid>/cgroup`. The template creates `D/template`, moves itself there (`0` to `cgroup.procs`) and writes `+memory +pids` to `D/cgroup.subtree_control`. Per sandbox N (session counter from 1): `mkdir D/a<N>`, `memory.max` = S, `memory.swap.max` = `0`, `memory.oom.group` = `1`, `pids.max` = `4096`, then `clone3` into it (`CLONE_INTO_CGROUP`). Destroy: `1` to `cgroup.kill`, wait for `populated 0` in `cgroup.events`, `rmdir`.
- Because the scope and every leaf have `memory.swap.max = 0`, sandbox pages (tmpfs upper included) never reach a swap device, and B bounds all sandboxes of the session together.
- **OOM**: Sting watches each leaf's `memory.events`; when `oom_group_kill` increases, the sandbox is gone. Agents end in state `failed` with detail, and `sting sandbox`/`sting env run|shell` print on stderr and exit 137: `sandbox out of memory (limit <fmtsize S>): every process was killed and its changes are lost`.
- **No cgroups**: on any failure below, Sting prints once per session (stderr, or above the first prompt like configuration diagnostics) `sting: warning: per-sandbox memory limits are unavailable: <reason>; sandboxes are capped only by their tmpfs size and their pages can be swapped to disk`, and continues with tmpfs sizes as the only limit. `<reason>`: `cgroup v2 is not mounted at /sys/fs/cgroup`; `$XDG_RUNTIME_DIR is not set`; `no systemd user manager` (both sockets missing or refusing); `the user bus has no systemd user manager` (`ServiceUnknown`/`NameHasNoOwner`); `systemd refused the scope: <error name>: <message>`; `the scope job ended with "<result>"`; `the memory controller is not delegated` (`memory` missing from `D/cgroup.controllers`).

### 8.6 Host mode

`sandbox.root = "host"`: the template maps the caller to itself, makes every inherited mount read-only once, covers `$XDG_RUNTIME_DIR` with an empty tmpfs and keeps the host root; each sandbox is cloned from it (`CLONE_NEWNS|CLONE_NEWPID[|CLONE_NEWNET]`, into a leaf as in 8.5) and then sets up the tmpfs, the project overlay, the `$HOME` overlay, `/tmp`, `/var/tmp`, `/dev/shm` and `/proc` exactly as protocol section 9 describes; the probe of 8.1 and the pool of 8.4 apply unchanged.

## 9. Commands

`ENV` is a ref name or, when no ref has that name, a prefix of at least 8 hex digits of exactly one env id; omitted means `default`. The ref `default` is built first when 8.4 says the session would build it (for `sting env run|shell` and env-mode `sting sandbox`, with the section 7 report on stderr). Errors print `sting: env: <message>` on stderr and exit 1; usage errors exit 2. Messages for unknown names: `no environment named "<x>"`, `"<x>" matches several environments`.

- `sting env build [--name N] [PKG...]`: builds the world of 3.5 (`env.packages` + PKG) through section 7 and points ref N (default `default`) at the result; prints the report of section 7.
- `sting env ls`: one line per ref, sorted by name bytes, tab-separated: name, env id, current generation N, residency of its tree (`ram`, `disk` or `-`).
- `sting env show ENV`: the env object text, verbatim.
- `sting env diff A B`: first `-pkg <label>` (in A only) and `+pkg <label>` (in B only) lines sorted by label, `-` before `+`; then the tree difference as `A <path>` (only in B), `D <path>` (only in A), `M <path>` (type, mode, size, content or target differ), sorted by path bytes, paths `esc()`d. Exit 0.
- `sting env run [ENV] -- CMD [ARG...]`: runs CMD (looked up in the env's PATH) in a sandbox of ENV over the current directory, with the caller's stdin, stdout and stderr; afterwards lists the project changes on stderr as `sting sandbox` does; exits with CMD's status.
- `sting env shell [ENV]`: as `run` with `/bin/bash -l` on the caller's terminal.
- `sting env commit AGENT [NAME]`: connects to the session as `sting attach` does and submits `/commit AGENT [NAME]`; prints the notice on stdout (exit 0) or the error message as `sting: env: <message>` (exit 1).
- `sting env rollback NAME`: 2.9; prints `<name> <env id> (generation <N>)`.
- `sting env gc`: 2.10.
- `sting env verify`: re-hashes every object in both tiers (content SHA-256 and permission bits against the name), re-hashes every manifest and env text against its name, checks that every referenced object exists in some tier and that every materialized tree matches its manifest (types, modes, sizes, link targets, and that each file is a hardlink of or identical to its object). One line per problem, `<tier>: <relative path>: <problem>` with `<problem>` one of `content does not match its id`, `mode does not match its name`, `text does not match its id`, `missing object <sha256>-<MODE>`, `differs from its manifest at <path>`, `no manifest` (a materialized tree whose `trees/<id>.manifest` does not exist; its entries are not compared); then `checked <a> objects, <b> manifests, <c> trees: <p> problems`. Exit 1 when p > 0. Nothing is repaired.

Hidden: `sting __decode FORMAT` (6), `sting __apk-test FILE` and `sting __apk-version` (3.5), `sting __env-template` and `sting __sandbox-init` (8).

Meta-commands (`spec/protocol.md` section 4):

- `/env`: a notice of four lines: `env: <ref> <first 12 hex of the env id> (<ram|disk|building|not built>)`; `pool: <ready> of <sandbox.pool> parked for <project dir>` (or `pool: off`); `store: ram <fmtsize U> of <fmtsize capacity>, disk <fmtsize>` (or `store: disk <fmtsize>` without a RAM tier); `memory: <fmtsize memory.current of the scope> of <fmtsize B> in <n> sandboxes` or `memory: no cgroup limits (<reason>)`.
- `/commit AGENT [NAME]`: commits the agent's root upper (env mode only). Walk the upper: files become objects, whiteouts `w`, opaque directories `o`; excluded are the contents of `dev/`, `proc/`, `tmp/`, `var/tmp/`, the paths of the identity layer, every mount point Sting created in the root (project path, host paths, device nodes) and directories Sting created only as their ancestors unless they contain another included entry. The layer (`kind commit`, `base` = the agent's tree), the new tree and the env `parent <agent's env>` are published, materialized, and the ref NAME (default: the ref the agent's env came from) is updated with reason `commit <agent>`. The agent keeps running on its old env; new sandboxes use the new one. Notice: `committed <agent> as <ref> <env id>`. Errors: `/commit: no agent "<x>"`, `/commit: <agent> does not run in an environment (sandbox.root = "host")`.

## 10. Conformance

`spec/vectors/env/README.md` lists every vector family; in summary:

- Decoders: section 6 on the pinned suites, both builds byte-identical.
- Versions and solver: `sting __apk-version < reference/ram-env/repos/alpine__apk-tools/test/unit/version.data` prints nothing and exits 0; `sting __apk-test` on every `reference/ram-env/repos/alpine__apk-tools/test/solver/*.test` prints exactly its `@EXPECT` section (`spec/vectors/env/run.sh`); `pinning1.test` to `pinning15.test` cover tagged repositories, `name@tag` world entries, inherited pinning, re-pinning and an invalid tagged specifier. The GPL test data is read from the pinned clone, never copied.
- Alpine verification: `spec/vectors/env/apk/` (real index and packages, fetched by URL and checked by SHA-256).
- Nix: `spec/vectors/env/nix/` (nix32, real narinfos with fingerprints and Ed25519 results, NAR hashes).
- D-Bus: `spec/vectors/env/dbus/` (the exact bytes of the scope request).
- Manifests, ids and installed databases: generated by the Go build from pinned `.apk` fixtures with `env.scripts = false` (scripts are not reproducible across days), reproduced byte for byte by the C build; for `env.scripts = true` both builds run on the same day and compare trees, and both are compared with `apk.static` (from `apk-tools-static`, fetched and verified by Sting itself) installing the same world with and without `--no-scripts`: `lib/apk/db/installed` record by record, `etc/apk/world`, `lib/apk/db/triggers`, the scripts archive listing and the tree.
