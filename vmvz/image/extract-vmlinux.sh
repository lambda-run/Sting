#!/bin/sh
# extract-vmlinux — pull the decompressed kernel Image from a vmlinuz/bzImage/PE32 EFI-stub.
pos=$(LC_ALL=C grep -abo $'\x1f\x8b\x08' "$1" | head -1 | cut -d: -f1)
if [ -n "$pos" ]; then
  dd if="$1" bs=1 skip=$((pos)) 2>/dev/null | zcat -q 2>/dev/null | head -c 33554432 > "$2"
fi
# fallback: raw uncompressed Image (no gzip magic)
if [ ! -s "$2" ]; then cp "$1" "$2"; fi
