GO ?= go
VERSION ?= $(shell git describe --always --dirty 2>/dev/null || echo dev)
LDFLAGS := -s -w -X main.Version=$(VERSION)
PKGS := $(shell $(GO) list ./... )

.PHONY: build test check fmt vet style clean

build:
	CGO_ENABLED=0 $(GO) build -trimpath -ldflags '$(LDFLAGS)' -o bin/sting ./cmd/sting

test:
	$(GO) test -count=1 $(PKGS)

# check = everything CI runs: formatting, vet, the no-inline-if rule, tests.
check: fmt vet style test

fmt:
	@out=$$(gofmt -l $$(find . -name '*.go' -not -path './reference/*' -not -path './bin/*')); if [ -n "$$out" ]; then echo "gofmt needed:"; echo "$$out"; exit 1; fi

vet:
	$(GO) vet $(PKGS)

style:
	$(GO) run ./tools/noinlineerr .

clean:
	rm -rf bin
