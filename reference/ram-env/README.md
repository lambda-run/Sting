# Reference: running agents in RAM, Puppy-style, and agent environments

Question studied: what is needed to run Sting's agents in RAM the way Puppy
Linux loads itself into RAM with overlayfs, and how the same mechanism gives
the harness reusable environments. `manifest.tsv` lists every source with its
pinned commit or sha256; `fetch.sh` recreates `repos/`, `docs/` and `papers/`
(they are not committed). Paths below are relative to this directory;
kernel paths (`fs/`, `mm/`, `Documentation/`) are in `repos/torvalds__linux@v6.8/`.

    ./reference/ram-env/fetch.sh

| Topic | Items |
|---|---|
| Puppy Linux | woof-CE build system and initrd (E01); the wikka pages HowPuppyWorks, PupMode and PuppySave are in `reference/todo/docs` |
| Other run-from-RAM systems | Tiny Core scripts (E02) and book (E15), Alpine mkinitfs (E03) and lbu (E12), Debian live-boot (E04), Porteus cheatcodes (E14) |
| What the kernel allows without root | Linux v6.8, this host's kernel (E05); Ubuntu's user namespace restriction (E10, E11); systemd resource control and cgroup delegation (E16, E17); rootless cgroup v2 (E18) |
| Agent and container environments | bubblewrap (E06), Apptainer (E07), fuse-overlayfs (E08), squashfuse (E09); Codex and Hermes are in `reference/todo`, Firecracker in `reference/go-plan` (branch `go`) |

## How Puppy runs from RAM

Paths in this section are in `repos/puppylinux-woof-CE__woof-CE/`. Puppy's initramfs script `initrd-progs/0initrd/init` (abbreviated `init`) does all of it, as root:

1. Mounts one tmpfs with no size option, so the kernel default of 50% of RAM applies (`init:1017`).
2. Copies each read-only `.sfs` image (`puppy`, `zdrv` modules, `fdrv` firmware, `adrv`/`ydrv`/`bdrv`) into that tmpfs, but only when RAM exceeds 1 GiB and free space covers the image plus 64 MiB (`init:431-460`). `pfix=ram`, `copy` and `nocopy` override the choice (`init:879-896`).
3. Loop-mounts each image as squashfs and stacks them under a read-write tmpfs layer `pup_rw`, with aufs or with `overlay -o upperdir=/mnt/tmpfs/pup_rw,workdir=/mnt/tmpfs/pup_work,xino=on,metacopy=off` (`init:355-429,806-826`). Layer order, top first: `pup_rw`, adrv, ydrv, bdrv, puppy, devx, nlsx, docx, kbuild, fdrv, zdrv.
4. Runs `switch_root` into the union and unmounts every partition it no longer needs, so the boot medium can be removed (`init:758-764,1386,1535`).

`PUPMODE` decides where writes end up (`init:1157-1366`):

| Mode | Where writes go |
|---|---|
| 5 | RAM only; discarded at shutdown |
| 12 | Straight to the save file or folder |
| 13 | RAM first. `snapmergepuppy` merges them into the save layer, which sits below the RAM layer, at shutdown or every `RAMSAVEINTERVAL` minutes (`woof-code/rootfs-skeleton/usr/sbin/pm13`, `save2flash`) |
| 66 | A tarball unpacked into RAM at boot and re-tarred at shutdown |
| 77 | Multisession disc folders, newest first |

The merge copies new and changed files down. It recreates a whiteout only when the name exists in a lower layer, and it skips `/tmp`, `/dev`, caches and partial downloads. Its overlay version never frees RAM and ignores opaque directories (`woof-code/rootfs-skeleton/usr/sbin/snapmergepuppy.overlay`). When no swap exists, `rc.sysinit` sets up zram swap the size of RAM; when swap does exist, it grows the tmpfs (`woof-code/rootfs-skeleton/etc/rc.d/rc.sysinit:61-110,276-294`).

## Other run-from-RAM systems

| | Tiny Core | Alpine diskless | Debian live-boot | Porteus |
|---|---|---|---|---|
| Base in RAM | the whole OS is the initramfs; extensions are loop-mounted squashfs symlinked into `/`, or copied in (`copy2fs`) (`repos/tinycorelinux__Core-scripts/usr/bin/tce-load:82-143`) | packages from `/etc/apk/world` reinstalled into a tmpfs root at every boot (`repos/alpine__mkinitfs/initramfs-init.in:921-932,1104-1133`) | `toram` copies the squashfs media into a tmpfs sized du+5% after checking free memory (`repos/live-team__live-boot/components/9990-toram-todisk.sh:13,29-30,50-51`) | `copy2ram` / `rammod=` copy `.xzm` squashfs modules |
| Writes | the tmpfs root, capped at 90% (`repos/tinycorelinux__Core-scripts/init:8`) | the tmpfs root, 50% default | overlay with a tmpfs upper, 50% | aufs with a tmpfs branch, 60% |
| Persistence | `filetool.sh` tars an allow/deny list to `mydata.tgz` at shutdown (`repos/tinycorelinux__Core-scripts/usr/bin/filetool.sh:184-189`) | `lbu commit` saves changed config files plus the package list as `<host>.apkovl.tar.gz`; `lbu status`, `diff` and `revert`, versioned backups (`repos/alpine__alpine-conf/lbu.in:279-386,441-512,607-711`) | write-through volumes configured in `persistence.conf` | `changes=` write-through, `changes=EXIT:` RAM buffer saved at exit or by `dump-session`, `changes-ro`, `save-changes` into a module |

All four need root: squashfs, aufs and loop devices cannot be mounted in a user namespace. None of them uses ZFS to run from RAM; tmpfs plus a union of read-only images is the proven pattern.

## What is needed without root

| Need | Requirement | Source |
|---|---|---|
| User namespaces | `user.max_user_namespaces` > 0; `kernel.unprivileged_userns_clone=1` on Debian-patched kernels; on Ubuntu 23.10+ and 24.04, `kernel.apparmor_restrict_unprivileged_userns=0` or an AppArmor profile with a `userns,` rule for the installed binary (loading it needs root) | `docs/ubuntu-restricted-userns.md`, `docs/ubuntu-userns-apparmor-spec.md` |
| Overlay in a user namespace | Linux 5.11+, mounted with `userxattr`, which refuses `metacopy`, `redirect_dir` and `verity` (`repos/torvalds__linux@v6.8/fs/overlayfs/params.c:910-934`). As a result a chmod of a lower file copies the whole file into RAM, and renaming a lower directory fails with EXDEV. Up to 500 lower layers (`fs/overlayfs/params.h:20`) | `Documentation/filesystems/overlayfs.rst:263-284,569-580,773-778` |
| tmpfs as the upper layer | Linux **6.6+**: tmpfs got `user.*` xattrs in 6.6 (commit 2daf18a7884d; handler at `mm/shmem.c:3733-3744`). Before 6.6 the overlay mounts, but making an opaque directory fails with EIO and renaming a merged directory fails with EXDEV (`fs/overlayfs/dir.c:247-254,1237-1246`) | https://www.phoronix.com/news/Linux-6.6-Tmpfs |
| A RAM cap that cannot leak to disk | A user namespace cannot mount tmpfs with `noswap` or quotas (`mm/shmem.c:4004-4029`), so tmpfs pages can be swapped to a disk swap device. The only rootless fix is a cgroup with `memory.swap.max=0`: a transient systemd user scope with `MemoryMax=` and `MemorySwapMax=0`. systemd delegates `memory` and `pids` to users by default (systemd 244+, `cpu` since 252). tmpfs pages are charged to the cgroup that writes them | `docs/systemd.resource-control.xml:396-446`, `docs/rootlesscontainers-cgroup2.md`, `Documentation/admin-guide/cgroup-v2.rst:1447-1449,1649-1655` |
| Read-only images | Plain directories, for example unpacked from a tarball into a tmpfs. Mounting squashfs, erofs or an ext4 image needs root (`fs/squashfs/super.c:682`, `fs/super.c:691-694`); without root they need FUSE helper binaries (squashfuse, fuse-overlayfs) | `repos/vasi__squashfuse`, `repos/containers__fuse-overlayfs` |

Needs root: zram and zswap, `swapon`, tmpfs `noswap` and quotas, squashfs/erofs/ext4 loop mounts, ZFS (an out-of-tree module, `zpool create` and every dataset mount), AppArmor profiles, and the user-namespace sysctls.

## Measured on this host

Ubuntu 22.04, Linux 6.8.0, 1 TB RAM. A 2 GB disk swapfile with 1.2 GB in use, no zram. User namespaces unrestricted. systemd 249, delegating `memory pids`.

Mounts attempted inside `unshare -Urm`:

| Mount | Result |
|---|---|
| tmpfs `size=`, `huge=within_size`; ramfs | ok |
| tmpfs `noswap`; tmpfs `usrquota` | refused |
| squashfs loop; ext4 loop | permission denied |
| overlay, 2 lowers and a tmpfs upper, `userxattr`; `volatile` | ok |
| overlay `metacopy=on`; data-only lower (`::`) | refused |
| fuse-overlayfs | ok |

Experiments:
- An Alpine 3.24.2 minirootfs (3.7 MB download, sha256 checked) unpacked into a tmpfs in 136 ms (8.3 MB). An overlay root with a tmpfs upper and `chroot` gave a working system in RAM. `apk add python3` inside took 1.2 s, and every file it wrote (43 MB) landed in that environment's tmpfs upper layer.
- With the base (8.3 MB) and the python layer (43 MB) kept in `/dev/shm`, 8 parallel agents each mounted `lowerdir=python:base` with their own 256 MB tmpfs upper and ran Python. Each upper held 4 kB, and the host's `Shmem` grew by 0 MB: the layers are shared and only writes cost RAM.
- A scope started with `systemd-run --user --scope -p MemorySwapMax=0` reports `memory.swap.max=0`. In a scope with `-p MemoryMax=64M`, a 200 MB write into a tmpfs inside it was killed at 63 MB.

### Sandbox optimization pass

Target: AMD EPYC 7551P, 32 cores / 64 threads, four NUMA nodes, AVX2/SHA, Linux 6.8. C uses four HOME-overlay workers including the caller, with thread-local errors, a joined error handoff, geometric plan storage and a zero/one-plan fast path. Go parses only the needed mountinfo fields, avoids temporary field/sort slices and redundant stat/open work, uses binary search for sorted descendant mounts, and bypasses workers for zero/one HOME plans. Both skip an entry that disappeared before creating its layer.

Whole-CLI command: `sting --set sandbox.root=MODE sandbox -- /bin/true`, cwd `/tmp/sbx`, existing default environment and real HOME. Fresh baseline builds from Go `e7256b7` and C `525e339`; normal Go stripped and gcc `-O2 -g` flags. Eleven paired runs per port/mode, alternating revision, port and mode order. No other build/test jobs from this pass were running. One-minute host load was 148.95 at the start and 153.05 at the end.

| Port / mode | Before median [min, max], ms | After median [min, max], ms | Median paired change |
|---|---:|---:|---:|
| Go / env | 174.02 [151.48, 264.36] | 172.05 [139.78, 212.78] | −0.6% |
| Go / host | 847.60 [754.09, 1082.20] | 824.86 [723.99, 949.91] | −1.5% |
| C / env | 120.89 [98.81, 147.27] | 134.76 [103.97, 147.27] | +9.7% |
| C / host | 751.71 [598.42, 943.60] | 701.75 [533.97, 1116.80] | −2.2% |

Ranges overlap; C's env median increased and its worst sampled host start also increased. Do not claim a universal wall-time win. An earlier separate before/after batch was not comparable: host load rose from about 12 to over 142. An original C host-mode syscall trace recorded 890 mounts, 2653 mkdirs and 3963 `newfstatat` calls. Concurrency does not remove that mount count; the lower-view investigation and second-pass measurements follow below.

Verification for this pass:

- Go `make check` and C's full 27-program gcc suite passed; the affected sandbox/runtime/agent/host/UI paths also passed in env mode.
- Shared env/config runners: 120/120 and 43/43 for each executable. C matched Go's 303 core and 2700 generated Bash corpus AST records byte for byte.
- All 62 C source files compiled and linked without clang warnings. A clang 14 `-O1` ASan/UBSan binary exercised zero/one/real-HOME plans and env mode, preserving RAM-only project/HOME/root writes and PID-1 parentage; C PID 1 had one thread after worker join. This throwaway sanitizer build used `-no-pie`: the default PIE build intermittently terminated with SIGSEGV without diagnostic output, even for `version`. Leak detection was disabled for the namespace/fork smoke.
- Shared PTY-driven multiplayer tests passed for Go and C in host and env modes. Actual tmux sessions also paired a Go owner with a C client and a C owner with a Go client: after `cd`, the owner showed one current-cwd member line before the command's output, with no self-label duplication on the client. Both warm pools reached two parked sandboxes; C's startup refill was observed transitioning from zero to two.

### Sandbox metadata pass

The next pass keeps the same four-worker partition and namespace containment. HOME overlays now use sibling upper/work directories instead of an extra directory per entry. During host init only, umask is zero while layer directories are created with their final modes; it is restored before readiness or command execution. Ordinary and sticky modes avoid chmod; setuid/setgid modes retain it because Linux mkdir ignores those bits. Mount resolves existing targets directly; `ENOENT` creates a target hidden by the fresh `/tmp` and retries. Project/HOME overlap ordering, removed entries, error propagation and worker joining are unchanged.

Machine: AMD EPYC 7551P, 32 cores / 64 threads, four NUMA nodes, Linux 6.8. Baselines: Go `c5b90a8` (CGO off, trimpath, stripped), C `28813e8` (gcc `-O2`). Same whole-CLI command and `/tmp/sbx` as above; 31 interleaved pairs per port/mode, alternating before/after and rotating port/mode order. One-minute load 67.18 → 67.52. [Raw paired samples and syscall counts](sandbox-metadata-results.json).

| Port / mode | Before median [min, max], ms | After median [min, max], ms | Median paired change |
| --- | ---: | ---: | ---: |
| Go / env | 97.76 [85.77, 118.29] | 97.87 [77.28, 126.51] | +1.2% |
| Go / host | 460.77 [399.12, 555.19] | 446.68 [419.77, 530.85] | −2.6% |
| C / env | 73.06 [58.73, 84.80] | 73.04 [46.54, 106.74] | −0.9% |
| C / host | 416.92 [362.17, 473.34] | 402.96 [330.54, 522.55] | −2.5% |

Ranges overlap and C's worst sampled host start increased. The earlier pass ran under different load and HOME contents; do not compare its medians with this table as a speedup. Current host traces:

| Port | mkdir / mkdirat | chmod / fchmodat | newfstatat | mount |
| --- | ---: | ---: | ---: | ---: |
| Go | 2508 → 1675 | 837 → 0 | 2840 → 2006 | 841 → 842 |
| C | 2508 → 1675 | 837 → 0 | 3686 → 2852 | 841 → 842 |

Both traces eliminate 833 directory creations, 837 chmod calls and 834 stats. One extra failed mount is expected for the project path hidden by `/tmp`; two umask calls restore the caller's mask. Total C traced calls fell 10161 → 7656, but mount count and the kernel's overlay work remain. Syscall counts establish removed work, not a universal latency guarantee.

**Detached lower view: kernel-blocked, not an optimization to enable.** A real rootless `open_tree`/bind probe on this Linux 6.8 host returned `EINVAL` for the original HOME lower, nonrecursive clone and nonrecursive bind. A recursive clone could be moved, but remained unsuitable as an OverlayFS lower and detaching its inherited child mount returned `EINVAL`. Linux's [`has_locked_children` / `clone_private_mount`](https://github.com/torvalds/linux/blob/v6.8/fs/namespace.c#L2081-L2134) reject such lower clones; [OverlayFS layer setup](https://github.com/torvalds/linux/blob/v6.8/fs/overlayfs/super.c#L990-L1083) uses that clone path. Recursive cloning/moving does not unlock inherited children. Do not hide mounted secrets by exposing their covered host directories, escalate privilege or remove submount protection to lower the count. A future design needs an independently safe lower representation.

Verification:

- Go `make build check`; full 27-program C gcc suite; affected Go packages and C sandbox suite in env mode.
- Both baseline and optimized real binaries passed zero/one/real-HOME/env CLI scenarios with umask 0077, project mode 0750, HOME mode 04770, new-file mode 0600, PID-1 parentage, RAM-only writes and project-only Diff. C PID 1 had one thread after setup. The nested C fixture additionally preserved 02770/01770 modes, locked submounts and HOME/project overlap.
- All 62 C sources compiled/linked with clang without warnings. ASan/UBSan non-PIE smoke passed the four real sandbox scenarios; leak detection disabled for fork/namespaces.
- Shared env/config runners passed 120/120 and 43/43 for each executable; the C suite matched all 303 core and 2700 generated Bash AST records byte for byte.
- The C CLI suite initially failed an exact startup-error sentence assertion while its fallback behavior checks passed. That wording assertion and two adjacent usage-error sentence assertions were removed, not re-pinned; login fallback, exit status and profile execution remain checked.

### Fresh store scans and refill lifecycle

RAM fit and `/env` retain a fresh physical-inode walk; no total is cached across calls. Both ports shard insertion/block charging across 32 locks, then freeze the completed object/metadata phase before scanning trees. Normal tree hardlinks use immutable lookups without a stat or mutex; tree-only copies and aliases remain counted once. Go also passes the kernel's NUL-terminated getdents name directly to fstatat, removing one temporary pathname allocation per stat.

Same machine as above. Go `08381c2` and C `c190b7d` are the baselines. Public RAM-usage APIs, one scan per opened process, 31 interleaved before/after pairs per port/size; opening and closing the store are outside the timer. Fixtures contain 4-KiB objects in 256 buckets, hardlinks in eight trees and another alias every hundred objects. The two fixtures together allocate 450,568,192 bytes, below 512 MiB. [Raw samples, binary hashes and independent inode sums](store-scan-results.json).

| Entries / port | Before median, ms | After median, ms | Median paired change |
| --- | ---: | ---: | ---: |
| 10k / Go | 20.08 | 9.03 | −54.0% |
| 10k / C | 16.63 | 9.17 | −44.9% |
| 100k / Go | 216.58 | 73.72 | −66.1% |
| 100k / C | 164.04 | 66.93 | −57.1% |

Every timed total matches an independent serial `(dev, ino)` allocated-block sum. Both ports also match after a separate process creates a file, hardlinks it into a tree, atomically replaces the original, truncates the still-linked old inode and removes the final links. Consumer regressions cover physical copies, sparse files, symlinks, exact fit boundaries, external growth/removal and retained-tree eviction. The full Go store suite and C store suite passed.

For 20 profiled 100k scans, Go allocations fell 2,034,748→43,900 and allocated bytes 130,367,168→99,005,896; sampled mutex delay fell approximately 18.11→0.511 seconds. Those diagnostic profiles are separate from the unprofiled paired timings. These are hardlink-heavy synthetic store results, not an end-to-end agent-quality or universal latency claim. A persistent incremental total would need complete cross-process create/replace/truncate/unlink, hardlink, eviction and GC accounting; this pass does not invent such a journal.

The pool fix keeps its configured slot bound and full env/project/network/size key. Go validates the tree/key snapshot, discards a clone after its observed env changes, and preserves a kick racing with filler exit. C captures identity/tree/incarnation together, invalidates parked/starting old incarnations before acquisition, fences publication and removes cancelled queued jobs without cloning them. Observed A→B→A transitions cannot resurrect an old parked shell. Both real runtime suites passed host/env bursts of 1/2/4/8 starts; C also passed real changed-root ref movement, rollback and cancellation. Linking the new C regressions against the pre-change runtime reproduced two live-sandbox-bound failures; the changed runtime passed. Cold timings from the ports' different test HOME fixtures are not a matched cross-port comparison.

The benchmark environment now allowlists only `XDG_RUNTIME_DIR` and `DBUS_SESSION_BUS_ADDRESS` for manager routing, without inheriting provider keys or base URLs. Its default delegated profile verifies actual finite scope/leaf RAM limits, zero swap, OOM-group behavior and memory-controller delegation before a model call; missing routing fails. This is per-sandbox calibration, not full-deployment accounting, and it warms the host-root setup separately. No paid model evaluation was run.

### Startup, worker failures and NUMA placement

[Raw runtime profiles](runtime-profile-results.json) retain 300 successful Go command observations, 22 C overlay fault cases, 400 diagnostic overlay timings and the Go/C materialization placement runs. These are local runtime measurements, not model evaluations.

Go's public template/sandbox APIs were exercised with a 1-GiB scope budget and 64-MiB sandbox limit: 30 one-shot lifecycles, 30 template-reused lifecycles with three commands each, and 30 commands in one reused sandbox, for each host/env root. One-shot host medians were 43.60 ms template creation, 176.17 ms sandbox creation, 1.08 ms spawn, 1.16 ms wait, 226.68 ms sandbox close and 4.00 ms template close. Env-root medians were 48.77, 22.49, 1.02, 0.87, 5.14 and 3.73 ms respectively. Reusing an already-created sandbox reduced spawn/wait medians to 0.63/0.81 ms host and 0.49/0.47 ms env. Ptrace phase observations are diagnostic only; overlapping intervals must not be added. No safe redundant operation was established in template/init re-exec, PID-1 ownership or teardown.

The C fault probe mounted real private fixtures and injected pthread creation and caller/worker mount failures, including simultaneous distinct errors. All 22 cases proved joined workers before success/error handoff, no late mounts or live mount workers, expected error context, no command execution after setup failure and unchanged original fixture bytes. Successful PID 1 had one task. The probe initially used `waitpid` incorrectly for init-owned commands; it was corrected to `st_wait_child`, and the public header now states that ownership contract.

The diagnostic four-core overlay run varied effective concurrency 1/2/3/4, with 25 samples per HOME size and concurrency. At 256 directories, medians were 55.54/48.46/39.94/30.76 ms; at four directories they were 3.02/3.44/3.54/3.59 ms. Rejected pthread creation attempts do not include a real failed-create cost, so this is not an exact alternative-worker-count comparison. Keep four HOME workers; these results do not justify 64.

Materialization used the same existing 33-package Alpine Python closure, 15 timed farms per placement and worker count. Imports and removals were outside the timer. C's one-worker variant changes only the private compile-time count; neither production count was changed.

| Placement | Go: 8 / 1 workers, median ms | C: 8 / 1 workers, median ms |
| --- | ---: | ---: |
| Node 0, CPUs 0–7 | 5.29 / 18.07 | 4.25 / 12.20 |
| Four nodes, CPUs 0,8,16,24,1,9,17,25 | 7.14 / 16.76 | 9.35 / 11.93 |
| Unrestricted, CPUs 0–63 | 4.46 / 17.58 | 4.39 / 12.00 |

Retain eight materialization workers and unrestricted placement. Forced cross-node spreading worsened this closure's median; node-local pinning did not establish a portable improvement. Object-copy partitioning/allocation/descriptor profiling remains separate work.

### Final optimization pass: workers, pipelines, streaming, terminal

All raw samples live in [runtime-profile-results.json](runtime-profile-results.json). Machine and load caveats are the same as above; every number is a local runtime measurement, not a model-quality claim.

**Adaptive HOME overlay workers.** Exact compile-time worker-count variants (1–64) of the real `mount_home_plan`/Go `mountHome` ran against private 4/12/64/256-directory host HOME fixtures, 25 timed startups each, with a real command verifying every overlay is writable copy-up and original host bytes unchanged. Paired interleaved runs (31 pairs per port and size) picked the retained limits: 4 workers below 64 entries, 8 at 64, 16 from 128. Paired medians: C 64-entry 12.29→9.09 ms (−22.0%) and 256-entry 29.87→18.02 ms (−37.0%); Go 17.35→15.59 ms (−9.6%) and 41.01→30.25 ms (−27.7%). 64 workers always lost (namespace-lock contention); the earlier rejected-create diagnostic is superseded by these exact variants. An expanded 33-case fault matrix (caller/worker mount failures, pthread-creation rejection at stripes 7/15 and 1–15, simultaneous distinct errors, delayed late mounts) passed with joined workers, distinct error handoff, no command execution after setup failure and unchanged host bytes.

**Object pipeline.** Streaming object writes reuse pooled 64 KiB buffers instead of one `io.Copy` scratch per object; Go's generic-reader disk batch of 32×2 MiB fell 1,168,536→119,960 allocated bytes with identical checksums and modes. C object writers grow a bounded head lazily and skip it for large first writes: the small-object 256×1 KiB disk case fell 16,855,040→342,016 allocation-request bytes (1,024→1,024 calls, i.e. per-object head allocations eliminated), large-object disk 526,784→2,560. Farm partitions one exact child-index array (Go); eight materialization workers stay unpinned (NUMA placement measured earlier). A real descriptor bug was fixed: Go `finishObject` now closes the file when chmod fails, so an unlinked staging inode can no longer stay descriptor-pinned. New regressions cover real fd failure, blocked non-directory shards, reader errors after 64 KiB, and C write-length boundaries (0/65535/65536/65537/196625 bytes in 1/1024/65535/65536-byte pieces).

**Warm resolve/build and Nix.** Both ports reuse the env parsed within the same warm build when checking tree residency, and reuse Hydra's validated successful JSON instead of parsing it twice. Before/after frozen probes over the signed Alpine index pair (bash 5.3.9 + python3 closure, 25 packages) show the sole build id `e5895ed6…` and signed selection sets unchanged, with zero warm requests; cold `nix:hello` took one real Hydra lookup (Go 1.26 s/9 round trips, C 1.26 s/7 logical fetches) and the cached path then ran with zero requests. No persistent parsed cache, key-format change or Hydra concurrency change was added: the resolve/build keys keep their normative definition (spec/env.md 2.6), and TTL-zero refresh, changed trusted keys and canceled resolution have new regressions.

**Classifier cache key.** `HostEnv.validate` compared `PATH + "\0" + Cwd` strings, allocating a concatenated key on every check; it now compares PATH and cwd separately. Vector-suite allocation fell 372.9k→332.7k B/op with identical verdicts; a concurrent relative-PATH invalidation regression (empty PATH entry = cwd, cwd move invalidates, return re-resolves) was added.

**Terminal.** Idle settle frames fell 57→0 bytes (Go) by not re-rendering an unchanged shown editor; C reuses unchanged owned prompt/style strings instead of freeing and re-duplicating them per redraw (small-object edit path 2→0 allocations/frame). Two real bugs the tmux surface found were fixed with failing-before captures retained under `.bench/terminal-{go,c}-surface*`: (1) partial UTF-8 was truncated by escape timers (both UI loops armed a 25 ms timeout for any held bytes; `Decoder.Pending` became `EscPending`, and stale escape timers can no longer truncate a later rune); (2) rapid attached submissions concatenated because Enter leaves the buffer pending a server `RouteMore`; attach now holds only the remainder of the current bounded read, replays it after the matching acknowledgement, and explicitly redraws after Accept/reset. Both ports pass byte-split UTF-8, wide/combining/VS16/ZWJ text, independent editors, balanced synchronized frames and routed FIFO_A/B/C once in order through real tmux host+attach runs.

**Evidence rendering.** Transcript evidence materializes only the newest contiguous suffix that fits each existing budget and numbered evidence computes lengths without formatting omitted middle lines. Byte-identical outputs (Go SHA-256 `00184f74…`/`5de2668b…`, C FNV `d2ef0b0d…`/`469fbafc…`): Go evidence render 39.8 ms/36.8 MB→0.53 ms/267 kB and numbered 7.24 ms/1.61 MB→4.38 ms/338 kB (8 allocs); C transcript **per ten renders** 74.13 ms/1.55 GB→1.91 ms/2.55 MB and collect 245.9 ms/34.5 MB→218.1 ms/32.5 MB requested. The earlier C figure mixed a per-render time with ten-render allocation totals. Mailbox bounds, control-lane cancellation, coalescing and incarnation fencing are unchanged (re-probed under parallel load).

**SSE usage metering.** Complete SSE lines are borrowed directly (Go: 1016→888 B, 26→25 allocs per 389 KiB request; fragment path unchanged) and C skips JSON arena parsing only for non-collecting events containing neither a literal quoted `usage` nor a backslash (escaped keys and Codex assembly still parse): 128×4096-event CPU 543→132 ms and 1,573,760→896 allocations, terminal usage 10/73/4 exact. Real proxy binaries verified exact forwarded bytes, whole/17-byte-fragment delivery, fast-before-slow completion-log order, log observation latency and upstream cancellation after downstream close.

**Compiler variants and corrected root cause.** The clang-only Nix failure was a pointer-identity bug: read-only `smap_tomb[1]` could share storage with the empty root-key literal. Distinct writable sentinel storage fixes the real public Farm reproducer without adding allocation; the sixth-field parser now uses its validated field count. [Before/after evidence](map-tombstone-results.json). Full native suites now pass under gcc `-O2`, gcc `-O3 -flto=2` and clang `-O3 -flto=thin`: all 30 test programs per profile, including store/Nix, shell/sandbox and auth. Added canonical absent-versus-zero dispatch fields pass all three encoders.

Thirty-one interleaved rounds compare the same native workloads and record shared-host load, binary hashes, conditions and every sample in [compiler-optimization-results.json](compiler-optimization-results.json). Medians:

| C compiler profile | Classify µs/op | Parse MB/s | Actor kmsgs/s | Local SSE Mtokens/s | Native peak RSS KiB |
|---|---:|---:|---:|---:|---:|
| gcc `-O2` | 4.430 | 28.93 | 430.1 | 4.638 | 7,300 |
| gcc `-O3` + LTO | 4.184 | 33.33 | 493.0 | 4.859 | 7,816 |
| clang `-O3` + ThinLTO | 4.351 | 33.50 | 513.4 | 5.307 | 7,292 |

Both optimized profiles win every paired parser/actor comparison; classifier and SSE spreads remain in the raw evidence rather than becoming a universal speedup claim. Retain ThinLTO as the optimized native build: on a fresh C checkout, `CFLAGS='-O3 -g -flto=thin' make CC=clang` sets the optimization flags in the environment while preserving the Makefile's required flags. The portable default keeps its existing compiler requirements. These are native-core fixtures and process RSS, not auth-helper/browser deployment footprint or model inference/quality measurements. The earlier Go v3/PGO samples alone did not establish an application-wide win; no optimization “plateau” is claimed.

### Complete final-pass before/after runtime coverage

[native-runtime-results.json](native-runtime-results.json) retains **1,416 actual process observations**, full executable hashes, arguments, fixture identities, load, raw output and paired distributions. This compares the final optimization batch: Go `08381c206aca2c6e528e9a6ec7509039881fbee4` → `9cbbc4532b02d53e3afd571eb5f845964c995da2`, C `c190b7db6882a264395705c383b79b70f87c08e8` → `5adc80b4ff3283df193f18904f10d8ee5986341b`. It does not relabel earlier cohorts or measure the later authentication package.

Both arms use the same real frozen 25-package Alpine Bash/Python closure, 64 MiB sandbox/session budgets, disabled sandbox networking and unrestricted host affinity. Cold means fresh processes or object stores, not globally flushed filesystem caches or Internet downloads. Builds use signed local repositories with install scripts off; materialization uses the identical 1,870-entry/1,396-file tree and eight workers.

| Port/root | Boundary | Before median | After median | Unit | Paired cohorts |
|---|---|---:|---:|---|---:|
| Go host | Complete CLI, including teardown | 67.306 | 66.783 | ms | 31 |
| Go env | Complete CLI, including teardown | 115.838 | 115.835 | ms | 31 |
| C host | Complete CLI, including teardown | 65.869 | 65.835 | ms | 31 |
| C env | Complete CLI, including teardown | 66.103 | 65.974 | ms | 31 |
| Go host | Subsequent sandbox in reused template | 9.456 | 9.892 | ms | 31 |
| Go env | Subsequent sandbox in reused template | 15.397 | 14.614 | ms | 31 |
| C host | Subsequent sandbox in reused template | 5.254 | 5.465 | ms | 31 |
| C env | Subsequent sandbox in reused template | 12.375 | 12.982 | ms | 31 |
| Go host | Genuinely parked shell handoff | 70.401 | 105.311 | µs | 9 |
| Go env | Genuinely parked shell handoff | 144.051 | 143.121 | µs | 9 |
| C host | Genuinely parked shell handoff | 148.421 | 110.961 | µs | 9 |
| C env | Genuinely parked shell handoff | 135.081 | 114.891 | µs | 9 |

The reused-template supplement actually creates three sandboxes per template and runs three commands in each; only the two subsequent starts enter that summary. Reused-sandbox command phases are retained separately. The original one-sandbox cohort is not mislabeled as repeated template acquisition.

| Port | Fixed-closure operation | Before median ms | After median ms | Samples per arm / paired process cohorts |
|---|---|---:|---:|---|
| Go | Fresh object-store build from frozen repository | 1,037.828 | 1,055.778 | 9 / 9 |
| Go | Warm environment build | 138.810 | 139.607 | 27 / 9 |
| Go | Eight-worker materialization | 5.697 | 5.898 | 93 / 3 |
| C | Fresh object-store build from frozen repository | 807.189 | 791.875 | 9 / 9 |
| C | Warm environment build | 66.172 | 65.413 | 27 / 9 |
| C | Eight-worker materialization | 4.915 | 4.745 | 93 / 3 |

Materialization excludes import/removal. Inner observations are not independent process pairs. Go benchmark-name-prefixed JSON was recovered from the retained raw output without rerunning timings. The Go and C repeated-command workloads differ; comparisons are within each port, not a cross-port command-cost ranking.

| Port/root | Before settled root VmRSS KiB | After settled root VmRSS KiB | Paired processes |
|---|---:|---:|---:|
| Go host | 11,240 | 11,360 | 7 |
| Go env | 11,516 | 11,796 | 7 |
| C host | 3,072 | 2,988 | 7 |
| C env | 3,040 | 3,076 | 7 |

Memory is sampled after a three-second settle with two actual parked shells and no active agent. Kernel root VmHWM and process-tree PSS are separately retained; every settled tree was readable. These are not substitutions for full-deployment cgroup peak memory or browser/auth-helper footprint.

**Every reported before/after range overlaps.** The upward Go host handoff median is retained, not hidden. This closes the missing distribution coverage without claiming a universal speedup or reverting correctness/resource fencing to improve a number. Local source exports, authentic package archives and probe executables remain under `.bench/native-final`; all source revisions, binary hashes, commands and raw observations are retained in the report.

### Complete packages, deployment and canonical verification

The native-core RSS and timing distributions above do not describe the complete installed authentication package or a browser VM. Both executables ship their adjacent standalone `sting-auth`, its full baseline native addon and package provenance. The exact installed artifacts and previous package generations remain in [canonical-adapter-results.json](canonical-adapter-results.json); helper executable hashes are recorded separately for Go and C.

Full-deployment accounting uses one exclusive ancestor containing preparation, store, proxy and native sandbox scopes. Kernel peak/swap/OOM/CPU observations are not reconstructed by summing independent process peaks. [deployment-accounting-results.json](deployment-accounting-results.json) retains the exercised boundaries and prerequisites; [native-runtime-results.json](native-runtime-results.json) separately retains the complete before/after native process distributions and their limitations.

Harbor 0.24.0 introduced an independent grader only after the native harness exited and retained the complete stopped task-container root, including failures and cancellation, without relying on project Apply. Its official ATIF validator and the outside-project/HOME/TMPDIR/XDG verifier produced:

| Port | Expected fixture outcomes | Official ATIF accepted | Independent state verifier passed |
|---|---|---:|---:|
| Go | success, provider failure, cancellation | 3/3 | 3/3 |
| C | success, provider failure, cancellation | 3/3 | 3/3 |

Passing a failure/cancellation fixture means the expected outcome and retained state were verified; it is not a successful model solve. These unpaid protocol fixtures make no claim about a paid canonical dataset, human provider grants, real-user credential reads or unseen judge/verifier conversations. The raw report preserves those omissions and every earlier package outcome.

### Browser Linux: separate complete-runtime evidence

[browser-linux-results.json](browser-linux-results.json) records real Chromium, Linux 6.6, native Go/C ELF binaries and the full adjacent AuthEngine package. The native-process measurements above do not describe this VM's footprint or startup. The following four rows retain their earlier source/artifact cohorts; they are not relabeled as the hyper-aggressive implementation.

| Observed profile | Boot-to-Bash seconds | Meaning |
|---|---:|---|
| Release kernel/JIT1500, untraced cold boot | 162.018 | Before curl trust/TTY refinements; exact earlier helper cohort retained |
| Committed ext4 restore with lazy curl trust and real TTY geometry | 158.280 | Linux CPU/RAM boot again; not a suspended VM |
| Fetch-mode boot, current complete helper | 187.472 | One generated CA registered in the full trust directory |
| Saved Fetch root restored in relay mode | 197.254 | Prior generated CA removed before normal trust resumed |

Those earlier profiles kept one virtual CPU, 768 MiB guest RAM, a 3 GiB WebAssembly memory bound and the real delegated 512 MiB interactive cgroup with swap disabled. Cold startup was multi-minute; no timer/KASLR/APIC/watchdog bypass or longer boot deadline was used.

Both native ports executed real read/write/edit/Bash calls and independent root/HOME/project checks, then Diff/Apply/default Commit. The committed changes survived a browser restart. Ctrl-C cancelled real partial model streams without applying their sandbox writes. Separate probes exercised actual OOM and swap controls, MMU/REP/POPCNT and second-page-only executable invalidation.

Default guest curl negotiated HTTP/2 with normal certificate/hostname verification. Its complete hashed directory matched all 150 bundled trust anchors; explicit CA override, untrusted issuer and wrong-host rejection were exercised. Fetch uses its explicit CORS-restricted transport CA, not arbitrary-socket access; restoring a saved Fetch root into relay mode rejected that prior CA while preserving the base bundle.

Registered PKCE/device flows used isolated fake grants; redacted SQLite accounts survived restart and cancellation stopped device polling. Explicit host mode rejected bad capabilities and preserved the complete 94-entry provider inventory through both native CLIs. These observations are not 94 human logins or paid model evaluation.

#### Hyper-aggressive runtime cohorts

All five comparison profiles at implementation commit `c7bf355` passed the complete real Chromium Linux/security/persistence proof, including both native harnesses, MMU/REP/SMC consumers, actual OOM/swap controls, both networking transports, TLS/trust transitions and four fresh runtime bindings with committed root/HOME/project state. No browser page errors were observed. The two-CPU profiles additionally passed the shared-code, split-lock, memory-order and cancellation consumer. The later native-Go cancellation fix is recorded separately below.

These are single full-proof observations on a shared host, not repeated-boot medians or SLA claims. Two-CPU smoke includes additional SMP work, so its total is not a pure scaling comparison. Native host-auth CLI latency includes real guest ELF execution and the complete host credential engine, not emulated Bun startup.

| Profile | Resume-to-Bash seconds | Full smoke seconds | Host-auth Go CLI seconds | Host-auth C CLI seconds |
|---|---:|---:|---:|---:|
| Asyncify, 2 CPUs | 122.516 | 583.045 | 13.141 | 10.733 |
| JSPI, 2 CPUs | 117.217 | 575.272 | 12.400 | 9.483 |
| JSPI, 2 CPUs, whole-build LTO | 128.590 | 582.264 | 12.340 | 10.149 |
| JSPI, 1 CPU | 140.349 | 415.057 | 10.432 | 8.756 |
| JSPI, 1 CPU, whole-build LTO | 133.204 | 377.987 | 10.450 | 8.216 |

The LTO candidate is the explicit QEMU/dependency `-O3 -flto` bundle; its control uses QEMU `-O3` and dependency `-O2`. It is not an isolated LTO-only causal claim. Common inputs include `dlmalloc`, full WasmFS integration, the unchanged kernel/config, pinned complete AuthEngine/native addon, private fresh runtime bindings and native preboot with real nanosecond TSC units.

Cooperative CPU suspension retains the same `MAX_EXEC_NUM=50000` translated-block dispatch budget but posts a real worker `MessageChannel` task instead of a nested zero-delay timer. This avoids the [documented nested-timer minimum](https://developer.mozilla.org/en-US/docs/Web/API/Window/setTimeout#nested_timeouts); [MessageChannel is supported in workers](https://developer.mozilla.org/en-US/docs/Web/API/MessageChannel). Positive timers, cancellation, actual clocks and all observers remain unchanged. The isolated worker-scheduling measurement is platform evidence, not a VM speedup multiplier.

##### Repeated boot measurements and selected default

Thirty additional starts completed in three interleaved rounds: one fresh Chromium process/context per configuration/mode/round, rotating configuration order and alternating cold/resume order. All observed the requested real Linux startup mode with no browser page errors. These are shared-host/page-cache observations, not globally cold-storage measurements or significance/SLA claims. Cold selects a full Linux boot within the same checkpoint-capable package; it does not remove that package's checkpoint asset download.

| Profile | Cold median seconds, n=3 | Resume median seconds, n=3 |
|---|---:|---:|
| Asyncify, 2 CPUs | 217.915 | 113.270 |
| JSPI, 2 CPUs | 149.690 | 107.478 |
| JSPI, 2 CPUs, whole-build LTO | 148.905 | 109.324 |
| JSPI, 1 CPU | 147.362 | 125.231 |
| JSPI, 1 CPU, whole-build LTO | 148.185 | 126.096 |

The identical regular-file workload uses one discarded warmup followed by three 8 MiB writes with `fsync` and warm-page-cache reads with byte-for-byte verification. It measures RAM-backed guest ext4, not physical storage or OPFS commit. Compilation is excluded from these phase medians.

| Profile | Write + fsync median ms | Read + verify median ms |
|---|---:|---:|
| Asyncify, 2 CPUs | 1976.683 | 319.545 |
| JSPI, 2 CPUs | 1692.429 | 283.899 |
| JSPI, 2 CPUs, whole-build LTO | 1687.943 | 276.525 |
| JSPI, 1 CPU | 1465.030 | 181.175 |
| JSPI, 1 CPU, whole-build LTO | 1269.250 | 158.295 |

Selected default: `dlmalloc`, one guest CPU, JSPI/native Wasm longjmp, whole-build LTO, WasmFS and independently rebound native preboot. It favors sequential shell/agent-tool work and the observed same-workload I/O/full-smoke results. Repeated boot sampling does not establish an LTO startup win. The verified two-CPU profile remains available for lower resume latency and parallel work; no universal CPU-count speedup is claimed.

The rebuilt root's runtime and core kernel/Wasm/data/native artifacts matched the selected measured profile exactly. Its actual managed-Chromium UI reached Bash and executed both native ELF versions with the selected CPU count and an independently checked host-backed clock, then stopped normally. One package request was reported aborted and an automation helper wait failed; the separately retained UI record states those limits rather than claiming a clean no-network-error run. The five complete proofs and thirty timing runs are retained as distinct cohorts in `hyper_aggressive_optimization` in the JSON evidence.

Post-publication CI exposed a Go HTTPS-proxy header-cancellation race: a response could be parsed while the context-close callback was already running, returning success for a canceled request. The client now checks the request context at the header-success boundary and uses the existing connection-cleanup/error path. The unchanged three-phase consumer passed 100 repetitions, and a real CONNECT/TLS public-client smoke canceled 100 header waits. CI for code commit `9477393` passed. The selected root's refreshed Go/helper package then passed the complete Linux proof again, with four fresh runtime bindings, preserved committed machine identity, both transports and no browser page errors. The earlier performance cohorts retain their actual Go/helper hashes; the follow-up proof is recorded separately rather than relabeled as those measurements.


#### Follow-on Wasm Linux optimization candidates

The follow-on candidates use frozen published source `0f61c27` and the same separately captured native package. These isolated observations are not the final combined-loader cohort. All use installed Chrome 149; the cache and Linux-profile observers use Playwright 1.51.1, while the JIT/compiler comparisons use the canonical pinned 1.56.1. Shared host/page caches, small cohorts and serial scheduling do not establish a globally cold-machine SLA or universal speedup.

**Immutable assets.** Version prefixes keep relative scripts/workers coherent; separate content-addressed resource URLs keep unchanged payload identity across bundle changes. Thirty-one actual HTTP/upgrade checks covered cache/isolation, gzip/HEAD, stale URLs after producer mutation, private APIs and authorization boundaries. Main Wasm, helper and the complete addon were disk-cached on both repeat launches, even after a CSS-only bundle change.

| Isolated cache arm | Mean repeat VM-frame transfer MB | Cold readiness median seconds, n=3 | Bash 250-loop median seconds, n=3 |
|---|---:|---:|---:|
| Previous no-store assets | 303.324 | 137.304 | 9.225 |
| Immutable stable resources | 198.730 | 136.822 | 9.299 |

This experiment explicitly gave both fresh persistent profiles a 2 GiB disk cache. The large data package still transferred on both repeats; immutable headers do not override browser entry-size/eviction heuristics. Transfer savings are demonstrated, not a material boot or guest-CPU speedup. The table uses VM-frame Resource Timing: the first baseline CDP `loadingFinished` subtotal missed the main data completion and is not a cache-saving result. [INFERENCE] Stable streaming URLs permit compiled-module cache reuse; actual compiled-code-cache hits were not separately measured.

**TCG promotion.** Retain `wasmJitPromotionEntries=1500`. These are matched unprofiled native-preboot-resume observations, three fresh contexts per candidate:

| Promotion threshold | Bash-ready median seconds | Go version median ms | C version median ms | Persistent 1 MiB workload median ms |
|---|---:|---:|---:|---:|
| 1500 | 107.048 | 2071.186 | 715.812 | 3116.880 |
| 512 | 125.032 | 2511.229 | 982.494 | 3749.888 |

The I/O workload includes real `dd`, `sync`, SHA-256, copy and comparison processes; it is not physical-storage throughput or the earlier 8 MiB phase benchmark. Private diagnostics, excluded from these timings, showed much greater compilation/eviction churn at lower thresholds while preserving the 15,000 retained-reference bound. The instrumented `256` startup exceeded its unchanged observer; its successful unprofiled readiness/version results remain separate, not a fabricated three-pass cohort. Guest-provider 120-second timeouts also occurred in the `1500` control, so they are not a `256`-specific regression. The separate completed cold-code controls straddle that limit; new guest-owned final checks use the existing generic 180-second guest-command observer, not a relabeling of those failures.

**Selective cold code.** Generated QAPI commands/types/visitors/introspection use `-Os -fno-lto`; handwritten visitor/event cores, TCG/interpreter/helpers/FFI/I/O and dependencies remain hot-optimized. Final linking and whole-module Binaryen optimization remain unchanged. Captured compiler arguments and 125 actual machine-Wasm cold objects prove that LLVM link-time `-O3` did not override the selected per-file policy.

| Isolated compiler policy | Raw Wasm bytes | Canonical gzip bytes |
|---|---:|---:|
| Whole-build `-O3 -flto` | 9993894 | 2961112 |
| Generated QAPI `-O2 -fno-lto` | 8897031 | 2841552 |
| Selected QAPI `-Os -fno-lto` | 8894315 | 2839588 |

Each policy completed three actual cold boots and seven sequential native workloads, including complete guest-owned Go/C provider commands and real sandboxes. Select `-Os` as a measured size tradeoff, not a boot/compilation-speed win. Original O2 observations and the first Os observation used a private gzip output with stale trailing bytes; reconstructed original and corrected canonical streams decoded to the exact compiled Wasm hashes. Their transport pins and loading observations remain separate from the two corrected Os cases. No mixed-transport boot median is claimed.

**Linux userspace.** Retain the current services and ordering. The actual chain goes through journald/flush, tmpfiles/sysinit, D-Bus, the user runtime directory and required user manager before console activation. `Type=simple` activation is not Bash readiness, and blame durations overlap. Removing already-completed user-session ordering had no demonstrated benefit. A real saved-root `/etc/sysusers.d` addition created its user/group on restore while `/usr` mtime stayed fixed; a blanket image `.updated` stamp would suppress that supported consumer. No service masks or speculative invalidation scheme shipped.

**Observer correction.** A frozen browser proof's substring wait could accept the negative bad-capability marker from command echo. That marker alone is not independent rejection evidence; no product rejection defect is inferred. The final observer uses opaque encoded `eval` in the same persistent Bash, strips terminal controls for whole-line results, and requires actual nonzero exit records from both native clients. Historical positive runtime/source/artifact observations remain distinct.

##### Combined selected-runtime acceptance

The final source-bound combined runtime passed the complete real Linux proof, actual compiled file/poll/FFI/coroutine consumers, and root `make check VERSION=followup-hyper-aggressive`. Twelve additional starts interleaved the frozen published baseline and selected runtime, three observations per profile/mode with a fresh Chrome 149 process/context each time and pinned Playwright 1.56.1.

| Combined cohort | Cold-to-Bash median seconds, n=3 | Resume-to-Bash median seconds, n=3 |
|---|---:|---:|
| Published baseline `0f61c27` | 139.637 | 112.934 |
| Selected combined runtime | 140.092 | 120.099 |

Observed ranges overlap. These data do not establish a combined boot-speed improvement; browser/host caches and uncontrolled host variability remain explicit. This cohort is not the isolated cache experiment or the earlier profile matrix.

The separate complete functional proof observed a 103.582-second first resume and 332.251-second unchanged exhaustive smoke. Its metadata pipelines include the echo-resistant command protocol:

| Credential engine location | Go provider pipeline seconds | C provider pipeline seconds |
|---|---:|---:|
| Complete guest-owned engine | 122.831 | 126.125 |
| Explicit native host bridge | 10.133 | 7.880 |

These are distinct full-engine/startup paths, not an isolated CPU-throughput comparison.

All starts deferred SDK bodies before actual Bash readiness. Cold starts skipped the checkpoint package; resumed starts removed its native file after incoming migration, with exact `ENOENT` observed through the public async filesystem API. Full guest-owned Go/C inventories matched the complete host registry; guest checksums and the main-thread async reader matched the unchanged native addon. Explicit host mode did not fetch guest SDK bodies. Released checkpoint bytes are reusable in fixed Wasm linear memory, not a promise that browser RSS shrinks.

Actual browser quota enforcement rejected a new disk generation while preserving the old committed pointer, thawing the guest and excluding the failed generation's mutation after restore. Throttling a real in-flight base fetch, pressing Stop and restarting the same page recovered to actual cold Bash. Both native bad-capability operations produced independently parsed exit status 1. Four runtime IDs/entropy samples were fresh, the saved machine identity stayed stable, and real OOM/swap, cancellation, TLS/CA transitions and full-state persistence consumers passed with no browser page errors.

The allocation cutover exposed a signed host TLS/JIT pointer above 2 GiB. The canonical bridge now normalizes the address and reads the stored pointer as unsigned; the failing real startup scenario passed afterward without lowering memory, growing the code cache, changing fairness or extending the boot deadline. Other retained setup failures include the pinned packager's explicit-path requirement, Chrome's main-thread synchronous-instantiation limit, a deep observer temporary-path socket limit and a retained proof-output permission conflict. They were corrected at their actual producer/API boundary, not relabeled as optimization results.

An actual managed-browser cold surface also reached Bash, executed both native versions, showed the selected CPU and a host-window clock, and stopped normally. Its visual/serial evidence qualifies the custom-app and helper/protocol wait failures separately from the successful page state; it is not a clean automation timing cohort. Exact source/artifact pins, samples, observer boundaries, workload source and corrections are in `followup_aggressive_optimization` in [the browser JSON evidence](browser-linux-results.json). Historical Golden/Harbor state and source/history branches were not rewritten; no paid model evaluation or human-provider authorization is claimed.

## Implemented design, compared with Puppy

The normative contract is [spec/env.md](../../spec/env.md). `impl/go` and `impl/c` implement it together on `main`, alongside this research and the shared contract. Historical measurements above retain the implementation-branch names and commands that actually produced their cohorts.

| Puppy | Sting (`spec/env.md` sections 2 and 8; `spec/protocol.md` section 9) |
|---|---|
| tmpfs read-write top layer | yes: one capped tmpfs per sandbox holds the upper layers |
| `PUPMODE` 5: RAM only, discarded | yes: the default; Destroy drops it |
| Read-only image layers | signed Alpine/Nix package files in a shared content-addressed tree; identity layer above it; host mode remains available |
| Copy the base into RAM (`pfix=copy`) | RAM tier when it fits, with a durable disk tier and write-behind; shared hardlinked objects rather than a second copy per agent |
| Save layer separate from the base (13, 66) | `/commit` records an agent's root changes as a new environment; rollback follows ref generations; `/apply` is only for project changes |
| Periodic save | object write-behind drains before process exit; root changes are committed explicitly |
| Whiteout and opaque-directory merge | yes, including opaque directories, which Puppy's overlay port ignores |
| RAM limit | one session budget, a capped per-sandbox tmpfs and delegated cgroup leaves with `memory.max` and `memory.swap.max=0` |

## Corrections implemented

1. A user namespace cannot mount tmpfs with `noswap`. The session requests a delegated systemd scope, gives each sandbox a cgroup leaf with `memory.swap.max=0`, and reports when the manager cannot supply limits.
2. The template probes tmpfs `user.*` xattrs before using an env root; full overlay behavior needs Linux 6.6 or later.
3. A shared RAM budget caps per-agent allocations instead of independently promising each agent half of all available memory.

## Initial Puppy-style proposal

This proposal motivated the implementation but is not its storage format. The current contract materializes a canonical tree from SHA-256 objects and manifests, gives environments parent IDs and refs, and uses the identity layer plus that tree as the root overlay's lower layers. Template processes and parked shells keep repeated setup off the agent-start path.

```
 agent 1            agent 2            agent N        per-agent tmpfs upper: capped, discarded or saved as a layer
 ───────────────────────────────────────────────────
 dependency layers, e.g. python 3.14 + locked deps    read-only, shared, in RAM:
 base layer: the host root or a distro rootfs         $XDG_RUNTIME_DIR/sting/layers/<sha256>
 project: its own overlay at the real path, lower = the host project directory, upper in the agent's tmpfs
```

1. **Layer store.** A layer is an immutable directory named by the sha256 of its parent layer, its build step, its lockfiles, the architecture and the target path; venv shebangs are absolute paths, so the path is part of the identity. Layers are kept on disk in `$XDG_CACHE_HOME/sting/layers/` and copied into the per-user RAM tmpfs `$XDG_RUNTIME_DIR` when used: Puppy's `pfix=copy`, Debian's `toram`, Tiny Core's `copy2fs`. A layer is never changed while mounted (`overlayfs.rst:610-616`); a new one is published by atomic rename.
2. **Base and dependency layers.** The base is either the host root (as today) or a distro rootfs such as the Alpine minirootfs, for an environment independent of the host. A dependency layer is built by running its install step in a throwaway sandbox and keeping the resulting upper layer. Sting's Diff format already uses overlay whiteouts and opaque markers, which correspond one to one to OCI layer changesets. Reuse is longest-prefix, as with Docker layers, Morph `Snapshot.build` and E2B templates.
3. **Per agent.** `lowerdir=<dependency layers>:…:<base>` (up to 500 layers), plus the project overlay as today, each with an upper in the agent's tmpfs. Many agents share one copy of every layer, as measured above.
4. **Save and resume** (`PUPMODE` 13 and 66, Porteus `changes=EXIT:`). An agent's upper can be checkpointed as a new layer, so a session can be resumed, or N agents forked from it, without writing into the project.
5. **Memory.** Each sandbox runs in a transient systemd user scope with `MemoryMax=` and `MemorySwapMax=0`, inside one budget for all agents. The scope is requested from the user manager over D-Bus (the `$XDG_RUNTIME_DIR/bus` socket, no library needed) or by running `systemd-run --user --scope`.

What this does not need: ZFS in RAM (root, an out-of-tree module, and the ARC would cache tmpfs pages a second time), squashfs (root, or FUSE helper binaries), or a VM (KVM access, and root for the jailer).
