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



## Implemented design, compared with Puppy

The normative contract is [spec/env.md](../../spec/env.md). Go and C implement it on their own branches; `main` keeps this research and the shared contract.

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
