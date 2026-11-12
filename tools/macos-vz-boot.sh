#!/usr/bin/env bash
# macos-vz-boot — production no-NIC VZ guest bootstrap.
#
# Provisions ~/.local/share/sting/vmvz/ (TLS identities + deployment.json),
# repacks the initramfs daemon.args with this deployment's binding digests,
# then launches vmvz/vzlaunch with the pinned kernel + initramfs. The guest
# has NO virtual NIC; the only host↔guest transport is the vsock that
# vzlaunch bridges to the published unix socket.
#
# Usage:
#   macos-vz-boot.sh                       provision (idempotent) + launch in
#                                          the foreground on $ROOT/vz.sock
#   macos-vz-boot.sh --launchd             provision + install/start a
#                                          LaunchAgent instead
#   macos-vz-boot.sh --provision-only      write deployment + image only
#   macos-vz-boot.sh --regen               rotate digests+certs (new binding)
#
# Flags: --sock PATH --cpus N --memory MiB --port N --allowed MASK
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
VZ="$REPO/vmvz/vzlaunch"
IMAGE_DIR="$REPO/vmvz/image"
ROOT="${HOME:?}/.local/share/sting/vmvz"
TLS="$ROOT/tls"
SOCK="$ROOT/vz.sock"
CPUS=4 MEMMIB=4096 PORT=1024 ALLOWED=255
MODE=run REGEN=0
while test $# -gt 0; do
  case "$1" in
    --launchd) MODE=launchd; shift ;;
    --provision-only) MODE=provision; shift ;;
    --regen) REGEN=1; shift ;;
    --sock) SOCK=$2; shift 2 ;;
    --cpus) CPUS=$2; shift 2 ;;
    --memory) MEMMIB=$2; shift 2 ;;
    --port) PORT=$2; shift 2 ;;
    --allowed) ALLOWED=$2; shift 2 ;;
    *) echo "unknown flag: $1" >&2; exit 2 ;;
  esac
done

test -x "$VZ" || { echo "vzlaunch binary missing: $VZ (build vmvz/vzlaunch.swift)" >&2; exit 1; }
test -f "$IMAGE_DIR/vmlinux.raw" || { echo "kernel missing: $IMAGE_DIR/vmlinux.raw (run macos-vz-image.sh)" >&2; exit 1; }
mkdir -p "$TLS" "$ROOT"
chmod 700 "$ROOT" "$TLS"

# ---- TLS identities ----------------------------------------------------
# Peers authenticate by certificate pinning, not a CA: the broker pins
# --peer-cert client.crt; the client pins the broker.crt it reads from tls/.
# Self-signed leaves with the wire names satisfy vmtls's name check.
gen_selfsigned() {
  # $1=name  $2=stem under $TLS
  local cn=$1 stem=$2
  openssl req -x509 -newkey rsa:2048 -nodes -days 3650 \
    -keyout "$stem.key" -out "$stem.crt" -subj "/CN=$cn" \
    -addext "subjectAltName=DNS:$cn" 2>/dev/null
  chmod 600 "$stem.key"; chmod 644 "$stem.crt"
}
if test "$REGEN" = 1 || test ! -f "$TLS/broker.crt" || test ! -f "$TLS/broker.key" ||
    test ! -f "$TLS/client.crt" || test ! -f "$TLS/client.key"; then
  gen_selfsigned broker.sting.invalid "$TLS/broker"
  gen_selfsigned frontend.sting.invalid "$TLS/client"
fi

# ---- binding digests ---------------------------------------------------
# 16-byte session/incarnation/target, 32-byte project/environment/baseline —
# deployment.json is the single authority for both peers.
hex() { openssl rand -hex "$1"; }
if test "$REGEN" = 1 || test ! -f "$ROOT/deployment.json"; then
  SESSION=$(hex 16); INCARNATION=$(hex 16); TARGET=$(hex 16)
  PROJECT=$(hex 32); ENVIRONMENT=$(hex 32); BASELINE=$(hex 32)
  umask 077
  cat > "$ROOT/deployment.json" <<EOF
{
  "sock": "$SOCK",
  "binding": { "session": "$SESSION", "incarnation": "$INCARNATION" },
  "target": "$TARGET",
  "project": "$PROJECT",
  "environment": "$ENVIRONMENT",
  "baseline": "$BASELINE"
}
EOF
else
  SESSION=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["binding"]["session"])' "$ROOT/deployment.json")
  INCARNATION=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["binding"]["incarnation"])' "$ROOT/deployment.json")
  TARGET=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["target"])' "$ROOT/deployment.json")
  PROJECT=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["project"])' "$ROOT/deployment.json")
  ENVIRONMENT=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["environment"])' "$ROOT/deployment.json")
  BASELINE=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["baseline"])' "$ROOT/deployment.json")
  # The socket path lives in the deployment document — keep it in sync
  # with this invocation's --sock so the client and the bridge agree.
  python3 - "$ROOT/deployment.json" "$SOCK" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
d["sock"] = sys.argv[2]
json.dump(d, open(sys.argv[1], "w"), indent=2)
PY
fi

# ---- daemon args + guest certs ------------------------------------------
# The guest daemon pins its certs and binding from /etc/sting — bake this
# deployment's digests into daemon.args, then repack the initramfs.
TREE="$IMAGE_DIR/initramfs-build"
install -m 644 "$TLS/broker.crt" "$TLS/broker.key" "$TREE/etc/sting/"
install -m 644 "$TLS/client.crt" "$TREE/etc/sting/client.crt"
cat > "$TREE/etc/sting/daemon.args" <<EOF
--cert /etc/sting/broker.crt
--key /etc/sting/broker.key
--peer-cert /etc/sting/client.crt
--peer-name frontend.sting.invalid
--port $PORT
--workspace /var/sting/ws
--seed /seed
--session $SESSION
--incarnation $INCARNATION
--target $TARGET
--project $PROJECT
--environment $ENVIRONMENT
--baseline $BASELINE
--allowed $ALLOWED
--vsock-forward 40002
--memory 1073741824
--pids 64
--lease-ttl 3600
EOF
"$REPO/tools/macos-vz-image.sh" --image-dir "$IMAGE_DIR" --skip-build

INITRD="$IMAGE_DIR/broker-initramfs.cpio.gz"
test -f "$INITRD" || { echo "initramfs build failed" >&2; exit 1; }

if test "$MODE" = provision; then
  echo "provisioned: $ROOT (sock $SOCK, vsock port $PORT)"
  exit 0
fi

VZARGS=(--kernel "$IMAGE_DIR/vmlinux.raw" --initramfs "$INITRD"
        --cpus "$CPUS" --memory "$MEMMIB"
        --vsock-port "$PORT" --vsock-unix "$SOCK")

if test "$MODE" = launchd; then
  PLIST="$HOME/Library/LaunchAgents/ai.sting.vzlaunch.plist"
  LOG="$ROOT/vzlaunch.log"
  mkdir -p "$HOME/Library/LaunchAgents"
  {
    printf '<?xml version="1.0" encoding="UTF-8"?>\n'
    printf '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n'
    printf '<plist version="1.0"><dict>\n'
    printf '\t<key>Label</key><string>ai.sting.vzlaunch</string>\n'
    printf '\t<key>ProgramArguments</key><array>\n'
    printf '\t\t<string>%s</string>\n' "$VZ"
    for a in "${VZARGS[@]}"; do printf '\t\t<string>%s</string>\n' "$a"; done
    printf '\t</array>\n'
    printf '\t<key>RunAtLoad</key><true/>\n'
    printf '\t<key>KeepAlive</key><true/>\n'
    printf '\t<key>StandardOutPath</key><string>%s</string>\n' "$LOG"
    printf '\t<key>StandardErrorPath</key><string>%s</string>\n' "$LOG"
    printf '</dict></plist>\n'
  } > "$PLIST"
  # launchd appends forever; keep three rotated generations on each reload.
  i=2; while test "$i" -ge 0; do
    test -f "$LOG.$i" && mv "$LOG.$i" "$LOG.$((i + 1))"
    i=$((i - 1))
  done
  test -f "$LOG" && mv "$LOG" "$LOG.0"
  rm -f "$LOG.3"
  launchctl unload "$PLIST" 2>/dev/null || true
  launchctl load -w "$PLIST"
  echo "launchd: $PLIST loaded (sock $SOCK, log $LOG)"
  exit 0
fi

echo "vzlaunch: ${VZARGS[*]/#/$'\n' }" >&2
exec "$VZ" "${VZARGS[@]}"
