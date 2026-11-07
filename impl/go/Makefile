GO ?= go
GOFMT ?= gofmt
include ../../authengine/platform.mk
VERSION ?= $(shell git describe --always --dirty 2>/dev/null || echo dev)
LDFLAGS := -s -w -X main.Version=$(VERSION)
PKGS := $(shell $(GO) list ./... )

PREFIX ?= /usr/local

.PHONY: all build build-native auth-helper install test check fmt vet style clean

all: build

build: build-native auth-helper

build-native:
	CGO_ENABLED=0 $(GO) build -trimpath -ldflags '$(LDFLAGS)' -o bin/sting ./cmd/sting

auth-helper:
	$(MAKE) -C ../.. auth-helper
	install -d bin
	install -m 755 ../../bin/sting-auth bin/sting-auth
	install -m 644 ../../bin/$(AUTH_NATIVE_FILENAME) ../../bin/sting-auth.provenance.json bin/

install: build
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 755 bin/sting bin/sting-auth "$(DESTDIR)$(PREFIX)/bin/"
	install -m 644 bin/$(AUTH_NATIVE_FILENAME) bin/sting-auth.provenance.json "$(DESTDIR)$(PREFIX)/bin/"

test: auth-helper
	STING_AUTH_HELPER="$(CURDIR)/bin/sting-auth" $(GO) test -count=1 $(PKGS)

# check = everything CI runs: formatting, vet, the no-inline-if rule, tests.
check: fmt vet style test

fmt:
	@set -e; out=$$($(GOFMT) -l $$(find . -name '*.go' -not -path './bin/*')); if [ -n "$$out" ]; then echo "gofmt needed:"; echo "$$out"; exit 1; fi

vet:
	$(GO) vet $(PKGS)

style:
	$(GO) run ./tools/noinlineerr .

clean:
	rm -rf bin
