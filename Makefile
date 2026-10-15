.DEFAULT_GOAL := build
.PHONY: build build-go build-c build-all auth-helper install test test-go test-c test-auth check check-go check-c conformance fmt vet style clean

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DESTDIR ?=
AUTH_PACKAGE := bin/sting-auth bin/pi_natives.linux-x64-baseline.node bin/sting-auth.provenance.json
AUTH_SOURCES := $(wildcard authengine/*.ts authengine/*.json authengine/*.sh authengine/vendor/*.tar.gz) authengine/bun.lock

# One producer owns the complete shared package, even under parallel builds.
auth-helper: $(AUTH_PACKAGE)

$(AUTH_PACKAGE) &: $(AUTH_SOURCES)
	./authengine/build.sh --output "$(CURDIR)/bin/sting-auth"

# Keep the familiar Go default; named binaries let both implementations coexist.
build: build-go

build-go: auth-helper
	$(MAKE) -C impl/go build-native
	@mkdir -p bin
	cp impl/go/bin/sting bin/sting-go
	cp impl/go/bin/sting bin/sting

build-c: auth-helper
	$(MAKE) -C impl/c build-native
	@mkdir -p bin
	cp impl/c/bin/sting bin/sting-c

build-all: build-go build-c

install: build-all
	install -d "$(DESTDIR)$(BINDIR)"
	install -m 755 bin/sting bin/sting-go bin/sting-c bin/sting-auth "$(DESTDIR)$(BINDIR)/"
	install -m 644 bin/pi_natives.linux-x64-baseline.node bin/sting-auth.provenance.json "$(DESTDIR)$(BINDIR)/"

test: test-go test-c test-auth

test-go: auth-helper
	$(MAKE) -C impl/go test

test-c: auth-helper
	$(MAKE) -C impl/c test

test-auth: auth-helper
	bun authengine/proof.ts bin/sting-auth

check: check-go check-c test-auth
	$(MAKE) conformance

check-go: auth-helper
	$(MAKE) -C impl/go check

check-c: test-c

fmt vet style:
	$(MAKE) -C impl/go $@

# Both implementations execute the same committed contract vectors.
conformance: build-all
	cd impl/go && STING_AUTH_HELPER="$(CURDIR)/bin/sting-auth" go test -count=1 ./classify ./types ./agent ./config ./cmd/sting ./env/alpine ./env/nix/... ./env/store ./cgroup
	$(MAKE) -C impl/c conformance
	python3 tools/check-parity.py

clean:
	$(MAKE) -C impl/go clean
	$(MAKE) -C impl/c clean
	rm -rf bin
