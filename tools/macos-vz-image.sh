#!/usr/bin/env bash
# macos-vz-image — build the production no-NIC guest image from source.
#
# Produces:
#   vmvz/image/initramfs-build/  the assembled initramfs tree (sources of
#     record: compiled vminit, sting-vmbroker, sting-sh, modules, certs,
#     daemon.args, seed)
#   vmvz/image/broker-initramfs.cpio.gz  the packed initramfs
#   vmvz/image/manifest.sha256           digests of every staged artifact
#
# The kernel (image/vmlinuz-virt) is an external pinned artifact — it cannot
# be built in-repo. The script validates its presence and records its digest;
# it never fabricates one.
#
# Usage: macos-vz-image.sh [--image-dir DIR] [--skip-build]
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
IMAGE_DIR="$REPO/vmvz/image"
TREE=
OUT=
SKIP_BUILD=0
while test $# -gt 0; do
  case "$1" in
    --image-dir) IMAGE_DIR=$2; shift 2 ;;
    --skip-build) SKIP_BUILD=1; shift ;;
    *) echo "usage: macos-vz-image.sh [--image-dir DIR] [--skip-build]" >&2; exit 2 ;;
  esac
done
TREE="$IMAGE_DIR/initramfs-build"
OUT="$IMAGE_DIR/broker-initramfs.cpio.gz"

test -d "$TREE" || { echo "image tree $TREE missing" >&2; exit 1; }

if test "$SKIP_BUILD" = 0; then
  # Guest daemons build for linux/arm64 with CGO off — the initramfs has no
  # libc beyond what busybox and the Go runtime carry.
  export GOOS=linux GOARCH=arm64 CGO_ENABLED=0
  (cd "$REPO/impl/go" &&
    go build -trimpath -o "$TREE/init" ./cmd/vminit &&
    go build -trimpath -o "$TREE/sbin/sting-vmbroker" ./cmd/vmbroker &&
    go build -trimpath -o "$TREE/var/sting/bin/sting-sh" ./cmd/stingsh)
fi

# Required tree contents — a missing daemon/component is a build failure,
# never a partial image.
for f in init sbin/sting-vmbroker var/sting/bin/sting-sh \
         etc/sting/daemon.args etc/sting/broker.crt etc/sting/broker.key \
         etc/sting/client.crt; do
  test -e "$TREE/$f" || { echo "image tree missing $f" >&2; exit 1; }
done
for m in virtio_mmio vsock vmw_vsock_virtio_transport_common \
         vmw_vsock_virtio_transport overlay; do
  test -f "$TREE/modules/$m.ko.gz" || \
    echo "warning: module $m.ko.gz absent — vminit will report it non-fatal" >&2
done

# Pack: deterministic member order, no metadata owner drift — the cpio is a
# transport, not a source of truth, so gzip -n keeps it byte-stable per tree.
tmp="$OUT.staging-$$"
trap 'rm -f "$tmp"' EXIT
(cd "$TREE" && find . -print0 | sort -z | cpio -0 -o -H newc 2>/dev/null | gzip -n) > "$tmp"
mv "$tmp" "$OUT"
trap - EXIT

# The Linux-boot kernel: external pinned artifact — verify presence and pin
# its digest into the manifest, never synthesize or accept a missing one.
# vmlinuz-virt is a zboot/EFI-stub PE32 image: VZLinuxBootLoader requires the
# decompressed arm64 Image, so stage vmlinux.raw next to it.
KERNEL="$IMAGE_DIR/vmlinuz-virt"
RAW="$IMAGE_DIR/vmlinux.raw"
test -f "$KERNEL" || { echo "kernel $KERNEL missing (external pinned artifact)" >&2; exit 1; }
python3 - "$KERNEL" "$RAW" <<'PY'
import sys, zlib
data = open(sys.argv[1], 'rb').read()
pos = data.find(b'\x1f\x8b\x08')
if pos < 0:
    # Already a raw Image (ARMd magic at 0x38).
    if data[0x38:0x3c] != b'ARMd':
        sys.exit('kernel %s: no gzip payload and no ARMd magic' % sys.argv[1])
    open(sys.argv[2], 'wb').write(data)
else:
    out = zlib.decompressobj(31).decompress(data[pos:], 64*1024*1024)
    if out[0x38:0x3c] != b'ARMd':
        sys.exit('kernel %s: decompressed payload lacks ARMd magic' % sys.argv[1])
    open(sys.argv[2], 'wb').write(out)
PY

{
  (cd "$IMAGE_DIR" && shasum -a 256 \
     broker-initramfs.cpio.gz vmlinuz-virt vmlinux.raw \
     initramfs-build/etc/sting/daemon.args \
     initramfs-build/sbin/sting-vmbroker \
     initramfs-build/var/sting/bin/sting-sh \
     initramfs-build/init)
} > "$IMAGE_DIR/manifest.sha256"
echo "image: $OUT"
echo "manifest: $IMAGE_DIR/manifest.sha256"
