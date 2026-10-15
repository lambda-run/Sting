# Sting (C). Every src/**/*.c is part of the binary; every tests/test_*.c is
# a standalone test program linked against the same objects (minus main.o).
CC ?= cc
VERSION ?= $(shell git describe --always --dirty 2>/dev/null || echo dev)
CFLAGS ?= -O2 -g
CFLAGS += -std=c17 -D_GNU_SOURCE -Wall -Wextra -Wshadow -Wno-unused-parameter -Iinclude -Isrc -DSTING_VERSION='"$(VERSION)"'
LDLIBS += -ldl
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DESTDIR ?=

SRC := $(shell find src -name '*.c' | sort)
OBJ := $(SRC:src/%.c=build/obj/%.o)
LIBOBJ := $(filter-out build/obj/main.o,$(OBJ))
TESTS := $(patsubst tests/%.c,build/tests/%,$(wildcard tests/test_*.c))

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
	install -m 0644 ../../bin/pi_natives.linux-x64-baseline.node ../../bin/sting-auth.provenance.json bin/

install: all
	install -d "$(DESTDIR)$(BINDIR)"
	install -m 0755 bin/sting bin/sting-auth "$(DESTDIR)$(BINDIR)/"
	install -m 0644 bin/pi_natives.linux-x64-baseline.node bin/sting-auth.provenance.json "$(DESTDIR)$(BINDIR)/"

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
test: auth-helper $(TESTS) bin/sting
	@set -e; for t in $(TESTS); do echo "== $$t"; ./$$t; done

clean:
	rm -rf build bin

.PHONY: conformance
conformance: auth-helper bin/sting $(addprefix build/tests/test_,classify bash_corpus types agent config alpine nix store cgroup)
	@set -e; for name in classify bash_corpus types config alpine nix store cgroup; do ./build/tests/test_$$name; done
	./build/tests/test_agent --vectors-only
