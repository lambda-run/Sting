#!/usr/bin/env bash
# macos-vz-seed — stage the pinned external artifacts the production
# initramfs tree needs: busybox + musl loader (the guest's only userspace
# besides the Go daemons) and the virtio kernel modules.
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

mkdir -p "$WORK/bb" "$WORK/musl"
tar -xzf "$WORK/busybox.apk" -C "$WORK/bb" 2>/dev/null
tar -xzf "$WORK/musl.apk" -C "$WORK/musl" 2>/dev/null
test -x "$WORK/bb/bin/busybox" || { echo "seed: apk lacks bin/busybox" >&2; exit 1; }
test -f "$WORK/musl/lib/ld-musl-aarch64.so.1" || { echo "seed: apk lacks musl loader" >&2; exit 1; }

# Busybox in /bin (guest shell + tar for workspace upload) and in the seed
# the broker exposes to exec'd commands; musl loader in /lib — the binaries
# are dynamically linked against it.
install -d "$TREE/bin" "$TREE/seed/bin" "$TREE/seed/lib" "$TREE/lib"
install -m 755 "$WORK/bb/bin/busybox" "$TREE/bin/busybox"
install -m 755 "$WORK/bb/bin/busybox" "$TREE/seed/bin/busybox"
install -m 755 "$WORK/musl/lib/ld-musl-aarch64.so.1" "$TREE/lib/ld-musl-aarch64.so.1"
install -m 755 "$WORK/musl/lib/ld-musl-aarch64.so.1" "$TREE/seed/lib/ld-musl-aarch64.so.1"

# Applet links the broker/upload path invokes by name.
for app in cat echo env ls mkdir sh tar; do
  ln -sf busybox "$TREE/bin/$app"
done
for app in cat echo sh tar; do
  ln -sf busybox "$TREE/seed/bin/$app"
done

# Kernel + modules: external pinned artifacts — presence-check only.
test -f "$IMAGE_DIR/vmlinuz-virt" || { echo "seed: kernel $IMAGE_DIR/vmlinuz-virt missing" >&2; exit 1; }
for m in virtio_mmio vsock vmw_vsock_virtio_transport_common \
         vmw_vsock_virtio_transport overlay; do
  test -f "$TREE/modules/$m.ko.gz" || \
    echo "seed: warning: module $m.ko.gz absent (pinned kernel artifact)" >&2
done

echo "seed: staged busybox 1.37.0-r30 + musl 1.2.5-r24 (Alpine v3.23 aarch64)"
