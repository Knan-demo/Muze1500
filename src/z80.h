/* z80.h -- Z80 core, translated from mzplayer js/z80.js (MIT,
 * Copyright (c) 2026 nezipop; see LICENSE.mzplayer).
 * Complete core: documented + undocumented instructions/flags, MEMPTR,
 * R/I, IM 0/1/2, NMI.  t = T states since power on; during an I/O
 * access t is the time of the access.  step() runs one instruction
 * (or one HALT cycle). */
#ifndef MZ1500_Z80_H
#define MZ1500_Z80_H
#include <stdint.h>

typedef struct z80 {
  void *ctx;
  /* Optional direct-RAM fast path (machine sets it; NULL = all
   * accesses via rd/wr).  Reads in 1000h-CFFFh and writes below
   * D000h are plain RAM in the MZ-1500 map, and going through
   * the function pointers for every opcode/data byte was a
   * large share of frame time on the PSP-1000 (2026-12-19).
   * The machine must restore this pointer after state load. */
  uint8_t *ram;
  uint8_t (*rd)(void *ctx, uint16_t a);
  void (*wr)(void *ctx, uint16_t a, uint8_t v);
  uint8_t (*inp)(void *ctx, uint16_t port);
  void (*outp)(void *ctx, uint16_t port, uint8_t v);
  void (*onreti)(void *ctx); /* may be NULL */
  int64_t t;
  uint16_t pc, sp, ix, iy, wz, ipc;
  int64_t t0;
  int acc, wacc, in_data, i_int;
  uint8_t a, f, b, c, d, e, h, l;
  uint8_t a_, f_, b_, c_, d_, e_, h_, l_;
  uint8_t i, r, iff1, iff2, im;
  int halted, ei_delay, int_line, nmi_pending;
  uint8_t int_data;
} z80_t;

void z80_init(z80_t *s, void *ctx,
              uint8_t (*rd)(void *, uint16_t), void (*wr)(void *, uint16_t, uint8_t),
              uint8_t (*inp)(void *, uint16_t), void (*outp)(void *, uint16_t, uint8_t));
void z80_reset(z80_t *s);
/* v < 0 releases the INT line; otherwise v is the data byte (IM 0/2). */
void z80_irq(z80_t *s, int v);
void z80_nmi(z80_t *s);
void z80_step(z80_t *s);
/* Interrupt acceptance, exposed so the machine can wrap it (PIO line
 * release in mz1500.c, as mzplayer's MZ1500 constructor does). */
void z80_take_int(z80_t *s);

#endif
