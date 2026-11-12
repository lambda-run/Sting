#!/usr/bin/env bash
# macos-vz-seed — stage the pinned external artifacts the production
# initramfs tree needs: busybox, bash + its runtime libs (the agent shell
# is a real bash), the musl loader, and the virtio kernel modules.
#
# The Go daemons, certs, and daemon.args are handled by macos-vz-image.sh /
# macos-vz-boot.sh; this script covers the pieces those can't compile —
# fetched from a pinned Alpine aarch64 release and verified by sha256
# before anything is staged. A digest mismatch is a hard failure: the
# initramfs must never carry an unpinned binary.
#
# Kernel modules and vmlinuz-virt are artifacts of the pinned kernel build
# (external — they cannot be produced from this repo). This script verifies
# their presence after staging the fetchable pieces.
#
# Usage: macos-vz-seed.sh [--image-dir DIR]
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
IMAGE_DIR="$REPO/vmvz/image"
while test $# -gt 0; do
  case "$1" in
    --image-dir) IMAGE_DIR=$2; shift 2 ;;
    *) echo "usage: macos-vz-seed.sh [--image-dir DIR]" >&2; exit 2 ;;
  esac
done
TREE="$IMAGE_DIR/initramfs-build"

# Pinned Alpine v3.23 aarch64 packages — digests of the .apk archives.
ALPINE="https://dl-cdn.alpinelinux.org/alpine/v3.23/main/aarch64"
BUSYBOX_APK="busybox-1.37.0-r30.apk"
BUSYBOX_SHA="d3c919f1f142e41ba83c7dbcc392388f23f840dda6867719e660ebb9cc681254"
MUSL_APK="musl-1.2.5-r24.apk"
MUSL_SHA="d7043c549029c98d438e9bc94213b006e5c88540eb58d1f5b0f0d1d56dbf9c98"
BASH_APK="bash-5.3.3-r1.apk"
BASH_SHA="5557dc5d3dbf3bb3e64f7aad4cfe535a6bffe4c2c13b81d527ef25dd6c438652"
READLINE_APK="readline-8.3.1-r0.apk"
READLINE_SHA="70d288a6c3d8daf19b10fb220120d2ebd6f154011c96ca5bc84923b658cb21f7"
NCURSESW_APK="libncursesw-6.5_p20251123-r0.apk"
NCURSESW_SHA="7fe332c8af8b97579e89df56466f83f4abda5040a18e1842c07d684320bbef4b"
TERMINFO_APK="ncurses-terminfo-base-6.5_p20251123-r0.apk"
TERMINFO_SHA="6952a6b39abaf7bbc498cb085f0f59bf23619b53b3f7328b08fe50c0198a2bd4"

# python3 + its library closure — the agent's sandboxed shell needs real
# toolchains, and on this backend the guest is the whole filesystem view
# (no host tree leaks in like the Linux namespace sandbox's).
PYTHON_APKS="
python3-3.12.16-r0.apk:a4ea335bd189fca31e002e63cb2b9a11679b302934d4c326aa0433948fb65af9
libssl3-3.5.9-r0.apk:cdb3762116994f767cd1da423fa8004bd36b2e3802e3a1343786a40f00a5030e
libcrypto3-3.5.9-r0.apk:3b0bd7aaac36d49216f47d025f303dafb6da8d05bd258f71900d3b6156d36012
expat-2.10.0-r0.apk:51f0f4bd0a3587b3c31516854d5ef9021b7cb8e73be868dfa0fba9faf15dd175
bzip2-1.0.8-r6.apk:55383f0984175ce10c93efdfa28a1123a79e899da407673d3b1fa9dea0779025
libffi-3.5.2-r0.apk:ebf430b246a6b1167350431e2af59a09f4edbc42dc3e03f3b9d74800ba5f9e7f
gdbm-1.26-r0.apk:d8981e56b4c16722424ef642313bb710e42cc7181f204e14856a1f21887adf17
xz-libs-5.8.4-r0.apk:55cec0880e1d06049147cd295a7c8a2909a668fc58a00c187741f3a16c25c55d
mpdecimal-4.0.1-r0.apk:65f85194314576a50e0d3755ed42726c0ce37c846d2f22f558ea81a5ceb8278f
libpanelw-6.5_p20251123-r0.apk:d2d6c6eaf1ef0894ae777adb36e063c9fe1f08eba8d318163073557d901cdcd3
sqlite-libs-3.53.4-r0.apk:badbc86e4586a716f98a1da9087a694a276a002e3c9f73d4a8efd14f3a9881e2
zlib-1.4-r0.apk:c9bc3c75104ffba5785277b38eb83bf90ea83539e3bb26c617864fb78dcb4462
ca-certificates-20261020-r0.apk:dff46a0de98dff0f3c865752da06ab4524ce40b67c260b4807dc7ed1b1611374"

fetch_verify() {
  # $1=url  $2=sha256  $3=outfile
  curl -fsSL "$1" -o "$3"
  got=$(shasum -a 256 "$3" | awk '{print $1}')
  if test "$got" != "$2"; then
    echo "seed: digest mismatch for $1" >&2
    echo "  want $2" >&2
    echo "  got  $got" >&2
    exit 1
  fi
}

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

fetch_verify "$ALPINE/$BUSYBOX_APK" "$BUSYBOX_SHA" "$WORK/busybox.apk"
fetch_verify "$ALPINE/$MUSL_APK" "$MUSL_SHA" "$WORK/musl.apk"
fetch_verify "$ALPINE/$BASH_APK" "$BASH_SHA" "$WORK/bash.apk"
fetch_verify "$ALPINE/$READLINE_APK" "$READLINE_SHA" "$WORK/readline.apk"
fetch_verify "$ALPINE/$NCURSESW_APK" "$NCURSESW_SHA" "$WORK/ncursesw.apk"
fetch_verify "$ALPINE/$TERMINFO_APK" "$TERMINFO_SHA" "$WORK/terminfo.apk"

mkdir -p "$WORK/bb" "$WORK/musl" "$WORK/bash" "$WORK/readline" "$WORK/ncursesw" "$WORK/terminfo"
tar -xzf "$WORK/busybox.apk" -C "$WORK/bb" 2>/dev/null
tar -xzf "$WORK/musl.apk" -C "$WORK/musl" 2>/dev/null
tar -xzf "$WORK/bash.apk" -C "$WORK/bash" 2>/dev/null
tar -xzf "$WORK/readline.apk" -C "$WORK/readline" 2>/dev/null
tar -xzf "$WORK/ncursesw.apk" -C "$WORK/ncursesw" 2>/dev/null
tar -xzf "$WORK/terminfo.apk" -C "$WORK/terminfo" 2>/dev/null
test -x "$WORK/bb/bin/busybox" || { echo "seed: apk lacks bin/busybox" >&2; exit 1; }
test -f "$WORK/musl/lib/ld-musl-aarch64.so.1" || { echo "seed: apk lacks musl loader" >&2; exit 1; }
test -x "$WORK/bash/bin/bash" || { echo "seed: apk lacks bin/bash" >&2; exit 1; }
test -f "$WORK/readline/usr/lib/libreadline.so.8" || { echo "seed: apk lacks libreadline.so.8" >&2; exit 1; }
test -f "$WORK/ncursesw/usr/lib/libncursesw.so.6" || { echo "seed: apk lacks libncursesw.so.6" >&2; exit 1; }

# Busybox in /bin (guest shell + tar for workspace upload) and in the seed
# the broker exposes to exec'd commands; musl loader in /lib — the binaries
# are dynamically linked against it.
install -d "$TREE/bin" "$TREE/seed/bin" "$TREE/seed/lib" "$TREE/lib"
install -m 755 "$WORK/bb/bin/busybox" "$TREE/bin/busybox"
install -m 755 "$WORK/bb/bin/busybox" "$TREE/seed/bin/busybox"
install -m 755 "$WORK/musl/lib/ld-musl-aarch64.so.1" "$TREE/lib/ld-musl-aarch64.so.1"
install -m 755 "$WORK/musl/lib/ld-musl-aarch64.so.1" "$TREE/seed/lib/ld-musl-aarch64.so.1"

# bash + its shared libs land in both roots: exec'd children run under the
# broker root (the sandbox confines via namespaces, not a pivot into the
# workspace), so /bin/bash and the libs must exist in $TREE; the seed copy
# covers any root that does pivot into a seeded workspace.
install -d "$TREE/seed/etc"
for root in "$TREE" "$TREE/seed"; do
  install -m 755 "$WORK/bash/bin/bash" "$root/bin/bash"
  install -m 755 "$WORK/readline/usr/lib/libreadline.so.8.3" "$root/lib/libreadline.so.8.3"
  ln -sf libreadline.so.8.3 "$root/lib/libreadline.so.8"
  install -m 755 "$WORK/ncursesw/usr/lib/libncursesw.so.6.5" "$root/lib/libncursesw.so.6.5"
  ln -sf libncursesw.so.6.5 "$root/lib/libncursesw.so.6"
done
for root in "$TREE" "$TREE/seed"; do
  install -d "$root/etc"
  install -m 644 "$WORK/readline/etc/inputrc" "$root/etc/inputrc"
  cp -R "$WORK/terminfo/etc/terminfo" "$root/etc/terminfo"
done

# python3 lands in the broker root only — children exec under that root, so
# /usr/bin/python3 + /usr/lib payload dirs resolve through the musl loader
# path (/lib:/usr/local/lib:/usr/lib). It deliberately stays out of the
# seed tree: the seed is copied per workspace and 27MB per copy is waste.
# apk payloads are root-relative trees; the signature/metadata dotfiles at
# the archive root are excluded.
for spec in $PYTHON_APKS; do
  apk=${spec%%:*}
  sha=${spec##*:}
  fetch_verify "$ALPINE/$apk" "$sha" "$WORK/$apk"
  tar -xzf "$WORK/$apk" -C "$TREE" \
    --exclude='.PKGINFO' --exclude='.SIGN.*' --exclude='.pre-*' \
    --exclude='.post-*' --exclude='.trigger' 2>/dev/null
done
test -x "$TREE/usr/bin/python3" || { echo "seed: python3 payload missing" >&2; exit 1; }

# The ca-certificates apk ships certs under usr/share/ca-certificates but
# the merged bundle + OpenSSL hash links are post-install work — do it
# here deterministically: bundle at the conventional paths, hash symlinks
# for dir-based lookup (python/openssl find CAs with no env needed).
install -d "$TREE/etc/ssl/certs"
cat "$TREE"/usr/share/ca-certificates/mozilla/*.crt > "$TREE/etc/ssl/certs/ca-certificates.crt"
ln -sf certs/ca-certificates.crt "$TREE/etc/ssl/cert.pem"
for crt in "$TREE"/usr/share/ca-certificates/mozilla/*.crt; do
  h=$(openssl x509 -hash -noout -in "$crt" 2>/dev/null) || continue
  i=0
  while test -e "$TREE/etc/ssl/certs/$h.$i"; do i=$((i+1)); done
  ln -sf "../../usr/share/ca-certificates/mozilla/$(basename "$crt")" "$TREE/etc/ssl/certs/$h.$i"
done
test -s "$TREE/etc/ssl/certs/ca-certificates.crt" || { echo "seed: CA bundle empty" >&2; exit 1; }

# Applet links: every applet the pinned busybox build provides gets a /bin
# symlink in both roots — the agent's sandboxed shell runs real guest-side
# commands, not a curated subset. The table is extracted from the binary's
# own embedded applet_names[] (a sorted run of NUL-separated short tokens)
# so the links can never drift from the staged artifact.
tr '\0' '\n' < "$WORK/bb/bin/busybox" | awk '
  # applet_names[] is the sorted NUL-separated table; it opens with the
  # "[" and "[[" applets. Anchor on that pair, then take the run.
  done { next }
  !inrun && $0 == "[" { pend = $0; next }
  !inrun && $0 == "[[" && pend == "[" { inrun = 1; buf = pend "\n" $0 "\n"; pend = ""; next }
  !inrun { pend = ""; next }
  inrun && /^[a-zA-Z0-9._-]+$/ { buf = buf $0 "\n"; next }
  inrun { printf "%s", buf; done = 1 }
' > "$WORK/applets.txt"
test -s "$WORK/applets.txt" || { echo "seed: applet table extraction failed" >&2; exit 1; }
while IFS= read -r app; do
  ln -sf busybox "$TREE/bin/$app"
  ln -sf busybox "$TREE/seed/bin/$app"
done < "$WORK/applets.txt"

# Kernel + modules: external pinned artifacts. vmlinuz-virt must be
# byte-identical to the git-tracked vmvz/image/Image — verify by sha256,
# not just presence, so a substituted kernel is a hard failure.
VMLINUZ_SHA256=624f12e57616ce2ac425eafb265a38f0fb037a371baf99ac75fe46c05167e1cf
test -f "$IMAGE_DIR/vmlinuz-virt" || { echo "seed: kernel $IMAGE_DIR/vmlinuz-virt missing" >&2; exit 1; }
actual=$(shasum -a 256 "$IMAGE_DIR/vmlinuz-virt" | awk '{print $1}')
test "$actual" = "$VMLINUZ_SHA256" || \
  { echo "seed: kernel digest mismatch: $actual != $VMLINUZ_SHA256" >&2; exit 1; }
for m in virtio_mmio vsock vmw_vsock_virtio_transport_common \
         vmw_vsock_virtio_transport overlay; do
  test -f "$TREE/modules/$m.ko.gz" || \
    echo "seed: warning: module $m.ko.gz absent (pinned kernel artifact)" >&2
done

echo "seed: staged busybox 1.37.0-r30 + musl 1.2.5-r24 (Alpine v3.23 aarch64)"
