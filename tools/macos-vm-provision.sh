#!/usr/bin/env bash
# Runs only inside the disposable, owned Linux development VM.
set -euo pipefail

validate_toolchain() {
  local kind=$1 root=$2 formatted
  case "$kind" in
    go)
      test -x "$root/bin/go" && test -x "$root/bin/gofmt" &&
        test -x "$root/pkg/tool/linux_arm64/compile" &&
        test -f "$root/src/runtime/runtime.go" &&
        test -f "$root/pkg/include/textflag.h" &&
        test "$("$root/bin/go" version)" = 'go version go1.26.0 linux/arm64' &&
        formatted=$(printf 'package main\n' | "$root/bin/gofmt" -l) && test -z "$formatted"
      ;;
    bun)
      test -x "$root/bun-linux-aarch64/bun" &&
        test "$("$root/bun-linux-aarch64/bun" --version)" = 1.4.0
      ;;
    *) echo "Unknown toolchain: $kind" >&2; return 1 ;;
  esac
}

# Only called with pinned, trusted toolchain archives, never project uploads.
# A subshell scopes cleanup to this install; a failed extraction/validation
# cannot publish a partially installed tree or alter an existing installation.
install_toolchain() (
  set -euo pipefail
  local kind=$1 root=$2 url=$3 digest=$4 parent work previous
  parent=$(dirname "$root")
  mkdir -p "$parent"
  # Reprovisioning and interrupted recovery must not race another installer.
  exec 9>"$parent/.install.lock"
  flock -x 9
  if test -f "$root/.sting-install-complete" &&
      test "$(cat "$root/.sting-install-complete")" = "$kind $digest" &&
      validate_toolchain "$kind" "$root"; then
    return 0
  fi
  work=$(mktemp -d "$parent/.install-XXXXXXXX")
  trap 'rm -rf -- "$work"' EXIT
  trap 'exit 143' TERM HUP
  trap 'exit 130' INT
  curl --fail --location --retry 3 --output "$work/archive" "$url"
  printf '%s  %s\n' "$digest" "$work/archive" | sha256sum --check -
  mkdir "$work/root"
  case "$kind" in
    go) tar -xzf "$work/archive" -C "$work/root" --strip-components=1 ;;
    bun) unzip -q "$work/archive" -d "$work/root" ;;
    *) echo "Unknown toolchain: $kind" >&2; exit 1 ;;
  esac
  validate_toolchain "$kind" "$work/root"
  printf '%s %s\n' "$kind" "$digest" > "$work/root/.sting-install-complete"
  chmod 0755 "$work/root"
  if test -e "$root" || test -L "$root"; then
    # Preserve pre-marker/invalid trees for diagnosis, never merge new files
    # into them or erase potentially unrelated contents.
    previous=$(mktemp -d "$parent/.previous-XXXXXXXX")
    mv -- "$root" "$previous/tree"
    echo "Preserved prior toolchain at $previous/tree" >&2
  fi
  mv -- "$work/root" "$root"
)

provision() {
  export DEBIAN_FRONTEND=noninteractive
  apt-get -o Acquire::Retries=3 update
  apt-get -o DPkg::Lock::Timeout=120 -o Acquire::Retries=3 install -y \
    build-essential libssl-dev busybox-static git python3 curl unzip ca-certificates

  # Guest policy only; never change macOS host security settings.
  if sysctl kernel.apparmor_restrict_unprivileged_userns >/dev/null 2>&1; then
    printf '%s\n' 'kernel.apparmor_restrict_unprivileged_userns=0' > /etc/sysctl.d/90-sting-dev-userns.conf
    sysctl -p /etc/sysctl.d/90-sting-dev-userns.conf
  fi

  local go_root=/opt/sting-toolchains/go1.26.0 bun_root=/opt/sting-toolchains/bun-1.4.0
  install_toolchain go "$go_root" https://go.dev/dl/go1.26.0.linux-arm64.tar.gz \
    bd03b743eb6eb4193ea3c3fd3956546bf0e3ca5b7076c8226334afe6b75704cd
  install_toolchain bun "$bun_root" https://github.com/oven-sh/bun/releases/download/bun-v1.4.0/bun-linux-aarch64.zip \
    4b1a332ee861983eb93bcfe6f770fff94e3e31b2c388bdaea3c8ed35e58eed0e

  # Never replace an unrelated guest tool on reprovisioning.
  local pair name target link
  for pair in "go:$go_root/bin/go" "gofmt:$go_root/bin/gofmt" "bun:$bun_root/bun-linux-aarch64/bun"; do
    name=${pair%%:*}
    target=${pair#*:}
    link=/usr/local/bin/$name
    if test -e "$link" || test -L "$link"; then
      test "$(readlink "$link")" = "$target" || { echo "Refusing to replace $link" >&2; return 1; }
    else
      ln -s "$target" "$link"
    fi
  done
  /usr/local/bin/go version
  /usr/local/bin/bun --version
}

if [[ ${BASH_SOURCE[0]} == "$0" ]]; then
  provision
fi
