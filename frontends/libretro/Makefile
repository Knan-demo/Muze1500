# MZ-1500 (Muze1500) libretro core build.
#   make                        -> mz1500_libretro.so (host)
#   make CC=aarch64-linux-gnu-gcc   (64-bit ARM devices; NOT RG40XX H stock)
#   make CC=arm-linux-gnueabihf-gcc (32-bit ARM; RG40XX H stock / RetroPie)
# PSP: RetroArch PSP cores are statically linked into the frontend;
# a .so cannot be dropped in -- see README.md.
CC ?= cc
CFLAGS ?= -O2
CORE_DIR := ../..
SOURCES := libretro.c \
  $(CORE_DIR)/src/mz1500.c $(CORE_DIR)/src/z80.c \
  $(CORE_DIR)/src/pit8253.c $(CORE_DIR)/src/rom_data.c \
  $(CORE_DIR)/src/basic_data.c
TARGET := mz1500_libretro.so

all: $(TARGET)

$(TARGET): $(SOURCES) libretro.h $(CORE_DIR)/include/mz1500.h
	$(CC) $(CFLAGS) -std=c99 -Wall -Wextra -fPIC -shared \
	  -I. -I$(CORE_DIR)/include $(SOURCES) -o $@

test_harness: test_harness.c libretro.h
	$(CC) $(CFLAGS) -std=c99 -Wall -Wextra -I. test_harness.c -o $@ -ldl

# Headless verification (no RetroArch): two-stage load via disk
# control.  The harness ships only in the internal tree; the same
# Makefile serves both trees, and in the public tree "test" only
# reports that the harness is not included.
TEST_CONTENT_DIR ?= $(CORE_DIR)/../test_content
ifeq ($(wildcard test_harness.c),)
test: $(TARGET)
	@echo "test harness is not included in this tree; core build only"
else
test: $(TARGET) test_harness
	./test_harness ./$(TARGET) $(TEST_CONTENT_DIR)
endif

clean:
	rm -f $(TARGET) mz1500_libretro_arm64.so mz1500_libretro_armhf.so test_harness
.PHONY: all test clean
