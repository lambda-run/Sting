.DEFAULT_GOAL := build
.PHONY: build build-go build-c build-all auth-helper install test test-go test-c test-c-file-errors test-auth test-vmtls-interop test-vmtls-interop-sanitize test-vmtls-interop-thread check check-go check-c conformance fmt vet style clean

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DESTDIR ?=
include authengine/platform.mk
AUTH_PACKAGE := bin/sting-auth bin/$(AUTH_NATIVE_FILENAME) bin/sting-auth.provenance.json
AUTH_SOURCES := $(wildcard authengine/*.ts authengine/*.json authengine/*.sh authengine/*.mk authengine/vendor/*.tar.gz) authengine/bun.lock

# One producer owns the complete shared package, even under parallel builds.
# A single phony target also repairs missing package members without grouped
# targets (unsupported by Apple's GNU Make 3.81). Check every output's freshness.
auth-helper: $(AUTH_SOURCES)
	@set -e; rebuild=false; \
	for output in $(AUTH_PACKAGE); do \
		if [ ! -f "$$output" ]; then rebuild=true; break; fi; \
		for source in $(AUTH_SOURCES); do \
			if [ "$$source" -nt "$$output" ]; then rebuild=true; break; fi; \
		done; \
	done; \
	if [ "$$rebuild" = true ]; then \
		./authengine/build.sh --output "$(CURDIR)/bin/sting-auth"; \
	fi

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
	install -m 644 bin/$(AUTH_NATIVE_FILENAME) bin/sting-auth.provenance.json "$(DESTDIR)$(BINDIR)/"

test: test-go test-c test-auth test-vmtls-interop

test-go: auth-helper
	$(MAKE) -C impl/go test

test-c: auth-helper test-c-file-errors
	$(MAKE) -C impl/c test
	python3 tools/test-c-cli-signals.py

# Fault-injected verbatim reader bodies run natively without Linux-only headers.
test-c-file-errors:
	python3 tools/test-c-file-errors.py

test-auth: auth-helper
	bun test authengine/platform.test.ts authengine/package-proof.test.ts
	bun authengine/proof.ts bin/sting-auth

# Private socketpair fixtures only: no broker listener, VM, host credentials or
# paid provider calls. Go-only tests explicitly skip this opt-in C integration.
test-vmtls-interop:
	$(MAKE) -C impl/c build/platform-tests/vmtls_peer build/platform-tests/vmtls_receive_faults build/platform-tests/vmtls_exchange_faults build/platform-tests/vmtls_respond_faults build/platform-tests/vmtls_ready2_faults build/platform-tests/vmtls_receive2_faults build/platform-tests/vmtls_admission2_faults build/platform-tests/vmtls_data2_faults
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer" STING_VMTLS_TEST_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_receive_faults" STING_VMTLS_TEST_EXCHANGE_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_exchange_faults" STING_VMTLS_TEST_RESPOND_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_respond_faults" go test -race -count=1 -timeout=180s -run TLSInterop -skip '^(TestTLSInteropReady2|TestTLSInteropReceive2|TestTLSInteropAdmission2|TestTLSInteropData2)' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer" STING_VMTLS_TEST_READY2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_ready2_faults" go test -race -count=1 -timeout=90s -run '^TestTLSInteropReady2' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer" STING_VMTLS_TEST_RECEIVE2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_receive2_faults" go test -race -count=1 -timeout=30s -run '^(TestTLSInteropReceive2|TestRequestReceiver2)' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer" STING_VMTLS_TEST_ADMISSION2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_admission2_faults" go test -race -count=1 -timeout=30s -run '^(TestTLSInteropAdmission2|TestAdmissionExchange2)' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer" STING_VMTLS_TEST_DATA2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_data2_faults" go test -race -count=1 -timeout=60s -run '^(TestTLSInteropData2|TestChannelData2)' ./internal/vmwire
	@set -e; for i in 0 1 2 3; do \
		cd "$(CURDIR)/impl/go" && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer" STING_RECEIVE2_CORPUS_SHARD=4 STING_RECEIVE2_CORPUS_INDEX="$$i" go test -race -count=1 -timeout=90s -run '^TestReceive2OwningCorpus$$' ./internal/vmwire; \
	done

test-vmtls-interop-sanitize:
	$(MAKE) -C impl/c build/platform-tests/vmtls_peer_san build/platform-tests/vmtls_receive_faults_san build/platform-tests/vmtls_exchange_faults_san build/platform-tests/vmtls_respond_faults_san build/platform-tests/vmtls_ready2_faults_san build/platform-tests/vmtls_receive2_faults_san build/platform-tests/vmtls_admission2_faults_san build/platform-tests/vmtls_data2_faults_san
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_san" STING_VMTLS_TEST_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_receive_faults_san" STING_VMTLS_TEST_EXCHANGE_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_exchange_faults_san" STING_VMTLS_TEST_RESPOND_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_respond_faults_san" go test -race -count=1 -timeout=180s -run TLSInterop -skip '^(TestTLSInteropReady2|TestTLSInteropReceive2|TestTLSInteropAdmission2|TestTLSInteropData2)' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_san" STING_VMTLS_TEST_READY2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_ready2_faults_san" go test -race -count=1 -timeout=90s -run '^TestTLSInteropReady2' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_san" STING_VMTLS_TEST_RECEIVE2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_receive2_faults_san" go test -race -count=1 -timeout=30s -run '^(TestTLSInteropReceive2|TestRequestReceiver2)' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_san" STING_VMTLS_TEST_ADMISSION2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_admission2_faults_san" go test -race -count=1 -timeout=30s -run '^(TestTLSInteropAdmission2|TestAdmissionExchange2)' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_san" STING_VMTLS_TEST_DATA2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_data2_faults_san" go test -race -count=1 -timeout=60s -run '^(TestTLSInteropData2|TestChannelData2)' ./internal/vmwire
	@set -e; for i in 0 1 2 3; do \
		cd "$(CURDIR)/impl/go" && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_san" STING_RECEIVE2_CORPUS_SHARD=4 STING_RECEIVE2_CORPUS_INDEX="$$i" go test -race -count=1 -timeout=90s -run '^TestReceive2OwningCorpus$$' ./internal/vmwire; \
	done

test-vmtls-interop-thread:
	$(MAKE) -C impl/c build/platform-tests/vmtls_peer_thread build/platform-tests/vmtls_ready2_faults_thread build/platform-tests/vmtls_receive2_faults_thread build/platform-tests/vmtls_admission2_faults_thread build/platform-tests/vmtls_data2_faults_thread
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_thread" go test -race -count=1 -timeout=30s -run 'TLSInteropCPreauthClosureAndDeadline/concurrent-init' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_thread" go test -race -count=1 -timeout=150s -run 'TestTLSInterop(COwningRequestReceiver|CControlExchange|CControlServer|CRespondWrongRole|ControlExchange|ExplicitV2|V2)' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_thread" go test -race -count=1 -timeout=90s -run '^TestTLSInteropReady2' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_READY2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_ready2_faults_thread" go test -race -count=1 -timeout=90s -run '^TestTLSInteropReady2(FinalConfirmation|FinalExpiry|Faults)$$' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_thread" STING_VMTLS_TEST_RECEIVE2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_receive2_faults_thread" go test -race -count=1 -timeout=30s -run '^(TestTLSInteropReceive2|TestRequestReceiver2)' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_thread" STING_VMTLS_TEST_ADMISSION2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_admission2_faults_thread" go test -race -count=1 -timeout=30s -run '^(TestTLSInteropAdmission2|TestAdmissionExchange2)' ./internal/vmwire
	cd impl/go && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_thread" STING_VMTLS_TEST_DATA2_FAULT_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_data2_faults_thread" go test -race -count=1 -timeout=60s -run '^(TestTLSInteropData2|TestChannelData2)' ./internal/vmwire
	@set -e; for i in $$(seq 0 15); do \
		cd "$(CURDIR)/impl/go" && STING_VMTLS_TEST_PEER="$(CURDIR)/impl/c/build/platform-tests/vmtls_peer_thread" STING_RECEIVE2_CORPUS_SHARD=16 STING_RECEIVE2_CORPUS_INDEX="$$i" go test -race -count=1 -timeout=75s -run '^TestReceive2OwningCorpus$$' ./internal/vmwire; \
	done

check: check-go check-c test-auth
	$(MAKE) conformance

check-go: auth-helper
	$(MAKE) -C impl/go check

check-c: test-c

fmt vet style:
	$(MAKE) -C impl/go $@

# Both implementations execute the same committed contract vectors.
conformance: build-all test-vmtls-interop test-c-file-errors
	cd impl/go && STING_AUTH_HELPER="$(CURDIR)/bin/sting-auth" go test -count=1 ./classify ./types ./agent ./config ./cmd/sting ./env/alpine ./env/alpine/recipe ./env/nix/... ./env/store ./cgroup ./internal/vmwire ./internal/fsat
	$(MAKE) -C impl/c conformance
	python3 tools/check-parity.py

clean:
	$(MAKE) -C impl/go clean
	$(MAKE) -C impl/c clean
	rm -rf bin
