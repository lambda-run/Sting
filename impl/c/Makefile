# Sting (C). Every src/**/*.c is part of the binary; every tests/test_*.c is
# a standalone test program linked against the same objects (minus main.o).
CC ?= cc
include ../../authengine/platform.mk
VERSION ?= $(shell git describe --always --dirty 2>/dev/null || echo dev)
CFLAGS ?= -O2 -g
CFLAGS += -std=c17 -D_GNU_SOURCE -Wall -Wextra -Wshadow -Wno-unused-parameter -Iinclude -Isrc -DSTING_VERSION='"$(VERSION)"'
LDLIBS += -ldl
ifeq ($(AUTH_HOST_OS),Darwin)
LDLIBS += -lbsm
OPENSSL_PREFIX ?= $(shell brew --prefix openssl@3 2>/dev/null)
CFLAGS += -I"$(OPENSSL_PREFIX)/include" -DST_OPENSSL_PREFIX='"$(OPENSSL_PREFIX)"'
endif
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DESTDIR ?=

# Linux-only backend sources: namespaces/overlayfs/cgroup sandboxes and the
# env/sandbox commands that drive them. On Darwin they are guest-side code
# (docs/macos-backend-design.md); the binary gets src/backend_darwin.c,
# which reports the backend's unavailability explicitly instead of compiling
# dead Linux calls. The env store and Alpine/apk machinery stay: `env build`
# stages into the host store on every platform and installs into the guest.
LINUX_ONLY_SRC := src/cgroup.c src/rt.c src/sandbox.c src/sandbox_build.c \
	src/sandbox_tmpl.c src/sandbox_util.c src/apk_test.c src/cmd_env.c
SRC := $(shell find src -name '*.c' | sort)
ifeq ($(AUTH_HOST_OS),Darwin)
SRC := $(filter-out $(LINUX_ONLY_SRC),$(SRC))
else
SRC := $(filter-out src/backend_darwin.c,$(SRC))
endif
OBJ := $(SRC:src/%.c=build/obj/%.o)
LIBOBJ := $(filter-out build/obj/main.o,$(OBJ))
# Linux-only test programs: exercise the guest-side backend (namespaces,
# cgroup, store, sandboxes) that Darwin does not build. test_agent is
# guest-backend aware and runs against the VZ guest on Darwin.
LINUX_ONLY_TESTS := tests/test_alpine.c tests/test_apk.c tests/test_build.c \
	tests/test_cgroup.c tests/test_nix.c tests/test_rt.c \
	tests/test_sandbox.c tests/test_store.c
TESTS := $(patsubst tests/%.c,build/tests/%,$(wildcard tests/test_*.c))
ifeq ($(AUTH_HOST_OS),Darwin)
TESTS := $(filter-out $(LINUX_ONLY_TESTS:tests/%.c=build/tests/%),$(TESTS))
endif
LOOP_TEST_SRC := tests/test_loop.c src/base.c src/loop.c src/loop_backend_linux.c src/loop_backend_darwin.c
LOOP_TEST_DEPS := $(LOOP_TEST_SRC) src/loop_backend.h $(wildcard include/sting/*.h)
SHELL_TEST_SRC := $(filter-out tests/test_loop.c,$(LOOP_TEST_SRC)) tests/test_shell.c src/platform.c src/shell.c src/shell_platform.c src/shell_spawn_darwin.c src/term.c src/width_table.c
SHELL_TEST_DEPS := $(SHELL_TEST_SRC) src/platform.h src/loop_backend.h src/shell_platform.h src/width_table.h build/gen/sting_bash.h $(wildcard include/sting/*.h)
SESSION_TEST_SRC := $(filter-out tests/test_loop.c,$(LOOP_TEST_SRC)) tests/test_session.c src/platform.c src/session.c src/actor.c src/types.c src/json.c
SESSION_TEST_DEPS := $(SESSION_TEST_SRC) src/platform.h src/loop_backend.h $(wildcard include/sting/*.h)
HTTP_TEST_SRC := tests/test_http.c src/base.c src/loop.c src/loop_backend_linux.c src/loop_backend_darwin.c src/platform.c src/http.c src/tls.c src/proxy_env.c src/fetch.c src/json.c
HTTP_TEST_DEPS := $(HTTP_TEST_SRC) tests/fake_server.h tests/http_proxy_test.h src/platform.h src/openssl_platform.h src/proxy_env.h src/loop_backend.h $(wildcard include/sting/*.h)

.PHONY: all build build-native auth-helper test install clean FORCE
all: build-native auth-helper
build: all
build-native: bin/sting

# The root producer owns the complete helper package and its provenance.
# Local builds and installs keep all runtime files beside the native binary.
auth-helper:
	$(MAKE) -C ../.. auth-helper
	@mkdir -p bin
	install -m 0755 ../../bin/sting-auth bin/sting-auth
	install -m 0644 ../../bin/$(AUTH_NATIVE_FILENAME) ../../bin/sting-auth.provenance.json bin/

install: all
	install -d "$(DESTDIR)$(BINDIR)"
	install -m 0755 bin/sting bin/sting-auth "$(DESTDIR)$(BINDIR)/"
	install -m 0644 bin/$(AUTH_NATIVE_FILENAME) bin/sting-auth.provenance.json "$(DESTDIR)$(BINDIR)/"

FORCE:

bin/sting: $(OBJ)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

build/obj/%.o: src/%.c $(wildcard include/sting/*.h) $(shell find src -name '*.h')
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

# Release/version overrides must invalidate main.o even without source edits.
build/gen/version: FORCE
	@mkdir -p $(@D)
	@tmp=$@.$$$$; trap 'rm -f "$$tmp"' EXIT; printf '%s\n' '$(VERSION)' > "$$tmp"; \
		if ! cmp -s "$$tmp" "$@"; then mv -f "$$tmp" "$@"; fi
build/obj/main.o: build/gen/version

# Runtime dylib paths are compiled in. Changing the OpenSSL installation must
# invalidate TLS and its focused fixtures, not silently keep the old path.
# Apple Make 3.81 compares whole-second mtimes: force affected outputs when
# contents differ even if the last build and configuration change share a tick.
OPENSSL_CONFIG_FORCE := $(shell printf '%s\n' "$(AUTH_HOST_OS)" "$(OPENSSL_PREFIX)" | cmp -s - build/gen/openssl-config || printf FORCE)
build/gen/openssl-config: FORCE
	@mkdir -p $(@D)
	@tmp=$@.$$$$; trap 'rm -f "$$tmp"' EXIT; printf '%s\n' "$(AUTH_HOST_OS)" "$(OPENSSL_PREFIX)" > "$$tmp"; \
		if ! cmp -s "$$tmp" "$@"; then mv -f "$$tmp" "$@"; fi
build/obj/tls.o: build/gen/openssl-config $(OPENSSL_CONFIG_FORCE)
build/tests/test_http: build/gen/openssl-config $(OPENSSL_CONFIG_FORCE)

# ../../spec/sting.bash is embedded verbatim (spec/shell.md) through one generated
# header; src/shell.c includes it.
build/gen/sting_bash.h: ../../spec/sting.bash
	@mkdir -p $(@D)
	{ echo 'static const unsigned char sting_bash[] = {'; od -An -v -tx1 $< | sed 's/\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '};'; } > $@
build/obj/shell.o: build/gen/sting_bash.h
build/obj/shell.o: CFLAGS += -Ibuild/gen

# ../../spec/default-config.toml is embedded verbatim (spec/config.md); src/config.c
# includes it.
build/gen/default_config.h: ../../spec/default-config.toml
	@mkdir -p $(@D)
	{ echo 'const unsigned char st_config_default_toml[] = {'; od -An -v -tx1 $< | sed 's/\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '};'; } > $@
build/obj/config.o: build/gen/default_config.h
build/obj/config.o: CFLAGS += -Ibuild/gen

# ../../spec/keys/alpine/<arch>/*.rsa.pub are embedded (spec/env.md section 3.1),
# sorted by path; src/alpine_index.c includes them.
ALPINE_KEYS := $(sort $(wildcard ../../spec/keys/alpine/*/*.rsa.pub))
build/gen/alpine_keys.h: $(ALPINE_KEYS)
	@mkdir -p $(@D)
	{ i=0; for f in $^; do echo "static const char alpine_key$$i[] = {"; od -An -v -tx1 $$f | sed 's/\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '0};'; i=$$((i+1)); done; \
	  echo 'static const alp_key alpine_keys[] = {'; i=0; for f in $^; do a=$${f#../../spec/keys/alpine/}; \
	  echo "{\"$${a%%/*}\", \"$${a#*/}\", alpine_key$$i, sizeof alpine_key$$i - 1},"; i=$$((i+1)); done; echo '};'; } > $@
build/obj/alpine_index.o: build/gen/alpine_keys.h
build/obj/alpine_index.o: CFLAGS += -Ibuild/gen

build/tests/%: tests/%.c $(LIBOBJ) $(wildcard tests/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c %.o,$^) $(LDLIBS)

# Lifecycle CLI tests execute the real dispatch binary with an isolated helper.
build/tests/test_auth: bin/sting

# Tests run from impl/c and read the canonical ../../spec/vectors/.
test: auth-helper $(TESTS) bin/sting test-platform-attach test-platform-term test-platform-memory test-platform-auth-helper test-platform-auth-resolver test-platform-auth-bridge test-platform-llm test-platform-bench test-platform-vmrequest test-platform-vmreply test-platform-vmwindow test-platform-vmwindows test-platform-vmwire2 test-platform-vmhello2 test-platform-bash-diagnostics test-platform-vmadmit test-platform-vmplan2 test-platform-vmlease test-platform-vmclient
	@set -e; for t in $(TESTS); do echo "== $$t"; ./$$t; done

clean:
	rm -rf build bin

.PHONY: conformance test-platform-signals test-platform-signals-sanitize test-platform-fs test-platform-fs-sanitize test-platform-fs-thread test-platform-vmhello test-platform-vmhello-sanitize test-platform-tls test-platform-tls-sanitize test-platform-tls-thread test-platform-http test-platform-http-sanitize test-platform-vmwire test-platform-vmwire-sanitize
.PHONY: test-platform-memory test-platform-memory-sanitize
.PHONY: test-platform-auth-helper test-platform-auth-helper-sanitize test-platform-auth-helper-thread
.PHONY: test-platform-auth-resolver test-platform-auth-resolver-sanitize test-platform-auth-resolver-thread
.PHONY: test-platform-vmrequest test-platform-vmrequest-sanitize
.PHONY: test-platform-vmreply test-platform-vmreply-sanitize
.PHONY: test-platform-vmwindow test-platform-vmwindow-sanitize
.PHONY: test-platform-vmwindows test-platform-vmwindows-sanitize
.PHONY: test-platform-vmwire2 test-platform-vmwire2-sanitize
.PHONY: test-platform-vmhello2 test-platform-vmhello2-sanitize
.PHONY: test-platform-vmadmit test-platform-vmadmit-sanitize
VMADMIT_TEST_SRC := tests/test_vmadmit.c src/vmadmit.c src/vmwindows.c src/vmwindow.c src/vmhello2.c src/vmhello.c src/vmwire.c src/base.c
VMADMIT_TEST_DEPS := $(VMADMIT_TEST_SRC) $(wildcard include/sting/*.h)
test-platform-vmadmit: build/platform-tests/test_vmadmit
	./build/platform-tests/test_vmadmit
	cd ../go && STING_VMADMIT_TEST_PEER="$(abspath build/platform-tests/test_vmadmit)" go test -race -count=1 -run '^(TestChannelAdmission|TestChannelSession2|FuzzChannelAdmission)' ./internal/vmwire
test-platform-vmadmit-sanitize: build/platform-tests/test_vmadmit_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_vmadmit_san
	cd ../go && STING_VMADMIT_TEST_PEER="$(abspath build/platform-tests/test_vmadmit_san)" go test -race -count=1 -run '^(TestChannelAdmission|TestChannelSession2|FuzzChannelAdmission)' ./internal/vmwire
build/platform-tests/test_vmadmit: $(VMADMIT_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Werror $(LDFLAGS) -o $@ $(VMADMIT_TEST_SRC)
build/platform-tests/test_vmadmit_san: $(VMADMIT_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Werror -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMADMIT_TEST_SRC)
.PHONY: test-platform-bash-diagnostics test-platform-bash-diagnostics-sanitize
BASH_DIAGNOSTICS_SRC := tests/bash_diagnostics.c $(filter-out src/bash/parse.c,$(wildcard src/bash/*.c)) src/base.c src/json.c
BASH_DIAGNOSTICS_DEPS := $(BASH_DIAGNOSTICS_SRC) src/bash/parse.c src/bash/internal.h $(wildcard include/sting/*.h)
BASH_CORPUS_SRC := tests/test_bash_corpus.c $(wildcard src/bash/*.c) src/base.c src/json.c
test-platform-bash-diagnostics: build/platform-tests/bash_diagnostics build/platform-tests/bash_corpus
	./build/platform-tests/bash_diagnostics
	./build/platform-tests/bash_corpus
	cd ../go && STING_BASH_DIAGNOSTICS_TEST_PEER="$(abspath build/platform-tests/bash_diagnostics)" go test -race -count=1 -run '^TestParserDiagnosticInterop$$' ./classify
test-platform-bash-diagnostics-sanitize: build/platform-tests/bash_diagnostics_san build/platform-tests/bash_corpus_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/bash_diagnostics_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/bash_corpus_san
	cd ../go && STING_BASH_DIAGNOSTICS_TEST_PEER="$(abspath build/platform-tests/bash_diagnostics_san)" go test -race -count=1 -run '^TestParserDiagnosticInterop$$' ./classify
build/platform-tests/bash_diagnostics: $(BASH_DIAGNOSTICS_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Werror $(LDFLAGS) -o $@ $(BASH_DIAGNOSTICS_SRC)
build/platform-tests/bash_diagnostics_san: $(BASH_DIAGNOSTICS_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Werror -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(BASH_DIAGNOSTICS_SRC)
build/platform-tests/bash_corpus: $(BASH_CORPUS_SRC) src/bash/internal.h $(wildcard include/sting/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Werror $(LDFLAGS) -o $@ $(BASH_CORPUS_SRC)
build/platform-tests/bash_corpus_san: $(BASH_CORPUS_SRC) src/bash/internal.h $(wildcard include/sting/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Werror -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(BASH_CORPUS_SRC)
VMHELLO2_TEST_SRC := tests/test_vmhello2.c src/vmhello2.c src/vmhello.c src/vmwire.c src/base.c
VMHELLO2_TEST_DEPS := $(VMHELLO2_TEST_SRC) $(wildcard include/sting/*.h) ../../spec/vectors/vm-hello2.tsv
test-platform-vmhello2: build/platform-tests/test_vmhello2
	./build/platform-tests/test_vmhello2
	cd ../go && STING_VMHELLO2_TEST_PEER="$(abspath build/platform-tests/test_vmhello2)" go test -race -count=1 -run '^(TestHello2|TestEstablish2|FuzzHello2)' ./internal/vmwire
test-platform-vmhello2-sanitize: build/platform-tests/test_vmhello2_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_vmhello2_san
	cd ../go && STING_VMHELLO2_TEST_PEER="$(abspath build/platform-tests/test_vmhello2_san)" go test -race -count=1 -run '^(TestHello2|TestEstablish2|FuzzHello2)' ./internal/vmwire
build/platform-tests/test_vmhello2: $(VMHELLO2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VMHELLO2_TEST_SRC)
build/platform-tests/test_vmhello2_san: $(VMHELLO2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMHELLO2_TEST_SRC)
VMWIRE2_TEST_SRC := tests/test_vmwire2.c src/vmwire.c src/base.c
VMWIRE2_TEST_DEPS := $(VMWIRE2_TEST_SRC) $(wildcard include/sting/*.h) ../../spec/vectors/vm-wire2.tsv ../../spec/vectors/vm-credit2.tsv
test-platform-vmwire2: build/platform-tests/test_vmwire2
	./build/platform-tests/test_vmwire2
	cd ../go && STING_VMWIRE2_TEST_PEER="$(abspath build/platform-tests/test_vmwire2)" go test -race -count=1 -run '^(TestWire2|FuzzWire2)' ./internal/vmwire
test-platform-vmwire2-sanitize: build/platform-tests/test_vmwire2_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_vmwire2_san
	cd ../go && STING_VMWIRE2_TEST_PEER="$(abspath build/platform-tests/test_vmwire2_san)" go test -race -count=1 -run '^(TestWire2|FuzzWire2)' ./internal/vmwire
build/platform-tests/test_vmwire2: $(VMWIRE2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VMWIRE2_TEST_SRC)
build/platform-tests/test_vmwire2_san: $(VMWIRE2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMWIRE2_TEST_SRC)
VMWINDOWS_TEST_SRC := tests/test_vmwindows.c src/vmwindows.c src/vmwindow.c src/vmhello.c src/vmwire.c src/base.c
VMWINDOWS_TEST_DEPS := $(VMWINDOWS_TEST_SRC) $(wildcard include/sting/*.h) ../../spec/vectors/vm-windows.tsv
test-platform-vmwindows: build/platform-tests/test_vmwindows
	./build/platform-tests/test_vmwindows
	cd ../go && STING_VMWINDOWS_TEST_PEER="$(abspath build/platform-tests/test_vmwindows)" go test -race -count=1 -run '^(TestWindowPlan|FuzzWindowPlan)' ./internal/vmwire
test-platform-vmwindows-sanitize: build/platform-tests/test_vmwindows_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_vmwindows_san
	cd ../go && STING_VMWINDOWS_TEST_PEER="$(abspath build/platform-tests/test_vmwindows_san)" go test -race -count=1 -run '^(TestWindowPlan|FuzzWindowPlan)' ./internal/vmwire
build/platform-tests/test_vmwindows: $(VMWINDOWS_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VMWINDOWS_TEST_SRC)
build/platform-tests/test_vmwindows_san: $(VMWINDOWS_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMWINDOWS_TEST_SRC)
VMLEASE_TEST_SRC := tests/test_vmlease.c src/vmlease.c src/vmhello.c src/base.c
VMLEASE_TEST_DEPS := $(VMLEASE_TEST_SRC) $(wildcard include/sting/*.h)
test-platform-vmlease: build/platform-tests/test_vmlease
	./build/platform-tests/test_vmlease
test-platform-vmlease-sanitize: build/platform-tests/test_vmlease_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_vmlease_san
build/platform-tests/test_vmlease: $(VMLEASE_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VMLEASE_TEST_SRC) -pthread
build/platform-tests/test_vmlease_san: $(VMLEASE_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMLEASE_TEST_SRC) -pthread
VMWINDOW_TEST_SRC := tests/test_vmwindow.c src/vmwindow.c src/base.c
VMWINDOW_TEST_DEPS := $(VMWINDOW_TEST_SRC) $(wildcard include/sting/*.h) ../../spec/vectors/vm-window.tsv ../../spec/vectors/vm-send-window.tsv
test-platform-vmwindow: build/platform-tests/test_vmwindow
	./build/platform-tests/test_vmwindow
	cd ../go && STING_VMWINDOW_TEST_PEER="$(abspath build/platform-tests/test_vmwindow)" go test -race -count=1 -run '^(TestWindow|FuzzWindow)' ./internal/vmwire
test-platform-vmwindow-sanitize: build/platform-tests/test_vmwindow_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_vmwindow_san
	cd ../go && STING_VMWINDOW_TEST_PEER="$(abspath build/platform-tests/test_vmwindow_san)" go test -race -count=1 -run '^(TestWindow|FuzzWindow)' ./internal/vmwire
build/platform-tests/test_vmwindow: $(VMWINDOW_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VMWINDOW_TEST_SRC)
build/platform-tests/test_vmwindow_san: $(VMWINDOW_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMWINDOW_TEST_SRC)
VMREPLY_TEST_SRC := tests/test_vmreply.c src/vmreply.c src/vmhello.c src/vmwire.c src/base.c
VMREPLY_TEST_DEPS := $(VMREPLY_TEST_SRC) $(wildcard include/sting/*.h) ../../spec/vectors/vm-reply.tsv
test-platform-vmreply: build/platform-tests/test_vmreply
	./build/platform-tests/test_vmreply
	cd ../go && STING_VMREPLY_TEST_PEER="$(abspath build/platform-tests/test_vmreply)" go test -race -count=1 -run '^(TestReply|FuzzReply)' ./internal/vmwire
test-platform-vmreply-sanitize: build/platform-tests/test_vmreply_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_vmreply_san
	cd ../go && STING_VMREPLY_TEST_PEER="$(abspath build/platform-tests/test_vmreply_san)" go test -race -count=1 -run '^(TestReply|FuzzReply)' ./internal/vmwire
build/platform-tests/test_vmreply: $(VMREPLY_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VMREPLY_TEST_SRC)
build/platform-tests/test_vmreply_san: $(VMREPLY_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMREPLY_TEST_SRC)
VMREQUEST_TEST_SRC := tests/test_vmrequest.c src/vmrequest.c src/vmhello.c src/vmwire.c src/base.c
VMREQUEST_TEST_DEPS := $(VMREQUEST_TEST_SRC) src/vmrequest_private.h $(wildcard include/sting/*.h) ../../spec/vectors/vm-request.tsv
test-platform-vmrequest: build/platform-tests/test_vmrequest test-platform-vmrequest2
	./build/platform-tests/test_vmrequest
	cd ../go && STING_VMREQUEST_TEST_PEER="$(abspath build/platform-tests/test_vmrequest)" go test -race -count=1 -run '^(TestRequest|FuzzRequest)' ./internal/vmwire
test-platform-vmrequest-sanitize: build/platform-tests/test_vmrequest_san test-platform-vmrequest2-sanitize
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_vmrequest_san
	cd ../go && STING_VMREQUEST_TEST_PEER="$(abspath build/platform-tests/test_vmrequest_san)" go test -race -count=1 -run '^(TestRequest|FuzzRequest)' ./internal/vmwire
build/platform-tests/test_vmrequest: $(VMREQUEST_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VMREQUEST_TEST_SRC)
build/platform-tests/test_vmrequest_san: $(VMREQUEST_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMREQUEST_TEST_SRC)
AUTH_RESOLVER_TEST_SRC := tests/auth_resolver_fixture.c src/auth_helper.c src/base.c src/json.c src/platform.c
AUTH_RESOLVER_TEST_DEPS := $(AUTH_RESOLVER_TEST_SRC) src/auth_resolver.c src/platform.h $(wildcard include/sting/*.h)
test-platform-auth-resolver: auth-helper build/platform-tests/auth_resolver
	python3 ../../tools/test-c-auth-resolver.py ./build/platform-tests/auth_resolver ../../bin/sting-auth
test-platform-auth-resolver-sanitize: auth-helper build/platform-tests/auth_resolver_san
	UBSAN_OPTIONS=halt_on_error=1 python3 ../../tools/test-c-auth-resolver.py ./build/platform-tests/auth_resolver_san ../../bin/sting-auth
test-platform-auth-resolver-thread: auth-helper build/platform-tests/auth_resolver_thread
	TSAN_OPTIONS=halt_on_error=1 python3 ../../tools/test-c-auth-resolver.py ./build/platform-tests/auth_resolver_thread ../../bin/sting-auth
build/platform-tests/auth_resolver: $(AUTH_RESOLVER_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(AUTH_RESOLVER_TEST_SRC) -pthread $(LDLIBS)
build/platform-tests/auth_resolver_san: $(AUTH_RESOLVER_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(AUTH_RESOLVER_TEST_SRC) -pthread $(LDLIBS)
build/platform-tests/auth_resolver_thread: $(AUTH_RESOLVER_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=thread -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(AUTH_RESOLVER_TEST_SRC) -pthread $(LDLIBS)
AUTH_HELPER_TEST_SRC := tests/auth_helper_fixture.c src/base.c src/json.c src/platform.c
AUTH_HELPER_TEST_DEPS := $(AUTH_HELPER_TEST_SRC) src/auth_helper.c src/platform.h $(wildcard include/sting/*.h)
test-platform-auth-helper: auth-helper build/platform-tests/auth_helper
	python3 ../../tools/test-c-auth-helper.py ./build/platform-tests/auth_helper ../../bin/sting-auth
test-platform-auth-helper-sanitize: auth-helper build/platform-tests/auth_helper_san
	UBSAN_OPTIONS=halt_on_error=1 python3 ../../tools/test-c-auth-helper.py ./build/platform-tests/auth_helper_san ../../bin/sting-auth
test-platform-auth-helper-thread: auth-helper build/platform-tests/auth_helper_thread
	TSAN_OPTIONS=halt_on_error=1 python3 ../../tools/test-c-auth-helper.py ./build/platform-tests/auth_helper_thread ../../bin/sting-auth
build/platform-tests/auth_helper: $(AUTH_HELPER_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(AUTH_HELPER_TEST_SRC) -pthread $(LDLIBS)
build/platform-tests/auth_helper_san: $(AUTH_HELPER_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(AUTH_HELPER_TEST_SRC) -pthread $(LDLIBS)
build/platform-tests/auth_helper_thread: $(AUTH_HELPER_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=thread -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(AUTH_HELPER_TEST_SRC) -pthread $(LDLIBS)
MEMORY_TEST_SRC := tests/test_memory.c src/memory.c
test-platform-memory: build/platform-tests/test_memory build/platform-tests/bench_memory build/platform-tests/memory_faults
	./build/platform-tests/test_memory
	python3 ../../tools/test-c-bench-memory.py ./build/platform-tests/bench_memory
	./build/platform-tests/memory_faults
test-platform-memory-sanitize: build/platform-tests/test_memory_san build/platform-tests/bench_memory_san build/platform-tests/memory_faults_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_memory_san
	UBSAN_OPTIONS=halt_on_error=1 python3 ../../tools/test-c-bench-memory.py ./build/platform-tests/bench_memory_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/memory_faults_san
build/platform-tests/memory_faults: tests/memory_faults.c src/memory.c include/sting/memory.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ tests/memory_faults.c
build/platform-tests/memory_faults_san: tests/memory_faults.c src/memory.c include/sting/memory.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ tests/memory_faults.c
build/platform-tests/test_memory: $(MEMORY_TEST_SRC) include/sting/memory.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(MEMORY_TEST_SRC)
build/platform-tests/test_memory_san: $(MEMORY_TEST_SRC) include/sting/memory.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(MEMORY_TEST_SRC)
BENCH_MEMORY_SRC := tests/bench_memory_fixture.c src/memory.c src/json.c src/base.c
build/platform-tests/bench_memory: $(BENCH_MEMORY_SRC) src/bench.c $(wildcard include/sting/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(BENCH_MEMORY_SRC) -pthread $(LDLIBS)
build/platform-tests/bench_memory_san: $(BENCH_MEMORY_SRC) src/bench.c $(wildcard include/sting/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(BENCH_MEMORY_SRC) -pthread $(LDLIBS)
SIGNAL_TEST_SRC := tests/test_signals.c src/signals.c src/loop.c src/loop_backend_linux.c src/loop_backend_darwin.c src/base.c
SIGNAL_TEST_DEPS := $(SIGNAL_TEST_SRC) src/loop_backend.h $(wildcard include/sting/*.h)
ATTACH_TEST_SRC := tests/attach_cli.c src/ui.c src/host.c src/classify.c src/config.c src/toml.c src/editor.c src/term.c src/width_table.c src/session.c src/actor.c src/types.c src/json.c src/signals.c src/platform.c src/base.c src/loop.c src/loop_backend_linux.c src/loop_backend_darwin.c $(wildcard src/bash/*.c)
ATTACH_TEST_SRC += src/hooks.c src/nix.c src/alpine_repos.c src/apk_db.c src/apk_dep.c src/apk_version.c
LLM_TEST_SRC := $(filter-out tests/attach_cli.c src/ui.c src/host.c,$(ATTACH_TEST_SRC)) src/llm.c src/auth.c src/auth_helper.c src/auth_resolver.c src/http.c src/tls.c src/sse.c src/proxy.c src/proxy_env.c src/fetch.c src/memory.c
LLM_TEST_DEPS := $(LLM_TEST_SRC) tests/test_llm.c tests/fake_server.h tests/auth_fixture.h build/gen/default_config.h $(wildcard include/sting/*.h) $(wildcard src/*.h)
.PHONY: test-platform-auth-bridge test-platform-auth-bridge-sanitize test-platform-auth-bridge-thread
test-platform-auth-bridge: build/platform-tests/test_auth_bridge build/platform-tests/auth_bridge_cli
	./build/platform-tests/test_auth_bridge
	python3 ../../tools/test-c-auth-bridge.py ./build/platform-tests/auth_bridge_cli
test-platform-auth-bridge-sanitize: build/platform-tests/test_auth_bridge_san build/platform-tests/auth_bridge_cli_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_auth_bridge_san
	UBSAN_OPTIONS=halt_on_error=1 python3 ../../tools/test-c-auth-bridge.py ./build/platform-tests/auth_bridge_cli_san
test-platform-auth-bridge-thread: build/platform-tests/auth_bridge_cli_thread
	TSAN_OPTIONS=halt_on_error=1 python3 ../../tools/test-c-auth-bridge.py ./build/platform-tests/auth_bridge_cli_thread
build/platform-tests/auth_bridge_cli_thread: tests/auth_bridge_fixture.c src/auth_bridge.c $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -O1 -fsanitize=thread -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/auth_bridge_fixture.c $(LLM_TEST_SRC) -pthread $(LDLIBS)
build/platform-tests/auth_bridge_cli: tests/auth_bridge_fixture.c src/auth_bridge.c $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/auth_bridge_fixture.c $(LLM_TEST_SRC) -pthread $(LDLIBS)
build/platform-tests/auth_bridge_cli_san: tests/auth_bridge_fixture.c src/auth_bridge.c $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/auth_bridge_fixture.c $(LLM_TEST_SRC) -pthread $(LDLIBS)
build/platform-tests/test_auth_bridge: tests/test_auth_bridge.c src/auth_bridge.c $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/test_auth_bridge.c src/auth_bridge.c $(LLM_TEST_SRC) -pthread $(LDLIBS)
build/platform-tests/test_auth_bridge_san: tests/test_auth_bridge.c src/auth_bridge.c $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/test_auth_bridge.c src/auth_bridge.c $(LLM_TEST_SRC) -pthread $(LDLIBS)
.PHONY: test-platform-bench test-platform-bench-sanitize
test-platform-bench: build/platform-tests/bench_cli
	python3 ../../tools/test-c-bench.py ./build/platform-tests/bench_cli
test-platform-bench-sanitize: build/platform-tests/bench_cli_san
	UBSAN_OPTIONS=halt_on_error=1 python3 ../../tools/test-c-bench.py ./build/platform-tests/bench_cli_san
build/platform-tests/bench_cli: tests/bench_cli.c src/bench.c $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/bench_cli.c src/bench.c $(LLM_TEST_SRC) -pthread $(LDLIBS)
build/platform-tests/bench_cli_san: tests/bench_cli.c src/bench.c $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/bench_cli.c src/bench.c $(LLM_TEST_SRC) -pthread $(LDLIBS)
.PHONY: test-platform-llm test-platform-llm-sanitize test-platform-llm-thread
test-platform-llm: build/platform-tests/test_llm build/platform-tests/llm_cli
	./build/platform-tests/test_llm
	python3 ../../tools/test-c-llm-cli.py ./build/platform-tests/llm_cli
test-platform-llm-sanitize: build/platform-tests/test_llm_san build/platform-tests/llm_cli_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_llm_san
	UBSAN_OPTIONS=halt_on_error=1 python3 ../../tools/test-c-llm-cli.py ./build/platform-tests/llm_cli_san
test-platform-llm-thread: build/platform-tests/llm_cli_thread
	TSAN_OPTIONS=halt_on_error=1 python3 ../../tools/test-c-llm-cli.py ./build/platform-tests/llm_cli_thread
build/platform-tests/llm_cli_thread: tests/llm_cli_fixture.c $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -O1 -fsanitize=thread -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/llm_cli_fixture.c $(filter-out src/llm.c,$(LLM_TEST_SRC)) -pthread $(LDLIBS)
build/platform-tests/llm_cli: tests/llm_cli_fixture.c $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/llm_cli_fixture.c $(filter-out src/llm.c,$(LLM_TEST_SRC)) -pthread $(LDLIBS)
build/platform-tests/llm_cli_san: tests/llm_cli_fixture.c $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/llm_cli_fixture.c $(filter-out src/llm.c,$(LLM_TEST_SRC)) -pthread $(LDLIBS)
build/platform-tests/test_llm: $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/test_llm.c $(LLM_TEST_SRC) -pthread $(LDLIBS)
build/platform-tests/test_llm_san: $(LLM_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ tests/test_llm.c $(LLM_TEST_SRC) -pthread $(LDLIBS)
CLASSIFY_TEST_SRC := tests/test_classify.c src/classify.c src/base.c src/json.c $(wildcard src/bash/*.c)
TOML_TEST_SRC := tests/test_toml.c src/toml.c src/base.c src/json.c
.PHONY: test-platform-classify test-platform-classify-sanitize test-platform-toml test-platform-toml-sanitize
test-platform-classify: build/platform-tests/test_classify
	./build/platform-tests/test_classify
test-platform-classify-sanitize: build/platform-tests/test_classify_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_classify_san
test-platform-toml: build/platform-tests/test_toml
	./build/platform-tests/test_toml
test-platform-toml-sanitize: build/platform-tests/test_toml_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_toml_san
build/platform-tests/test_classify: $(CLASSIFY_TEST_SRC) $(wildcard include/sting/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(CLASSIFY_TEST_SRC)
build/platform-tests/test_classify_san: $(CLASSIFY_TEST_SRC) $(wildcard include/sting/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(CLASSIFY_TEST_SRC)
build/platform-tests/test_toml: $(TOML_TEST_SRC) $(wildcard include/sting/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TOML_TEST_SRC)
build/platform-tests/test_toml_san: $(TOML_TEST_SRC) $(wildcard include/sting/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(TOML_TEST_SRC)
ifeq ($(AUTH_HOST_OS),Darwin)
ATTACH_TEST_LDFLAGS := -Wl,-dead_strip
else
ATTACH_TEST_LDFLAGS := -Wl,--gc-sections
endif
ATTACH_TEST_DEPS := $(ATTACH_TEST_SRC) build/gen/default_config.h $(wildcard include/sting/*.h) $(wildcard src/*.h)
TERM_TEST_SRC := $(filter-out tests/attach_cli.c src/ui.c src/host.c,$(ATTACH_TEST_SRC)) tests/test_term.c
.PHONY: test-platform-term test-platform-term-sanitize
.PHONY: test-platform-term-guards-thread
TERM_GUARD_SRC := tests/term_guard_fixture.c src/base.c src/width_table.c src/loop.c src/loop_backend_linux.c src/loop_backend_darwin.c
TERM_GUARD_DEPS := $(TERM_GUARD_SRC) src/term.c src/loop_backend.h $(wildcard include/sting/*.h)
TERM_OUTPUT_SRC := $(filter-out tests/term_guard_fixture.c,$(TERM_GUARD_SRC)) tests/term_output_fixture.c
test-platform-term: build/platform-tests/test_term build/platform-tests/term_guards build/platform-tests/term_output
	./build/platform-tests/test_term
	./build/platform-tests/term_guards
	./build/platform-tests/term_output
test-platform-term-sanitize: build/platform-tests/test_term_san build/platform-tests/term_guards_san build/platform-tests/term_output_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/test_term_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/term_guards_san
	UBSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/term_output_san
build/platform-tests/term_output: $(TERM_GUARD_DEPS) tests/term_output_fixture.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TERM_OUTPUT_SRC) -pthread
build/platform-tests/term_output_san: $(TERM_GUARD_DEPS) tests/term_output_fixture.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(TERM_OUTPUT_SRC) -pthread
build/platform-tests/term_guards: $(TERM_GUARD_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(TERM_GUARD_SRC) -pthread
build/platform-tests/term_guards_san: $(TERM_GUARD_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(TERM_GUARD_SRC) -pthread
test-platform-term-guards-thread: build/platform-tests/term_guards_thread
	TSAN_OPTIONS=halt_on_error=1 ./build/platform-tests/term_guards_thread
build/platform-tests/term_guards_thread: $(TERM_GUARD_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=thread -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(TERM_GUARD_SRC) -pthread
build/platform-tests/test_term: $(ATTACH_TEST_DEPS) tests/test_term.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(TERM_TEST_SRC) -pthread $(LDLIBS)
build/platform-tests/test_term_san: $(ATTACH_TEST_DEPS) tests/test_term.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(TERM_TEST_SRC) -pthread $(LDLIBS)
ATTACH_FAULT_SRC := $(filter-out src/ui.c,$(ATTACH_TEST_SRC)) tests/attach_ui_faults.c
.PHONY: test-platform-attach test-platform-attach-sanitize
test-platform-attach: build/platform-tests/attach_cli build/platform-tests/attach_faults
	python3 ../../tools/test-c-attach.py ./build/platform-tests/attach_cli
	python3 ../../tools/test-c-attach.py ./build/platform-tests/attach_faults --faults

test-platform-attach-sanitize: build/platform-tests/attach_cli_san build/platform-tests/attach_faults_san
	python3 ../../tools/test-c-attach.py ./build/platform-tests/attach_cli_san
	python3 ../../tools/test-c-attach.py ./build/platform-tests/attach_faults_san --faults

build/platform-tests/attach_faults: $(ATTACH_TEST_DEPS) tests/attach_ui_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(ATTACH_FAULT_SRC) -pthread $(LDLIBS)

build/platform-tests/attach_faults_san: $(ATTACH_TEST_DEPS) tests/attach_ui_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(ATTACH_FAULT_SRC) -pthread $(LDLIBS)

build/platform-tests/attach_cli: $(ATTACH_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(ATTACH_TEST_SRC) -pthread $(LDLIBS)

build/platform-tests/attach_cli_san: $(ATTACH_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(LDFLAGS) $(ATTACH_TEST_LDFLAGS) -o $@ $(ATTACH_TEST_SRC) -pthread $(LDLIBS)

.PHONY: test-platform-primitives test-platform-primitives-sanitize
test-platform-primitives: build/platform-tests/test_platform
	./build/platform-tests/test_platform

build/platform-tests/test_platform: tests/test_platform.c src/platform.c src/platform.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_platform.c src/platform.c

test-platform-primitives-sanitize: build/platform-tests/test_platform_san
	./build/platform-tests/test_platform_san

build/platform-tests/test_platform_san: tests/test_platform.c src/platform.c src/platform.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ tests/test_platform.c src/platform.c

test-platform-signals: build/platform-tests/test_signals
	./build/platform-tests/test_signals

build/platform-tests/test_signals: $(SIGNAL_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(SIGNAL_TEST_SRC) -pthread

test-platform-signals-sanitize: build/platform-tests/test_signals_san
	./build/platform-tests/test_signals_san

build/platform-tests/test_signals_san: $(SIGNAL_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(SIGNAL_TEST_SRC) -pthread

test-platform-fs: build/platform-tests/test_fs
	./build/platform-tests/test_fs

build/platform-tests/test_fs: tests/test_fs.c src/fs.c src/fs_platform.h include/sting/fs.h include/sting/base.h include/sting/types.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread

test-platform-fs-sanitize: build/platform-tests/test_fs_san
	./build/platform-tests/test_fs_san

build/platform-tests/test_fs_san: tests/test_fs.c src/fs.c src/fs_platform.h include/sting/fs.h include/sting/base.h include/sting/types.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread

test-platform-fs-thread: build/platform-tests/test_fs_thread
	./build/platform-tests/test_fs_thread

build/platform-tests/test_fs_thread: tests/test_fs.c src/fs.c src/fs_platform.h include/sting/fs.h include/sting/base.h include/sting/types.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=thread -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread

.PHONY: test-platform-vmplan2 test-platform-vmplan2-sanitize
.PHONY: test-platform-vmadmitreply2 test-platform-vmadmitreply2-sanitize
VMADMITREPLY2_TEST_SRC := tests/test_vmadmitreply2.c src/vmadmitreply2.c src/vmrequest2.c src/vmrequest.c src/vmplan2.c src/vmhello2.c src/vmhello.c src/vmwire.c src/base.c
VMADMITREPLY2_TEST_DEPS := $(VMADMITREPLY2_TEST_SRC) src/tls.c src/vmrequest_private.h src/openssl_platform.h build/gen/openssl-config $(OPENSSL_CONFIG_FORCE) $(wildcard include/sting/*.h)
test-platform-vmadmitreply2: build/platform-tests/test_vmadmitreply2 build/platform-tests/test_vmadmitreply2_hashfault
	./build/platform-tests/test_vmadmitreply2_hashfault
	cd ../go && STING_VMADMITREPLY2_TEST_PEER="$(abspath build/platform-tests/test_vmadmitreply2)" go test -race -count=1 -run '^(TestAdmissionReply2|FuzzAdmissionReply2)' ./internal/vmwire
test-platform-vmadmitreply2-sanitize: build/platform-tests/test_vmadmitreply2_san build/platform-tests/test_vmadmitreply2_hashfault_san
	./build/platform-tests/test_vmadmitreply2_hashfault_san
	cd ../go && STING_VMADMITREPLY2_TEST_PEER="$(abspath build/platform-tests/test_vmadmitreply2_san)" go test -race -count=1 -run '^(TestAdmissionReply2|FuzzAdmissionReply2)' ./internal/vmwire
build/platform-tests/test_vmadmitreply2: $(VMADMITREPLY2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VMADMITREPLY2_TEST_SRC) src/tls.c -pthread -ldl
build/platform-tests/test_vmadmitreply2_san: $(VMADMITREPLY2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMADMITREPLY2_TEST_SRC) src/tls.c -pthread -ldl
build/platform-tests/test_vmadmitreply2_hashfault: $(VMADMITREPLY2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_ADMITREPLY2_HASH_FAULT $(LDFLAGS) -o $@ $(VMADMITREPLY2_TEST_SRC) -pthread
build/platform-tests/test_vmadmitreply2_hashfault_san: $(VMADMITREPLY2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_ADMITREPLY2_HASH_FAULT -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMADMITREPLY2_TEST_SRC) -pthread

.PHONY: test-platform-vmrequest2 test-platform-vmrequest2-sanitize
VMREQUEST2_TEST_SRC := tests/test_vmrequest2.c src/vmrequest2.c src/vmrequest.c src/vmplan2.c src/vmhello2.c src/vmhello.c src/vmwire.c src/base.c
VMREQUEST2_TEST_DEPS := $(VMREQUEST2_TEST_SRC) src/vmrequest_private.h $(wildcard include/sting/*.h)
test-platform-vmrequest2: build/platform-tests/test_vmrequest2 test-platform-vmadmitreply2
	cd ../go && STING_VMREQUEST2_TEST_PEER="$(abspath build/platform-tests/test_vmrequest2)" go test -race -count=1 -run '^(TestRequest2|FuzzRequest2)' ./internal/vmwire
test-platform-vmrequest2-sanitize: build/platform-tests/test_vmrequest2_san test-platform-vmadmitreply2-sanitize
	cd ../go && STING_VMREQUEST2_TEST_PEER="$(abspath build/platform-tests/test_vmrequest2_san)" go test -race -count=1 -run '^(TestRequest2|FuzzRequest2)' ./internal/vmwire
build/platform-tests/test_vmrequest2: $(VMREQUEST2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VMREQUEST2_TEST_SRC) -pthread
build/platform-tests/test_vmrequest2_san: $(VMREQUEST2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMREQUEST2_TEST_SRC) -pthread

VMPLAN2_TEST_SRC := tests/test_vmplan2.c src/vmplan2.c src/vmhello2.c src/vmhello.c src/vmwire.c src/base.c
VMPLAN2_TEST_DEPS := $(VMPLAN2_TEST_SRC) $(wildcard include/sting/*.h)
test-platform-vmplan2: build/platform-tests/test_vmplan2
	cd ../go && STING_VMPLAN2_TEST_PEER="$(abspath build/platform-tests/test_vmplan2)" go test -race -count=1 -run '^(TestChannelPlan2|FuzzChannelPlan2)' ./internal/vmwire
test-platform-vmplan2-sanitize: build/platform-tests/test_vmplan2_san
	cd ../go && STING_VMPLAN2_TEST_PEER="$(abspath build/platform-tests/test_vmplan2_san)" go test -race -count=1 -run '^(TestChannelPlan2|FuzzChannelPlan2)' ./internal/vmwire
build/platform-tests/test_vmplan2: $(VMPLAN2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VMPLAN2_TEST_SRC) -pthread
build/platform-tests/test_vmplan2_san: $(VMPLAN2_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(VMPLAN2_TEST_SRC) -pthread

test-platform-vmhello: build/platform-tests/test_vmhello
	./build/platform-tests/test_vmhello

build/platform-tests/test_vmhello: tests/test_vmhello.c src/vmhello.c src/vmwire.c src/base.c include/sting/vmhello.h include/sting/vmwire.h include/sting/base.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^)

test-platform-vmhello-sanitize: build/platform-tests/test_vmhello_san
	./build/platform-tests/test_vmhello_san

build/platform-tests/test_vmhello_san: tests/test_vmhello.c src/vmhello.c src/vmwire.c src/base.c include/sting/vmhello.h include/sting/vmwire.h include/sting/base.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^)

TLS_TEST_DEPS := tests/test_tls.c src/tls.c src/base.c src/openssl_platform.h build/gen/openssl-config $(OPENSSL_CONFIG_FORCE) $(wildcard include/sting/*.h)
VMTLS_TEST_DEPS := tests/vmtls_peer.c src/vmtls.c src/vmtls_loop.c src/vmready.c src/vmready2.c src/vmchannels2.c src/vmadmit.c src/vmwindows.c src/vmwindow.c src/vmreceive.c src/vmexchange.c src/vmrespond.c src/vmrequest.c src/vmreply.c src/loop.c src/loop_backend_linux.c src/loop_backend_darwin.c src/vmwire.c src/vmhello.c src/vmhello2.c src/platform.c src/base.c src/loop_backend.h src/platform.h src/vmready_private.h src/vmready2_private.h src/vmchannels2_private.h src/openssl_platform.h build/gen/openssl-config $(OPENSSL_CONFIG_FORCE) $(wildcard include/sting/*.h)
VMTLS_TEST_DEPS += src/vmrequest_private.h src/vmreceive2.c src/vmrequest2.c src/vmadmitreply2.c src/vmplan2.c src/tls.c src/vmadmission2.c src/vmagreement2.c src/vmdata2.c src/vmadmit_private.h src/vmwindows_private.h

build/platform-tests/vmtls_data2_faults: $(VMTLS_TEST_DEPS) tests/vmdata2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMDATA2_TEST_FAULTS $(LDFLAGS) -o $@ $(filter-out src/vmdata2.c,$(filter %.c,$^)) -pthread -ldl
build/platform-tests/vmtls_data2_faults_san: $(VMTLS_TEST_DEPS) tests/vmdata2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMDATA2_TEST_FAULTS -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter-out src/vmdata2.c,$(filter %.c,$^)) -pthread -ldl
build/platform-tests/vmtls_data2_faults_thread: $(VMTLS_TEST_DEPS) tests/vmdata2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMDATA2_TEST_FAULTS -O1 -fsanitize=thread -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter-out src/vmdata2.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_receive2_faults: $(VMTLS_TEST_DEPS) tests/vmreceive2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMRECEIVE2_TEST_FAULTS $(LDFLAGS) -o $@ $(filter-out src/vmreceive2.c,$(filter %.c,$^)) -pthread -ldl
build/platform-tests/vmtls_receive2_faults_san: $(VMTLS_TEST_DEPS) tests/vmreceive2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMRECEIVE2_TEST_FAULTS -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter-out src/vmreceive2.c,$(filter %.c,$^)) -pthread -ldl
build/platform-tests/vmtls_receive2_faults_thread: $(VMTLS_TEST_DEPS) tests/vmreceive2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMRECEIVE2_TEST_FAULTS -O1 -fsanitize=thread -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter-out src/vmreceive2.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_admission2_faults: $(VMTLS_TEST_DEPS) tests/vmadmission2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMADMISSION2_TEST_FAULTS $(LDFLAGS) -o $@ $(filter-out src/vmadmission2.c,$(filter %.c,$^)) -pthread -ldl
build/platform-tests/vmtls_admission2_faults_san: $(VMTLS_TEST_DEPS) tests/vmadmission2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMADMISSION2_TEST_FAULTS -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter-out src/vmadmission2.c,$(filter %.c,$^)) -pthread -ldl
build/platform-tests/vmtls_admission2_faults_thread: $(VMTLS_TEST_DEPS) tests/vmadmission2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMADMISSION2_TEST_FAULTS -O1 -fsanitize=thread -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter-out src/vmadmission2.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_peer: $(VMTLS_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread -ldl

build/platform-tests/vmtls_peer_san: $(VMTLS_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread -ldl

build/platform-tests/vmtls_peer_thread: $(VMTLS_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=thread -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread -ldl

# The driver includes src/vmclient.c to reach the pool's statics; keep it out
# of the compile line like the *_faults fixtures.
VMCLIENT_TEST_DEPS := $(filter-out tests/vmtls_peer.c,$(VMTLS_TEST_DEPS)) src/vmclient.c src/vmreply2.c tests/vmclient_pool.c
test-platform-vmclient: build/platform-tests/test_vmclient
	./build/platform-tests/test_vmclient
build/platform-tests/test_vmclient: $(VMCLIENT_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter-out src/vmclient.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_ready2_faults: $(VMTLS_TEST_DEPS) tests/vmready2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMREADY2_TEST_FAULTS $(LDFLAGS) -o $@ $(filter-out src/vmready2.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_ready2_faults_san: $(VMTLS_TEST_DEPS) tests/vmready2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMREADY2_TEST_FAULTS -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter-out src/vmready2.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_ready2_faults_thread: $(VMTLS_TEST_DEPS) tests/vmready2_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMREADY2_TEST_FAULTS -O1 -fsanitize=thread -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter-out src/vmready2.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_receive_faults: $(VMTLS_TEST_DEPS) tests/vmreceive_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMRECEIVE_TEST_FAULTS $(LDFLAGS) -o $@ $(filter-out src/vmreceive.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_receive_faults_san: $(VMTLS_TEST_DEPS) tests/vmreceive_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMRECEIVE_TEST_FAULTS -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter-out src/vmreceive.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_exchange_faults: $(VMTLS_TEST_DEPS) tests/vmexchange_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMEXCHANGE_TEST_FAULTS $(LDFLAGS) -o $@ $(filter-out src/vmexchange.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_exchange_faults_san: $(VMTLS_TEST_DEPS) tests/vmexchange_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMEXCHANGE_TEST_FAULTS -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter-out src/vmexchange.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_respond_faults: $(VMTLS_TEST_DEPS) tests/vmrespond_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMRESPOND_TEST_FAULTS $(LDFLAGS) -o $@ $(filter-out src/vmrespond.c,$(filter %.c,$^)) -pthread -ldl

build/platform-tests/vmtls_respond_faults_san: $(VMTLS_TEST_DEPS) tests/vmrespond_faults.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DSTING_VMRESPOND_TEST_FAULTS -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter-out src/vmrespond.c,$(filter %.c,$^)) -pthread -ldl

test-platform-tls: build/platform-tests/test_tls build/platform-tests/test_tls_missing
	./build/platform-tests/test_tls
	./build/platform-tests/test_tls_missing --missing-library

build/platform-tests/test_tls: $(TLS_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread -ldl

build/platform-tests/test_tls_missing: $(TLS_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -DST_OPENSSL_CRYPTO='"/nonexistent-sting-openssl/libcrypto"' -DST_OPENSSL_SSL='"/nonexistent-sting-openssl/libssl"' $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread -ldl

test-platform-tls-sanitize: build/platform-tests/test_tls_san
	./build/platform-tests/test_tls_san

build/platform-tests/test_tls_san: $(TLS_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread -ldl

test-platform-tls-thread: build/platform-tests/test_tls_thread
	./build/platform-tests/test_tls_thread

build/platform-tests/test_tls_thread: $(TLS_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=thread -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread -ldl

test-platform-http: build/platform-tests/test_http
	./build/platform-tests/test_http

build/platform-tests/test_http: $(HTTP_TEST_DEPS) build/gen/openssl-config $(OPENSSL_CONFIG_FORCE)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread -ldl

test-platform-http-sanitize: build/platform-tests/test_http_san
	./build/platform-tests/test_http_san

build/platform-tests/test_http_san: $(HTTP_TEST_DEPS) build/gen/openssl-config $(OPENSSL_CONFIG_FORCE)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread -ldl

test-platform-vmwire: build/platform-tests/test_vmwire
	./build/platform-tests/test_vmwire

build/platform-tests/test_vmwire: tests/test_vmwire.c src/vmwire.c src/base.c include/sting/vmwire.h include/sting/base.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^)

test-platform-vmwire-sanitize: build/platform-tests/test_vmwire_san
	./build/platform-tests/test_vmwire_san

build/platform-tests/test_vmwire_san: tests/test_vmwire.c src/vmwire.c src/base.c include/sting/vmwire.h include/sting/base.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^)

test-platform-loop: build/platform-tests/test_loop
	./build/platform-tests/test_loop

build/platform-tests/test_loop: $(LOOP_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread

test-platform-loop-sanitize: build/platform-tests/test_loop_san
	./build/platform-tests/test_loop_san

build/platform-tests/test_loop_san: $(LOOP_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread

.PHONY: test-platform-loop test-platform-loop-sanitize
test-platform-shell: build/platform-tests/test_shell
	./build/platform-tests/test_shell

build/platform-tests/test_shell: $(SHELL_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread

test-platform-shell-sanitize: build/platform-tests/test_shell_san
	./build/platform-tests/test_shell_san

build/platform-tests/test_shell_san: $(SHELL_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -Ibuild/gen -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread

.PHONY: test-platform-shell test-platform-shell-sanitize
test-platform-session: build/platform-tests/test_session
	./build/platform-tests/test_session

build/platform-tests/test_session: $(SESSION_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread $(LDLIBS)

test-platform-session-sanitize: build/platform-tests/test_session_san
	./build/platform-tests/test_session_san

build/platform-tests/test_session_san: $(SESSION_TEST_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(LDFLAGS) -o $@ $(filter %.c,$^) -pthread $(LDLIBS)

.PHONY: test-platform-session test-platform-session-sanitize
conformance: auth-helper bin/sting test-platform-attach test-platform-term test-platform-memory test-platform-auth-helper test-platform-auth-resolver test-platform-auth-bridge test-platform-llm test-platform-bench test-platform-vmrequest test-platform-vmreply test-platform-vmwindow test-platform-vmwindows test-platform-vmwire2 test-platform-vmhello2 test-platform-bash-diagnostics test-platform-vmadmit test-platform-vmplan2 $(addprefix build/tests/test_,classify bash_corpus types agent config alpine nix store cgroup vmwire vmhello fs signals platform)
	@set -e; for name in classify bash_corpus types config alpine nix store cgroup vmwire vmhello fs signals platform; do ./build/tests/test_$$name; done
	./build/tests/test_agent --vectors-only
	python3 ../../tools/test-c-cli-signals.py
