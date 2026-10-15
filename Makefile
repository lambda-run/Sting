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

.PHONY: all test install clean FORCE
all: bin/sting bin/sting-auth

bin/sting: $(OBJ)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# The helper and unchanged full native addon are installed together next to
# sting; no Bun, omp or node_modules are needed at runtime.
bin/sting-auth: FORCE
	@mkdir -p $(@D)
	./authengine/build.sh --output $@

install: all
	install -d "$(DESTDIR)$(BINDIR)"
	install -m 0755 bin/sting bin/sting-auth "$(DESTDIR)$(BINDIR)/"
	install -m 0644 bin/pi_natives.linux-x64-baseline.node bin/sting-auth.provenance.json "$(DESTDIR)$(BINDIR)/"

FORCE:

build/obj/%.o: src/%.c $(wildcard include/sting/*.h) $(shell find src -name '*.h')
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

# The version macro is consumed by main.c. A changed release/version override
# must invalidate that object even when no C source timestamp changed.
build/gen/version: FORCE
	@mkdir -p $(@D)
	@tmp=$@.$$$$; trap 'rm -f "$$tmp"' EXIT; printf '%s\n' '$(VERSION)' > "$$tmp"; \
		if ! cmp -s "$$tmp" "$@"; then mv -f "$$tmp" "$@"; fi
build/obj/main.o: build/gen/version

# spec/sting.bash is embedded verbatim (spec/shell.md) through one generated
# header; src/shell.c includes it.
build/gen/sting_bash.h: spec/sting.bash
	@mkdir -p $(@D)
	{ echo 'static const unsigned char sting_bash[] = {'; od -An -v -tx1 $< | sed 's/\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '};'; } > $@
build/obj/shell.o: build/gen/sting_bash.h
build/obj/shell.o: CFLAGS += -Ibuild/gen

# spec/default-config.toml is embedded verbatim (spec/config.md); src/config.c
# includes it.
build/gen/default_config.h: spec/default-config.toml
	@mkdir -p $(@D)
	{ echo 'const unsigned char st_config_default_toml[] = {'; od -An -v -tx1 $< | sed 's/\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '};'; } > $@
build/obj/config.o: build/gen/default_config.h
build/obj/config.o: CFLAGS += -Ibuild/gen

# spec/keys/alpine/<arch>/*.rsa.pub are embedded (spec/env.md section 3.1),
# sorted by path; src/alpine_index.c includes them.
ALPINE_KEYS := $(sort $(wildcard spec/keys/alpine/*/*.rsa.pub))
build/gen/alpine_keys.h: $(ALPINE_KEYS)
	@mkdir -p $(@D)
	{ i=0; for f in $^; do echo "static const char alpine_key$$i[] = {"; od -An -v -tx1 $$f | sed 's/\([0-9a-f][0-9a-f]\)/0x\1,/g'; echo '0};'; i=$$((i+1)); done; \
	  echo 'static const alp_key alpine_keys[] = {'; i=0; for f in $^; do a=$${f#spec/keys/alpine/}; \
	  echo "{\"$${a%%/*}\", \"$${a#*/}\", alpine_key$$i, sizeof alpine_key$$i - 1},"; i=$$((i+1)); done; echo '};'; } > $@
build/obj/alpine_index.o: build/gen/alpine_keys.h
build/obj/alpine_index.o: CFLAGS += -Ibuild/gen

build/tests/%: tests/%.c $(LIBOBJ) $(wildcard tests/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c %.o,$^) $(LDLIBS)

# Lifecycle CLI tests execute the real dispatch binary with an isolated helper.
build/tests/test_auth: bin/sting

# Tests run from the repo root so they can read spec/vectors/.
test: $(TESTS) bin/sting bin/sting-auth
	@set -e; for t in $(TESTS); do echo "== $$t"; ./$$t; done

clean:
	rm -rf build bin
