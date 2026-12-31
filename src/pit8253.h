/* pit8253.h -- Intel 8253 timer, translated from mzplayer
 * js/pit8253.js (MIT, Copyright (c) 2026 nezipop; see LICENSE.mzplayer).
 * 3 counters, modes 0-5, binary/BCD, LSB/MSB/both, latch.
 * Driven clock by clock: pit8253_clock(n) gives counter n one CLK pulse. */
#ifndef MZ1500_PIT8253_H
#define MZ1500_PIT8253_H
#include <stdint.h>

typedef struct {
  int mode, rl, bcd;
  uint16_t cr; /* count register (what the CPU wrote) */
  uint16_t ce; /* counting element */
  uint16_t ol;
  int latched, rlow, wlow, out, gate, state, strobe;
  int ph; /* mode 3: clocks left in this half */
} pit_counter_t;

typedef struct pit8253 {
  pit_counter_t c[3];
  void *ctx;
  void (*onout)(void *ctx, int n, int level); /* OUT pin changed; may be NULL */
} pit8253_t;

void pit8253_init(pit8253_t *p, void *ctx, void (*onout)(void *, int, int));
void pit8253_set_out(pit8253_t *p, int n, int v);
void pit8253_write(pit8253_t *p, int port, uint8_t v); /* port 0..3 */
uint8_t pit8253_read(pit8253_t *p, int port);
void pit8253_set_gate(pit8253_t *p, int n, int v);
void pit8253_clock(pit8253_t *p, int n);

#endif
