# syntax=docker/dockerfile:1.7
FROM golang:1.26.2-bookworm@sha256:47ce5636e9936b2c5cbf708925578ef386b4f8872aec74a67bd13a627d242b19 AS go-build
WORKDIR /src/impl/go
COPY go/ ./
COPY spec/ /src/spec/
RUN CGO_ENABLED=0 GOOS=linux GOARCH=amd64 GOAMD64=v1 go build -trimpath -buildvcs=false -ldflags='-s -w -X main.Version=browser-linux' -o /sting-go ./cmd/sting
FROM debian:bookworm-20251020-slim@sha256:78d2f66e0fec9e5a39fb2c72ea5e052b548df75602b5215ed01a17171529f706 AS c-build
RUN apt-get update && apt-get install -y --no-install-recommends build-essential ca-certificates libssl-dev && rm -rf /var/lib/apt/lists/*
WORKDIR /src/impl/c
COPY c/ ./
COPY spec/ /src/spec/
RUN CFLAGS=-O2 make -j4 bin/sting CC=gcc VERSION=browser-linux && cp bin/sting /sting-c
FROM debian:bookworm-20251020-slim@sha256:78d2f66e0fec9e5a39fb2c72ea5e052b548df75602b5215ed01a17171529f706 AS curl-build
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates python3 dpkg-dev build-essential
WORKDIR /build
COPY runtime.lock.json runtime-curl-build.py ./
RUN python3 /build/runtime-curl-build.py
FROM debian:bookworm-20251020-slim@sha256:78d2f66e0fec9e5a39fb2c72ea5e052b548df75602b5215ed01a17171529f706 AS runtime
COPY --from=curl-build /build/output/ /tmp/sting-curl/
RUN apt-get update && apt-get install -y --no-install-recommends bash coreutils build-essential git ca-certificates util-linux procps iproute2 iputils-ping socat python3 file jq libsqlite3-0 libssl3 zlib1g systemd-sysv dbus-user-session /tmp/sting-curl/curl_*.deb /tmp/sting-curl/libcurl4_*.deb \
 && mkdir -p /usr/local/lib/sting-browser/curl-build \
 && cp -a /tmp/sting-curl/provenance/. /usr/local/lib/sting-browser/curl-build/ \
 && rm -rf /tmp/sting-curl /var/lib/apt/lists/*
COPY guest/ /usr/local/lib/sting-browser/
RUN chmod 755 /usr/local/lib/sting-browser/boot /usr/local/lib/sting-browser/smoke /usr/local/lib/sting-browser/save && ln -s sting-go /usr/local/bin/sting && ln -s /usr/local/lib/sting-browser/smoke /usr/local/bin/sting-browser-smoke && ln -s /usr/local/lib/sting-browser/save /usr/local/bin/sting-browser-save && mkdir -p /workspace /vmstate /etc/systemd/system/multi-user.target.wants /etc/xdg/sting && cp /usr/local/lib/sting-browser/sting-console.service /etc/systemd/system/ && ln -s ../sting-console.service /etc/systemd/system/multi-user.target.wants/sting-console.service && printf '[sandbox]\nroot = "host"\n' > /etc/xdg/sting/config.toml && systemctl mask getty@tty1.service console-getty.service
RUN mkdir -p /etc/systemd/system/modprobe@.service.d /etc/systemd/system/systemd-modules-load.service.d \
 && printf '[Unit]\nConditionPathExists=/proc/modules\n' > /etc/systemd/system/modprobe@.service.d/kernel.conf \
 && cp /etc/systemd/system/modprobe@.service.d/kernel.conf /etc/systemd/system/systemd-modules-load.service.d/kernel.conf \
 && systemctl disable e2scrub_all.timer e2scrub_reap.service
RUN dpkg-query -W -f='${Package}\t${Version}\n' > /usr/local/lib/sting-browser/packages.tsv
ENV TERM=xterm-256color LANG=C.UTF-8 HOME=/root container=sting-browser
WORKDIR /workspace
ENTRYPOINT ["/sbin/init"]
FROM runtime AS guest
COPY --from=go-build /sting-go /usr/local/bin/sting-go
COPY --from=c-build /sting-c /usr/local/bin/sting-c
