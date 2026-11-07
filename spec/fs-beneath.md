# Strict descriptor-relative file opening

Implemented by Go `internal/fsat.OpenBeneath` and C `st_fs_open_beneath`.
This is a building block for project capture/Apply, **not an integrated upload
or Apply operation, a sandbox, or a generic replacement for existing agent
file tools' symlink-following semantics**.

## Contract

- Borrow an explicit, live directory descriptor. Reject negative descriptors,
  including `AT_FDCWD`; never use ambient cwd as a confinement boundary. The
  caller must keep the descriptor open for the whole call.
- The path is a canonical relative byte string of 1..4095 bytes. Reject leading
  `/`, empty components (including repeated/trailing `/`), `.`/`..` components,
  and any NUL. C takes a sized `st_str`, not a truncated wire string. Paths above
  4095 bytes fail with `ENAMETOOLONG`; the native filesystem may have a smaller
  limit. Spaces, UTF-8 and ordinary dot-prefixed names are not rewritten.
- No symbolic link may be followed in **any** component, even an internal link.
  The API cannot return an `O_PATH|O_NOFOLLOW` symlink handle. Absolute symlink
  targets and intermediate-directory symlink swaps cannot
  become a route outside the opened root.
- Always set CLOEXEC atomically at open. Return an owned descriptor or an error;
  retain the caller's root descriptor. Retrying EINTR does not relax policy.
- Supported flags are access mode and `APPEND`, `CREAT`, `TRUNC`, `EXCL`,
  `DIRECTORY`, `NONBLOCK`, `NOFOLLOW`, `CLOEXEC`, `SYNC`, `DSYNC`. Reject unknown
  bits and invalid access mode 3. `EXCL` requires `CREAT`; `TRUNC`/`APPEND` require
  writable access. Permission bits may be only 0000..0777 and must be zero unless
  `CREAT` is set; native umask still applies. C validates the full uint32 mode
  **before** converting to Darwin's smaller `mode_t`.
- Invalid syntax/flags/mode/root policy returns `EINVAL`. Other native errno
  values are not required to match between Linux and Darwin. There is no
  fallback to plain `openat`, path concatenation, `realpath` followed by open,
  or a userspace component walk.

The original root remains anchored if its pathname is renamed/replaced. This
is an object/descriptor boundary, not a promise that an opened inode continues
to have the same pathname or ancestry after another process renames it.

## Native enforcement

Linux uses native `openat2` with `RESOLVE_BENEATH|RESOLVE_NO_SYMLINKS|
RESOLVE_NO_MAGICLINKS`, CLOEXEC and NOFOLLOW. Missing syscall/kernel support
fails; it is never replaced by a weaker successful open.

Darwin uses native `openat` with `O_RESOLVE_BENEATH|O_NOFOLLOW_ANY|O_CLOEXEC`.
The public Darwin `O_RESOLVE_BENEATH` ABI value is 0x00001000, independently
verified in the installed SDK and Apple's XNU source; the pinned Go x/sys
version does not export that constant. It is **not** a Linux flag/syscall
number. Darwin rejects `O_NOFOLLOW|O_NOFOLLOW_ANY` together, so the adapter
removes the redundant leaf-only bit before applying the stronger ANY policy.

The verified baseline is **macOS 15.5 / Darwin 24.5**. A kernel-release gate
rejects older or malformed releases with `ENOTSUP`, rather than trusting that
an SDK flag unknown to an older kernel will be enforced. Both implementations
use the same strict three-component, bounded-decimal release policy. Versions
after the baseline retain the public ABI assumption; acceptance on another
release/architecture still requires executing its tests. No older-macOS
confinement support is claimed. CI includes macOS 14 fail-closed behavior and
macOS 15 enforcement; remote CI execution is separate from local evidence.

Sources inspected:

- [XNU 11417.121.6 fcntl ABI](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.121.6/bsd/sys/fcntl.h)
- [XNU 11417.121.6 pathname lookup](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.121.6/bsd/vfs/vfs_lookup.c)

Canonical-path rejection plus no-symlink traversal is deliberate. This API does
not extrapolate Darwin's general beneath-resolution behavior to all Linux
`openat2` modes, symlink/`..` combinations or rename races.

## Evidence and exclusions

`vectors/fs-beneath.tsv` has 31 path/flag/mode accept/reject cases, with path
bytes encoded as hex (`-` means empty), portable comma-separated flag names and
octal permissions. Fixtures contain regular/nested/Unicode/spaced files,
internal/external symlinks and an outside sentinel. Both implementations consume
the same 18 kernel-release cases in `vectors/fs-beneath-release.tsv`.

Native macOS 15.5 and Linux ARM64 tests verify creation/truncation and modes,
unchanged outside files, CLOEXEC, root rename/replacement, invalid/closed root
descriptors, and 2,000 lookup iterations racing an actual intermediate directory
against an outside symlink. Every fourth iteration also attempts a truncating
write; the outside write sentinel must remain unchanged. Race fixtures verify
the attack actually ran, not merely that an uncontended open succeeded. Go
race detection, CGO-disabled tests, vet/style and C ASan/UBSan pass. Native C also
passes ThreadSanitizer. Older-Darwin tests explicitly require failure with no
creation/truncation, rather than treating skipped enforcement as acceptance.
Full Linux ARM64 `make check` passes with the shared filesystem cases in both
conformance gates and the C primitive compiled into the complete application;
auth lifecycle, real sandbox/cgroups and binary parity pass. The historical
unavailable Alpine re-fetch remains an explicit skip. Go filesystem tests also
cross-compile for Linux amd64/Darwin amd64, without runtime acceptance claims.

This does not reject hardlink aliases, submounts, FIFOs/devices/sockets, unstable
contents, APFS case/Unicode collisions or a stale host baseline. Callers still
need descriptor-relative enumeration, file-type policy, bounded manifests,
stable snapshot/digest checks, symlink-text capture, conflict-safe explicit
Apply, staged publication and durability. It is not yet wired into those
production operations. Existing Linux agent/commit lookup semantics are unchanged;
the full native applications remain unsupported.
Linux additionally denies procfs magic links; mounted descriptor/device portals
on Darwin are not a substitute for the missing mount/special-file policy.
