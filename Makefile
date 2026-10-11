.DEFAULT_GOAL := build
.PHONY: build build-go build-c build-all test test-go test-c check check-go check-c conformance fmt vet style clean

# Keep the familiar Go default; named binaries let both implementations coexist.
build: build-go

build-go:
	$(MAKE) -C impl/go build
	@mkdir -p bin
	cp impl/go/bin/sting bin/sting-go
	cp impl/go/bin/sting bin/sting

build-c:
	$(MAKE) -C impl/c all
	@mkdir -p bin
	cp impl/c/bin/sting bin/sting-c

build-all: build-go build-c

test: test-go test-c

test-go:
	$(MAKE) -C impl/go test

test-c:
	$(MAKE) -C impl/c test

check: check-go check-c
	$(MAKE) conformance

check-go:
	$(MAKE) -C impl/go check

check-c: test-c

fmt vet style:
	$(MAKE) -C impl/go $@

# Both implementations execute the same committed contract vectors.
conformance: build-all
	cd impl/go && go test -count=1 ./classify ./types ./agent ./config ./cmd/sting ./env/alpine ./env/nix/... ./env/store ./cgroup
	$(MAKE) -C impl/c conformance
	python3 tools/check-parity.py

clean:
	$(MAKE) -C impl/go clean
	$(MAKE) -C impl/c clean
	rm -rf bin
