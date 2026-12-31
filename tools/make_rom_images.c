/* make_rom_images.c -- write samples/MONITOR1500.ROM and
 * samples/CGROM1500.ROM: the bundled compatible monitor ROM
 * (IPL 4KB + extension 6KB, 10240 bytes) with all runtime
 * compatibility patches applied, and the bundled character
 * ROM (4096 bytes), standalone for other emulators.
 *
 * Build and run from the tree root:
 *   cc -std=c99 -Iinclude tools/make_rom_images.c \
 *      src/mz1500.c src/z80.c src/pit8253.c \
 *      src/rom_data.c src/basic_data.c -lm -o /tmp/make_rom_images
 *   /tmp/make_rom_images
 * Run this after any change to the bundled-monitor patches in
 * src/mz1500.c or to src/rom_data.c, so the shipped ROM images
 * cannot go stale against the core's built-in ROMs.
 *
 * Provenance: clean-room ROMs from MZ-2K Player (MIT License,
 * see LICENSE.mzplayer) plus Muze compatibility patches.
 * No Sharp ROM data is included. */
#include <stdio.h>
#include <stdlib.h>
#include "mz1500.h"

static int write_file(const char *path, const uint8_t *data, size_t len) {
  FILE *f = fopen(path, "wb");
  if (!f) { perror(path); return 1; }
  if (fwrite(data, 1, len, f) != len) { perror(path); fclose(f); return 1; }
  fclose(f);
  printf("%s: %zu bytes\n", path, len);
  return 0;
}

int main(void) {
  static uint8_t monitor[10240], cgrom[4096];
  mz1500_t *m = mz1500_create();
  int rc;
  if (!m) { fprintf(stderr, "mz1500_create failed\n"); return 1; }
  if (mz1500_get_rom(m, monitor, cgrom) != MZ1500_OK) return 1;
  mz1500_destroy(m);
  rc = write_file("samples/MONITOR1500.ROM", monitor, sizeof(monitor));
  rc |= write_file("samples/CGROM1500.ROM", cgrom, sizeof(cgrom));
  return rc;
}
