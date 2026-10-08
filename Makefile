# Sting (C). Every src/**/*.c is part of the binary; every tests/test_*.c is
# a standalone test program linked against the same objects (minus main.o).
CC ?= cc
VERSION ?= $(shell git describe --always --dirty 2>/dev/null || echo dev)
CFLAGS ?= -O2 -g
CFLAGS += -std=c17 -D_GNU_SOURCE -Wall -Wextra -Wshadow -Wno-unused-parameter -Iinclude -Isrc -DSTING_VERSION='"$(VERSION)"'
LDLIBS += -ldl

SRC := $(shell find src -name '*.c' | sort)
OBJ := $(SRC:src/%.c=build/obj/%.o)
LIBOBJ := $(filter-out build/obj/main.o,$(OBJ))
TESTS := $(patsubst tests/%.c,build/tests/%,$(wildcard tests/test_*.c))

.PHONY: all test clean
all: bin/sting

bin/sting: $(OBJ)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

build/obj/%.o: src/%.c $(wildcard include/sting/*.h) $(shell find src -name '*.h')
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

build/tests/%: tests/%.c $(LIBOBJ)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# Tests run from the repo root so they can read spec/vectors/.
test: $(TESTS) bin/sting
	@set -e; for t in $(TESTS); do echo "== $$t"; ./$$t; done

clean:
	rm -rf build bin
