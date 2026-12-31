# MZ-1500 emulator core (P2).  Core: C99, no OS dependencies.
CC ?= cc
CFLAGS ?= -O2
CORE_CFLAGS = -std=c99 -Wall -Wextra -Iinclude

CORE_SRC = src/mz1500.c src/z80.c src/pit8253.c src/rom_data.c src/basic_data.c
CORE_OBJ = $(CORE_SRC:.c=.o)

# The test suite ships only in the internal tree.  The same
# Makefile serves both trees: when tests/ is absent (public
# tree), "all" builds just the library and "test" says so.
HAVE_TESTS := $(wildcard tests/test_p1.c)

ifeq ($(HAVE_TESTS),)
all: libmz1500.a
else
all: libmz1500.a tests/test_p1 tests/test_p2
endif

libmz1500.a: $(CORE_OBJ)
	$(AR) rcs $@ $(CORE_OBJ)

src/%.o: src/%.c include/mz1500.h src/z80.h src/pit8253.h src/rom_data.h src/basic_data.h
	$(CC) $(CFLAGS) $(CORE_CFLAGS) -c $< -o $@

tests/test_p1: tests/test_p1.c libmz1500.a include/mz1500.h
	$(CC) $(CFLAGS) $(CORE_CFLAGS) tests/test_p1.c -L. -lmz1500 -o $@

tests/test_p2: tests/test_p2.c libmz1500.a include/mz1500.h
	$(CC) $(CFLAGS) $(CORE_CFLAGS) tests/test_p2.c -L. -lmz1500 -lm -o $@

ifeq ($(HAVE_TESTS),)
test:
	@echo "test suite is not included in this tree; library build only"
else
test: tests/test_p1 tests/test_p2
	./tests/test_p1
	./tests/test_p2
endif

clean:
	rm -f $(CORE_OBJ) libmz1500.a tests/test_p1 tests/test_p2
	$(MAKE) -C frontends/libretro clean

.PHONY: all test clean
