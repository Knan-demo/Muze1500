/* pit8253.c -- translated from mzplayer js/pit8253.js (MIT,
 * Copyright (c) 2026 nezipop; see LICENSE.mzplayer). */
#include "pit8253.h"
#include <string.h>

void pit8253_init(pit8253_t *p, void *ctx, void (*onout)(void *, int, int)) {
  int i;
  memset(p, 0, sizeof(*p));
  for (i = 0; i < 3; i++) {
    pit_counter_t *k = &p->c[i];
    k->mode = 0; k->rl = 3; k->bcd = 0;
    k->cr = 0; k->ce = 0; k->ol = 0; k->latched = 0;
    k->rlow = 1; k->wlow = 1; k->out = 1; k->gate = 1;
    k->state = 0; k->strobe = 0; k->ph = 0;
  }
  p->ctx = ctx;
  p->onout = onout;
}

void pit8253_set_out(pit8253_t *p, int n, int v) {
  pit_counter_t *k = &p->c[n];
  if (k->out == v) return;
  k->out = v;
  if (p->onout) p->onout(p->ctx, n, v);
}

static void loaded(pit8253_t *p, int n) {
  pit_counter_t *k = &p->c[n];
  switch (k->mode) {
    case 0: pit8253_set_out(p, n, 0); k->state = 1; break;
    case 1: case 5: if (k->state == 0) k->state = 3; break;
    case 2: case 3: if (k->state == 0) k->state = 1; break;
    case 4: k->state = 1; break;
    default: break;
  }
}

void pit8253_write(pit8253_t *p, int port, uint8_t v) {
  pit_counter_t *k;
  if (port == 3) {
    int n = v >> 6, rl;
    if (n == 3) return;
    k = &p->c[n];
    rl = (v >> 4) & 3;
    if (rl == 0) { if (!k->latched) { k->ol = k->ce; k->latched = 1; } return; }
    k->rl = rl;
    k->mode = (v >> 1) & 7;
    if (k->mode > 5) k->mode -= 4;
    k->bcd = v & 1;
    k->latched = 0; k->rlow = 1; k->wlow = 1; k->state = 0; k->strobe = 0;
    pit8253_set_out(p, n, k->mode != 0);
    return;
  }
  k = &p->c[port];
  if (k->rl == 1) k->cr = v;
  else if (k->rl == 2) k->cr = (uint16_t)(v << 8);
  else {
    if (k->wlow) {
      k->cr = (uint16_t)((k->cr & 0xff00) | v);
      k->wlow = 0;
      if (k->mode == 0) { pit8253_set_out(p, port, 0); k->state = 0; }
      return;
    }
    k->cr = (uint16_t)((k->cr & 0x00ff) | (v << 8));
    k->wlow = 1;
  }
  loaded(p, port);
}

uint8_t pit8253_read(pit8253_t *p, int port) {
  pit_counter_t *k;
  uint16_t val;
  if (port == 3) return 0xff;
  k = &p->c[port];
  val = k->latched ? k->ol : k->ce;
  if (k->rl == 1) { k->latched = 0; return (uint8_t)(val & 0xff); }
  if (k->rl == 2) { k->latched = 0; return (uint8_t)(val >> 8); }
  if (k->rlow) { k->rlow = 0; return (uint8_t)(val & 0xff); }
  k->rlow = 1; k->latched = 0;
  return (uint8_t)(val >> 8);
}

void pit8253_set_gate(pit8253_t *p, int n, int v) {
  pit_counter_t *k = &p->c[n];
  if (k->gate == v) return;
  k->gate = v;
  if (v) {
    if (k->mode == 1 || k->mode == 5) { if (k->state != 0) k->state = 1; }
    else if (k->mode == 2 || k->mode == 3) { if (k->state != 0) k->state = 1; }
  } else if (k->mode == 2 || k->mode == 3) pit8253_set_out(p, n, 1);
}

static void dec(pit_counter_t *k, int by) {
  int v = 0, m = 1, x, b = 0, i;
  if (!k->bcd) { k->ce = (uint16_t)(k->ce - by); return; }
  x = k->ce;
  for (i = 0; i < 4; i++) { b += ((x >> (4 * i)) & 15) * m; m *= 10; }
  b = (b - by + 10000) % 10000;
  for (i = 0; i < 4; i++) { v |= (b % 10) << (4 * i); b /= 10; }
  k->ce = (uint16_t)v;
}

void pit8253_clock(pit8253_t *p, int n) {
  pit_counter_t *k = &p->c[n];
  if (k->state == 0 || k->state == 3) return;
  switch (k->mode) {
    case 0:
      if (k->state == 1) { k->ce = k->cr; k->state = 2; return; }
      if (!k->gate) return;
      dec(k, 1);
      if (k->ce == 0) pit8253_set_out(p, n, 1);
      return;
    case 1:
      if (k->state == 1) { k->ce = k->cr; k->state = 2; pit8253_set_out(p, n, 0); return; }
      dec(k, 1);
      if (k->ce == 0) pit8253_set_out(p, n, 1);
      return;
    case 2:
      if (!k->gate) return;
      if (k->state == 1) { k->ce = k->cr; k->state = 2; pit8253_set_out(p, n, 1); return; }
      dec(k, 1);
      if (k->ce == 1) pit8253_set_out(p, n, 0);
      else if (k->ce == 0) { k->ce = k->cr; pit8253_set_out(p, n, 1); }
      return;
    case 3: {
      int nn = k->cr ? k->cr : 0x10000;
      if (!k->gate) return;
      if (k->state == 1) {
        k->ce = (uint16_t)(k->cr & 0xfffe);
        k->ph = (nn + 1) >> 1;
        k->state = 2;
        pit8253_set_out(p, n, 1);
        return;
      }
      k->ce = (uint16_t)(k->ce - 2);
      if (--k->ph <= 0) {
        int hi = !k->out;
        pit8253_set_out(p, n, hi);
        k->ph = hi ? (nn + 1) >> 1 : nn >> 1;
        k->ce = (uint16_t)(k->cr & 0xfffe);
      }
      return;
    }
    case 4: case 5:
      if (k->strobe) { k->strobe = 0; pit8253_set_out(p, n, 1); }
      if (k->state == 1) { k->ce = k->cr; k->state = 2; return; }
      if (k->mode == 4 && !k->gate) return;
      dec(k, 1);
      if (k->ce == 0 && k->state == 2) {
        pit8253_set_out(p, n, 0);
        k->strobe = 1;
        k->state = k->mode == 4 ? 4 : 3;
      }
      return;
    default:
      return;
  }
}
