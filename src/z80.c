/* z80.c -- translated from mzplayer js/z80.js (MIT,
 * Copyright (c) 2026 nezipop; see LICENSE.mzplayer). */
#include "z80.h"
#include <string.h>

enum { FC = 1, FN = 2, FP = 4, FX = 8, FH = 16, FY = 32, FZ = 64, FS = 128 };

static int par_of(int i) {
  int p = i;
  p ^= p >> 4; p ^= p >> 2; p ^= p >> 1;
  return (p & 1) ? 0 : FP;
}
static int sz_of(int i) { return (i & (FS | FY | FX)) | (i == 0 ? FZ : 0); }
static int szp_of(int i) { return sz_of(i) | par_of(i); }

/* base T states of the unprefixed instructions (conditional ones:
 * the "not taken" time; extra is added in code) */
static const uint8_t cyc[256] = {
  4,10,7,6,4,4,7,4, 4,11,7,6,4,4,7,4,
  8,10,7,6,4,4,7,4, 12,11,7,6,4,4,7,4,
  7,10,16,6,4,4,7,4, 7,11,16,6,4,4,7,4,
  7,10,13,6,11,11,10,4, 7,11,13,6,4,4,7,4,
  4,4,4,4,4,4,7,4, 4,4,4,4,4,4,7,4,
  4,4,4,4,4,4,7,4, 4,4,4,4,4,4,7,4,
  4,4,4,4,4,4,7,4, 4,4,4,4,4,4,7,4,
  7,7,7,7,7,7,4,7, 4,4,4,4,4,4,7,4,
  4,4,4,4,4,4,7,4, 4,4,4,4,4,4,7,4,
  4,4,4,4,4,4,7,4, 4,4,4,4,4,4,7,4,
  4,4,4,4,4,4,7,4, 4,4,4,4,4,4,7,4,
  4,4,4,4,4,4,7,4, 4,4,4,4,4,4,7,4,
  5,10,10,10,10,11,7,11, 5,10,10,0,10,17,7,11,
  5,10,10,11,10,11,7,11, 5,4,10,11,10,0,7,11,
  5,10,10,19,10,11,7,11, 5,4,10,4,10,0,7,11,
  5,10,10,4,10,11,7,11, 5,6,10,4,10,0,7,11
};

void z80_init(z80_t *s, void *ctx,
              uint8_t (*rd)(void *, uint16_t), void (*wr)(void *, uint16_t, uint8_t),
              uint8_t (*inp)(void *, uint16_t), void (*outp)(void *, uint16_t, uint8_t)) {
  memset(s, 0, sizeof(*s));
  s->ctx = ctx; s->rd = rd; s->wr = wr; s->inp = inp; s->outp = outp;
  s->t = 0; s->ipc = 0; s->t0 = 0; s->acc = 0; s->wacc = 0;
  s->in_data = 0; s->i_int = 1;
  z80_reset(s);
  s->a = s->f = s->b = s->c = s->d = s->e = s->h = s->l = 0;
  s->a_ = s->f_ = s->b_ = s->c_ = s->d_ = s->e_ = s->h_ = s->l_ = 0;
  s->ix = s->iy = 0; s->sp = 0;
}

void z80_reset(z80_t *s) {
  s->pc = 0; s->i = 0; s->r = 0; s->iff1 = 0; s->iff2 = 0; s->im = 0;
  s->halted = 0; s->wz = 0; s->ei_delay = 0;
  s->int_line = 0; s->int_data = 0xff; s->nmi_pending = 0;
  s->a = 0xff; s->f = 0xff; s->sp = 0xffff;
}

void z80_irq(z80_t *s, int v) {
  if (v < 0) s->int_line = 0;
  else { s->int_line = 1; s->int_data = (uint8_t)(v & 0xff); }
}
void z80_nmi(z80_t *s) { s->nmi_pending = 1; }

static uint8_t rb(z80_t *s, uint16_t a) {
  uint8_t v;
  s->acc++;
  if (s->ram && a >= 0x1000 && a < 0xd000) return s->ram[a];
  s->in_data = 1;
  v = s->rd(s->ctx, a);
  s->in_data = 0;
  return v;
}
static void wb(z80_t *s, uint16_t a, uint8_t v) {
  s->acc++;
  if (s->ram && a < 0xd000) { s->ram[a] = v; return; }
  s->in_data = 1;
  s->wr(s->ctx, a, v);
  s->in_data = 0;
}
static uint16_t rw(z80_t *s, uint16_t a) {
  return (uint16_t)(rb(s, a) | (rb(s, (uint16_t)(a + 1)) << 8));
}
static void ww(z80_t *s, uint16_t a, uint16_t v) {
  wb(s, a, (uint8_t)v);
  wb(s, (uint16_t)(a + 1), (uint8_t)(v >> 8));
}
static uint8_t fetch(z80_t *s) {
  uint16_t pc = s->pc;
  uint8_t v = (s->ram && pc >= 0x1000 && pc < 0xd000)
                ? s->ram[pc] : s->rd(s->ctx, pc);
  s->pc = (uint16_t)(pc + 1);
  return v;
}
static uint8_t fop(z80_t *s) {
  uint16_t pc = s->pc;
  uint8_t v;
  s->r = (uint8_t)((s->r & 0x80) | ((s->r + 1) & 0x7f));
  v = (s->ram && pc >= 0x1000 && pc < 0xd000)
        ? s->ram[pc] : s->rd(s->ctx, pc);
  s->pc = (uint16_t)(pc + 1);
  return v;
}
static uint16_t fw(z80_t *s) {
  uint8_t lo = fetch(s);
  return (uint16_t)(lo | (fetch(s) << 8));
}
static int fd(z80_t *s) {
  int d = fetch(s);
  return d > 127 ? d - 256 : d;
}
static void push(z80_t *s, uint16_t v) {
  s->sp = (uint16_t)(s->sp - 1); wb(s, s->sp, (uint8_t)(v >> 8));
  s->sp = (uint16_t)(s->sp - 1); wb(s, s->sp, (uint8_t)v);
}
static uint16_t pop(z80_t *s) {
  uint16_t v = rw(s, s->sp);
  s->sp = (uint16_t)(s->sp + 2);
  return v;
}
static uint16_t hl_of(const z80_t *s) { return (uint16_t)((s->h << 8) | s->l); }
static void set_hl(z80_t *s, uint16_t v) { s->h = (uint8_t)(v >> 8); s->l = (uint8_t)v; }
static uint16_t de_of(const z80_t *s) { return (uint16_t)((s->d << 8) | s->e); }
static uint16_t bc_of(const z80_t *s) { return (uint16_t)((s->b << 8) | s->c); }
static void set_bc(z80_t *s, uint16_t v) { s->b = (uint8_t)(v >> 8); s->c = (uint8_t)v; }

/* ---- 8-bit arithmetic ---- */
static uint8_t add8(z80_t *s, int a, int b, int c) {
  int r = a + b + c, rr = r & 0xff;
  s->f = (uint8_t)(sz_of(rr) | ((a ^ b ^ rr) & FH) |
                   (((a ^ ~b) & (a ^ rr) & 0x80) ? FP : 0) | (r > 0xff ? FC : 0));
  return (uint8_t)rr;
}
static uint8_t sub8(z80_t *s, int a, int b, int c) {
  int r = a - b - c, rr = r & 0xff;
  s->f = (uint8_t)(sz_of(rr) | ((a ^ b ^ rr) & FH) |
                   (((a ^ b) & (a ^ rr) & 0x80) ? FP : 0) | FN | (r < 0 ? FC : 0));
  return (uint8_t)rr;
}
static void alu(z80_t *s, int op, uint8_t v) {
  int a = s->a;
  switch (op) {
    case 0: s->a = add8(s, a, v, 0); break;
    case 1: s->a = add8(s, a, v, s->f & FC); break;
    case 2: s->a = sub8(s, a, v, 0); break;
    case 3: s->a = sub8(s, a, v, s->f & FC); break;
    case 4: s->a = (uint8_t)(a & v); s->f = (uint8_t)(szp_of(s->a) | FH); break;
    case 5: s->a = (uint8_t)(a ^ v); s->f = szp_of(s->a); break;
    case 6: s->a = (uint8_t)(a | v); s->f = szp_of(s->a); break;
    default:
      sub8(s, a, v, 0);
      s->f = (uint8_t)((s->f & ~(FX | FY)) | (v & (FX | FY)));
      break;
  }
}
static uint8_t inc8(z80_t *s, int v) {
  int r = (v + 1) & 0xff;
  s->f = (uint8_t)((s->f & FC) | sz_of(r) | ((v ^ r) & FH) | (v == 0x7f ? FP : 0));
  return (uint8_t)r;
}
static uint8_t dec8(z80_t *s, int v) {
  int r = (v - 1) & 0xff;
  s->f = (uint8_t)((s->f & FC) | sz_of(r) | ((v ^ r) & FH) | (v == 0x80 ? FP : 0) | FN);
  return (uint8_t)r;
}
/* ---- 16-bit arithmetic ---- */
static uint16_t add16(z80_t *s, int a, int b) {
  int r = a + b;
  s->f = (uint8_t)((s->f & (FS | FZ | FP)) | (((a ^ b ^ r) >> 8) & FH) |
                   ((r >> 8) & (FX | FY)) | (r > 0xffff ? FC : 0));
  s->wz = (uint16_t)(a + 1);
  return (uint16_t)r;
}
static void adc16(z80_t *s, int b) {
  int a = hl_of(s), r = a + b + (s->f & FC), rr = r & 0xffff;
  s->f = (uint8_t)(((rr >> 8) & (FS | FX | FY)) | (rr == 0 ? FZ : 0) |
                   (((a ^ b ^ rr) >> 8) & FH) |
                   (((a ^ ~b) & (a ^ rr) & 0x8000) ? FP : 0) | (r > 0xffff ? FC : 0));
  s->wz = (uint16_t)(a + 1);
  set_hl(s, (uint16_t)rr);
}
static void sbc16(z80_t *s, int b) {
  int a = hl_of(s), r = a - b - (s->f & FC), rr = r & 0xffff;
  s->f = (uint8_t)(((rr >> 8) & (FS | FX | FY)) | (rr == 0 ? FZ : 0) |
                   (((a ^ b ^ rr) >> 8) & FH) |
                   (((a ^ b) & (a ^ rr) & 0x8000) ? FP : 0) | FN | (r < 0 ? FC : 0));
  s->wz = (uint16_t)(a + 1);
  set_hl(s, (uint16_t)rr);
}
/* ---- rotates and shifts (CB) ---- */
static uint8_t rot(z80_t *s, int y, int v) {
  int c, r;
  switch (y) {
    case 0: c = v >> 7; r = ((v << 1) | c) & 0xff; break;
    case 1: c = v & 1; r = (v >> 1) | (c << 7); break;
    case 2: c = v >> 7; r = ((v << 1) | (s->f & FC)) & 0xff; break;
    case 3: c = v & 1; r = (v >> 1) | ((s->f & FC) << 7); break;
    case 4: c = v >> 7; r = (v << 1) & 0xff; break;
    case 5: c = v & 1; r = (v >> 1) | (v & 0x80); break;
    case 6: c = v >> 7; r = ((v << 1) | 1) & 0xff; break;
    default: c = v & 1; r = v >> 1; break;
  }
  s->f = (uint8_t)(szp_of(r) | c);
  return (uint8_t)r;
}
static void bit_op(z80_t *s, int y, int v, int xy) {
  int b = v & (1 << y);
  s->f = (uint8_t)((s->f & FC) | FH | (b ? 0 : (FZ | FP)) | (b & FS) | (xy & (FX | FY)));
}
static void daa(z80_t *s) {
  int a = s->a, f = s->f, corr = 0, c = f & FC, r, h;
  if ((f & FH) || (a & 0x0f) > 9) corr |= 0x06;
  if (c || a > 0x99) { corr |= 0x60; c = FC; }
  if (f & FN) { r = (a - corr) & 0xff; h = (f & FH) && (a & 0x0f) < 6 ? FH : 0; }
  else { r = (a + corr) & 0xff; h = (a & 0x0f) > 9 ? FH : 0; }
  s->a = (uint8_t)r;
  s->f = (uint8_t)(szp_of(r) | h | (f & FN) | c);
}
static int cond(const z80_t *s, int i) {
  int f = s->f;
  switch (i) {
    case 0: return !(f & FZ);
    case 1: return !!(f & FZ);
    case 2: return !(f & FC);
    case 3: return !!(f & FC);
    case 4: return !(f & FP);
    case 5: return !!(f & FP);
    case 6: return !(f & FS);
    default: return !!(f & FS);
  }
}
/* px: 0 = HL, 1 = IX, 2 = IY */
static uint8_t getr(const z80_t *s, int i, int px) {
  switch (i) {
    case 0: return s->b;
    case 1: return s->c;
    case 2: return s->d;
    case 3: return s->e;
    case 4: return (uint8_t)(px == 1 ? s->ix >> 8 : px == 2 ? s->iy >> 8 : s->h);
    case 5: return (uint8_t)(px == 1 ? s->ix & 0xff : px == 2 ? s->iy & 0xff : s->l);
    default: return s->a;
  }
}
static void setr(z80_t *s, int i, int v, int px) {
  v &= 0xff;
  switch (i) {
    case 0: s->b = (uint8_t)v; break;
    case 1: s->c = (uint8_t)v; break;
    case 2: s->d = (uint8_t)v; break;
    case 3: s->e = (uint8_t)v; break;
    case 4:
      if (px == 1) s->ix = (uint16_t)((s->ix & 0xff) | (v << 8));
      else if (px == 2) s->iy = (uint16_t)((s->iy & 0xff) | (v << 8));
      else s->h = (uint8_t)v;
      break;
    case 5:
      if (px == 1) s->ix = (uint16_t)((s->ix & 0xff00) | v);
      else if (px == 2) s->iy = (uint16_t)((s->iy & 0xff00) | v);
      else s->l = (uint8_t)v;
      break;
    default: s->a = (uint8_t)v; break;
  }
}
static uint16_t getrp(const z80_t *s, int i, int px) {
  if (i == 0) return bc_of(s);
  if (i == 1) return de_of(s);
  if (i == 2) return px == 1 ? s->ix : px == 2 ? s->iy : hl_of(s);
  return s->sp;
}
static void setrp(z80_t *s, int i, uint16_t v, int px) {
  if (i == 0) set_bc(s, v);
  else if (i == 1) { s->d = (uint8_t)(v >> 8); s->e = (uint8_t)v; }
  else if (i == 2) {
    if (px == 1) s->ix = v;
    else if (px == 2) s->iy = v;
    else set_hl(s, v);
  } else s->sp = v;
}
static uint16_t maddr(z80_t *s, int px) {
  int d;
  uint16_t a;
  if (px == 0) return hl_of(s);
  d = fd(s);
  a = (uint16_t)((px == 1 ? s->ix : s->iy) + d);
  s->wz = a;
  s->t += 8;
  return a;
}

static void take_nmi(z80_t *s) {
  s->nmi_pending = 0;
  s->halted = 0;
  s->r = (uint8_t)((s->r & 0x80) | ((s->r + 1) & 0x7f));
  s->iff1 = 0;
  push(s, s->pc);
  s->pc = 0x66; s->wz = 0x66;
  s->t += 11;
}

void z80_take_int(z80_t *s) {
  s->halted = 0;
  s->r = (uint8_t)((s->r & 0x80) | ((s->r + 1) & 0x7f));
  s->iff1 = s->iff2 = 0;
  if (s->im == 2) {
    uint16_t v;
    push(s, s->pc);
    v = (uint16_t)((s->i << 8) | s->int_data);
    s->pc = rw(s, v);
    s->t += 19;
  } else if (s->im == 1) {
    push(s, s->pc); s->pc = 0x38; s->t += 13;
  } else {
    int d = s->int_data;
    push(s, s->pc);
    s->pc = (uint16_t)((d & 0xc7) == 0xc7 ? d & 0x38 : 0x38);
    s->t += 13;
  }
  s->wz = s->pc;
}

static void main_op(z80_t *s, int op, int px) {
  int x = op >> 6, y = (op >> 3) & 7, z = op & 7;
  if (x == 1) {
    if (op == 0x76) { s->halted = 1; return; }
    if (y == 6) { uint16_t a = maddr(s, px); wb(s, a, getr(s, z, 0)); return; }
    if (z == 6) { uint16_t a = maddr(s, px); setr(s, y, rb(s, a), 0); return; }
    setr(s, y, getr(s, z, px), px);
    return;
  }
  if (x == 2) {
    uint8_t v = z == 6 ? rb(s, maddr(s, px)) : getr(s, z, px);
    alu(s, y, v);
    return;
  }
  if (x == 0) {
    switch (z) {
      case 0:
        if (y == 0) return;
        if (y == 1) {
          uint8_t v = s->a; s->a = s->a_; s->a_ = v;
          v = s->f; s->f = s->f_; s->f_ = v;
          return;
        }
        if (y == 2) {
          int e = fd(s);
          s->b = (uint8_t)(s->b - 1);
          if (s->b) { s->pc = (uint16_t)(s->pc + e); s->wz = s->pc; s->t += 5; }
          return;
        }
        {
          int e = fd(s);
          if (y == 3 || cond(s, y - 4)) {
            s->pc = (uint16_t)(s->pc + e); s->wz = s->pc;
            if (y != 3) s->t += 5;
          }
        }
        return;
      case 1:
        if ((y & 1) == 0) { setrp(s, y >> 1, fw(s), px); return; }
        setrp(s, 2, add16(s, getrp(s, 2, px), getrp(s, y >> 1, px)), px);
        return;
      case 2:
        switch (y) {
          case 0: { uint16_t a = bc_of(s); wb(s, a, s->a); s->wz = (uint16_t)(((a + 1) & 0xff) | (s->a << 8)); return; }
          case 1: { uint16_t a = bc_of(s); s->a = rb(s, a); s->wz = (uint16_t)(a + 1); return; }
          case 2: { uint16_t a = de_of(s); wb(s, a, s->a); s->wz = (uint16_t)(((a + 1) & 0xff) | (s->a << 8)); return; }
          case 3: { uint16_t a = de_of(s); s->a = rb(s, a); s->wz = (uint16_t)(a + 1); return; }
          case 4: { uint16_t a = fw(s); ww(s, a, getrp(s, 2, px)); s->wz = (uint16_t)(a + 1); return; }
          case 5: { uint16_t a = fw(s); setrp(s, 2, rw(s, a), px); s->wz = (uint16_t)(a + 1); return; }
          case 6: { uint16_t a = fw(s); wb(s, a, s->a); s->wz = (uint16_t)(((a + 1) & 0xff) | (s->a << 8)); return; }
          default: { uint16_t a = fw(s); s->a = rb(s, a); s->wz = (uint16_t)(a + 1); return; }
        }
      case 3:
        setrp(s, y >> 1, (uint16_t)(getrp(s, y >> 1, px) + ((y & 1) == 0 ? 1 : -1)), px);
        return;
      case 4: case 5:
        if (y == 6) {
          uint16_t a = maddr(s, px);
          uint8_t v = rb(s, a);
          wb(s, a, z == 4 ? inc8(s, v) : dec8(s, v));
          return;
        }
        setr(s, y, z == 4 ? inc8(s, getr(s, y, px)) : dec8(s, getr(s, y, px)), px);
        return;
      case 6:
        if (y == 6) {
          uint16_t a;
          if (px) {
            int d = fd(s);
            a = (uint16_t)((px == 1 ? s->ix : s->iy) + d);
            s->wz = a; s->t += 5;
          } else a = hl_of(s);
          wb(s, a, fetch(s));
          return;
        }
        setr(s, y, fetch(s), px);
        return;
      default: {
        int a = s->a, f = s->f, r;
        switch (y) {
          case 0: r = ((a << 1) | (a >> 7)) & 0xff; s->f = (uint8_t)((f & (FS | FZ | FP)) | (r & (FX | FY)) | (a >> 7)); s->a = (uint8_t)r; return;
          case 1: r = (a >> 1) | ((a & 1) << 7); s->f = (uint8_t)((f & (FS | FZ | FP)) | (r & (FX | FY)) | (a & 1)); s->a = (uint8_t)r; return;
          case 2: r = ((a << 1) | (f & FC)) & 0xff; s->f = (uint8_t)((f & (FS | FZ | FP)) | (r & (FX | FY)) | (a >> 7)); s->a = (uint8_t)r; return;
          case 3: r = (a >> 1) | ((f & FC) << 7); s->f = (uint8_t)((f & (FS | FZ | FP)) | (r & (FX | FY)) | (a & 1)); s->a = (uint8_t)r; return;
          case 4: daa(s); return;
          case 5: s->a = (uint8_t)(a ^ 0xff); s->f = (uint8_t)((f & (FS | FZ | FP | FC)) | FH | FN | (s->a & (FX | FY))); return;
          case 6: s->f = (uint8_t)((f & (FS | FZ | FP)) | (a & (FX | FY)) | FC); return;
          default: s->f = (uint8_t)(((f & (FS | FZ | FP | FC)) | ((f & FC) << 4) | (a & (FX | FY))) ^ FC); return;
        }
      }
    }
  }
  /* x == 3 */
  switch (z) {
    case 0:
      if (cond(s, y)) { s->pc = pop(s); s->wz = s->pc; s->t += 6; }
      return;
    case 1:
      if ((y & 1) == 0) {
        int p = y >> 1;
        uint16_t v = pop(s);
        if (p == 3) { s->a = (uint8_t)(v >> 8); s->f = (uint8_t)v; }
        else setrp(s, p, v, px);
        return;
      }
      if (y == 1) { s->pc = pop(s); s->wz = s->pc; return; }
      if (y == 3) {
        uint8_t v;
        v = s->b; s->b = s->b_; s->b_ = v;
        v = s->c; s->c = s->c_; s->c_ = v;
        v = s->d; s->d = s->d_; s->d_ = v;
        v = s->e; s->e = s->e_; s->e_ = v;
        v = s->h; s->h = s->h_; s->h_ = v;
        v = s->l; s->l = s->l_; s->l_ = v;
        return;
      }
      if (y == 5) { s->pc = getrp(s, 2, px); return; }
      s->sp = getrp(s, 2, px);
      return;
    case 2: {
      uint16_t a = fw(s);
      s->wz = a;
      if (cond(s, y)) s->pc = a;
      return;
    }
    case 3:
      switch (y) {
        case 0: { uint16_t a = fw(s); s->pc = a; s->wz = a; return; }
        case 2: {
          int n = fetch(s);
          s->t -= 3;
          s->outp(s->ctx, (uint16_t)((s->a << 8) | n), s->a);
          s->t += 3;
          s->wz = (uint16_t)(((n + 1) & 0xff) | (s->a << 8));
          return;
        }
        case 3: {
          int n = fetch(s);
          uint16_t p = (uint16_t)((s->a << 8) | n);
          s->t -= 3;
          s->a = s->inp(s->ctx, p);
          s->t += 3;
          s->wz = (uint16_t)(p + 1);
          return;
        }
        case 4: {
          uint16_t v = rw(s, s->sp);
          ww(s, s->sp, getrp(s, 2, px));
          setrp(s, 2, v, px);
          s->wz = v;
          return;
        }
        case 5: {
          uint8_t v = s->d; s->d = s->h; s->h = v;
          v = s->e; s->e = s->l; s->l = v;
          return;
        }
        case 6: s->iff1 = s->iff2 = 0; return;
        default: s->iff1 = s->iff2 = 1; s->ei_delay = 1; return;
      }
    case 4: {
      uint16_t a = fw(s);
      s->wz = a;
      if (cond(s, y)) { push(s, s->pc); s->pc = a; s->t += 7; }
      return;
    }
    case 5:
      if ((y & 1) == 0) {
        int p = y >> 1;
        push(s, p == 3 ? (uint16_t)((s->a << 8) | s->f) : getrp(s, p, px));
        return;
      }
      { uint16_t a = fw(s); s->wz = a; push(s, s->pc); s->pc = a; return; }
    case 6: alu(s, y, fetch(s)); return;
    default: push(s, s->pc); s->pc = (uint16_t)(y * 8); s->wz = s->pc; return;
  }
}

static void cb_op(z80_t *s) {
  int op = fop(s), x = op >> 6, y = (op >> 3) & 7, z = op & 7;
  if (z == 6) {
    uint16_t a = hl_of(s);
    uint8_t v = rb(s, a);
    if (x == 1) { bit_op(s, y, v, s->wz >> 8); s->t += 12; return; }
    s->t += 15;
    wb(s, a, x == 0 ? rot(s, y, v) : x == 2 ? (uint8_t)(v & ~(1 << y)) : (uint8_t)(v | (1 << y)));
    return;
  }
  s->t += 8;
  {
    uint8_t v = getr(s, z, 0);
    if (x == 0) setr(s, z, rot(s, y, v), 0);
    else if (x == 1) bit_op(s, y, v, v);
    else if (x == 2) setr(s, z, v & ~(1 << y), 0);
    else setr(s, z, v | (1 << y), 0);
  }
}

static void cbx_op(z80_t *s, int px) {
  int d = fd(s), op = fetch(s);
  int x = op >> 6, y = (op >> 3) & 7, z = op & 7;
  uint16_t a = (uint16_t)((px == 1 ? s->ix : s->iy) + d);
  uint8_t v = rb(s, a), r;
  s->wz = a;
  if (x == 1) { bit_op(s, y, v, a >> 8); s->t += 16; return; }
  s->t += 19;
  r = x == 0 ? rot(s, y, v) : x == 2 ? (uint8_t)(v & ~(1 << y)) : (uint8_t)(v | (1 << y));
  wb(s, a, r);
  if (z != 6) setr(s, z, r, 0);
}

static void block_op(z80_t *s, int y, int z) {
  int dec = y & 1, rep = y >= 6, step = dec ? -1 : 1;
  if (z == 0) { /* LD */
    uint8_t v = rb(s, hl_of(s));
    int bc, n;
    wb(s, de_of(s), v);
    set_hl(s, (uint16_t)(hl_of(s) + step));
    {
      uint16_t de = (uint16_t)(de_of(s) + step);
      s->d = (uint8_t)(de >> 8);
      s->e = (uint8_t)de;
    }
    bc = (bc_of(s) - 1) & 0xffff;
    set_bc(s, (uint16_t)bc);
    n = (v + s->a) & 0xff;
    s->f = (uint8_t)((s->f & (FS | FZ | FC)) | (bc ? FP : 0) | (n & FX) | ((n << 4) & FY));
    if (rep && bc) { s->pc = (uint16_t)(s->pc - 2); s->wz = (uint16_t)(s->pc + 1); s->t += 21; }
    else s->t += 16;
    return;
  }
  if (z == 1) { /* CP */
    uint8_t v = rb(s, hl_of(s));
    int r = (s->a - v) & 0xff, h = (s->a ^ v ^ r) & FH, bc, n;
    set_hl(s, (uint16_t)(hl_of(s) + step));
    bc = (bc_of(s) - 1) & 0xffff;
    set_bc(s, (uint16_t)bc);
    n = (r - (h ? 1 : 0)) & 0xff;
    s->f = (uint8_t)((s->f & FC) | (r & FS) | (r == 0 ? FZ : 0) | h | FN |
                     (bc ? FP : 0) | (n & FX) | ((n << 4) & FY));
    s->wz = (uint16_t)(s->wz + step);
    if (rep && bc && r != 0) { s->pc = (uint16_t)(s->pc - 2); s->wz = (uint16_t)(s->pc + 1); s->t += 21; }
    else s->t += 16;
    return;
  }
  if (z == 2) { /* IN */
    uint16_t p;
    uint8_t v;
    int k;
    s->t += 9;
    p = bc_of(s);
    v = s->inp(s->ctx, p);
    s->t -= 9;
    s->wz = (uint16_t)(p + step);
    wb(s, hl_of(s), v);
    set_hl(s, (uint16_t)(hl_of(s) + step));
    s->b = (uint8_t)(s->b - 1);
    k = v + ((s->c + step) & 0xff);
    s->f = (uint8_t)(sz_of(s->b) | ((v >> 6) & FN) | (k > 0xff ? (FH | FC) : 0) |
                     par_of((k & 7) ^ s->b));
    if (rep && s->b) { s->pc = (uint16_t)(s->pc - 2); s->t += 21; }
    else s->t += 16;
    return;
  }
  /* OUT */
  {
    uint8_t v = rb(s, hl_of(s));
    uint16_t p;
    int k;
    s->b = (uint8_t)(s->b - 1);
    p = bc_of(s);
    s->t += 12;
    s->outp(s->ctx, p, v);
    s->t -= 12;
    s->wz = (uint16_t)(p + step);
    set_hl(s, (uint16_t)(hl_of(s) + step));
    k = v + s->l;
    s->f = (uint8_t)(sz_of(s->b) | ((v >> 6) & FN) | (k > 0xff ? (FH | FC) : 0) |
                     par_of((k & 7) ^ s->b));
    if (rep && s->b) { s->pc = (uint16_t)(s->pc - 2); s->t += 21; }
    else s->t += 16;
  }
}

static void ed_op(z80_t *s) {
  int op = fop(s), x = op >> 6, y = (op >> 3) & 7, z = op & 7;
  static const uint8_t im_tab[8] = { 0, 0, 1, 2, 0, 0, 1, 2 };
  if (x == 1) {
    switch (z) {
      case 0: { /* IN r,(C) */
        uint16_t p;
        uint8_t v;
        s->t += 8;
        p = bc_of(s);
        v = s->inp(s->ctx, p);
        s->t -= 8;
        s->f = (uint8_t)((s->f & FC) | szp_of(v));
        if (y != 6) setr(s, y, v, 0);
        s->wz = (uint16_t)(p + 1);
        s->t += 12;
        return;
      }
      case 1: { /* OUT (C),r */
        uint16_t p = bc_of(s);
        s->t += 8;
        s->outp(s->ctx, p, y != 6 ? getr(s, y, 0) : 0);
        s->t -= 8;
        s->wz = (uint16_t)(p + 1);
        s->t += 12;
        return;
      }
      case 2:
        if ((y & 1) == 0) sbc16(s, getrp(s, y >> 1, 0));
        else adc16(s, getrp(s, y >> 1, 0));
        s->t += 15;
        return;
      case 3: {
        uint16_t a = fw(s);
        if ((y & 1) == 0) ww(s, a, getrp(s, y >> 1, 0));
        else setrp(s, y >> 1, rw(s, a), 0);
        s->wz = (uint16_t)(a + 1);
        s->t += 20;
        return;
      }
      case 4: s->a = sub8(s, 0, s->a, 0); s->t += 8; return;
      case 5:
        s->pc = pop(s); s->wz = s->pc; s->iff1 = s->iff2; s->t += 14;
        if (s->onreti && y == 1) s->onreti(s->ctx);
        return;
      case 6: s->im = im_tab[y]; s->t += 8; return;
      default:
        switch (y) {
          case 0: s->i = s->a; s->t += 9; return;
          case 1: s->r = s->a; s->t += 9; return;
          case 2:
            s->a = s->i;
            s->f = (uint8_t)((s->f & FC) | sz_of(s->a) | (s->iff2 ? FP : 0));
            s->t += 9;
            return;
          case 3:
            s->a = s->r;
            s->f = (uint8_t)((s->f & FC) | sz_of(s->a) | (s->iff2 ? FP : 0));
            s->t += 9;
            return;
          case 4: { /* RRD */
            uint16_t a = hl_of(s);
            uint8_t v = rb(s, a);
            wb(s, a, (uint8_t)((s->a << 4) | (v >> 4)));
            s->a = (uint8_t)((s->a & 0xf0) | (v & 0x0f));
            s->f = (uint8_t)((s->f & FC) | szp_of(s->a));
            s->wz = (uint16_t)(a + 1);
            s->t += 18;
            return;
          }
          case 5: { /* RLD */
            uint16_t a = hl_of(s);
            uint8_t v = rb(s, a);
            wb(s, a, (uint8_t)((v << 4) | (s->a & 0x0f)));
            s->a = (uint8_t)((s->a & 0xf0) | (v >> 4));
            s->f = (uint8_t)((s->f & FC) | szp_of(s->a));
            s->wz = (uint16_t)(a + 1);
            s->t += 18;
            return;
          }
          default: s->t += 8; return;
        }
    }
  }
  if (x == 2 && y >= 4 && z <= 3) { block_op(s, y, z); return; }
  s->t += 8;
}

void z80_step(z80_t *s) {
  int op, px = 0;
  s->ipc = s->pc; s->t0 = s->t; s->acc = 0; s->wacc = 0; s->i_int = 1;
  if (s->nmi_pending) { take_nmi(s); return; }
  if (s->int_line && s->iff1 && !s->ei_delay) { z80_take_int(s); return; }
  s->ei_delay = 0;
  if (s->halted) {
    s->r = (uint8_t)((s->r & 0x80) | ((s->r + 1) & 0x7f));
    s->t += 4;
    return;
  }
  s->i_int = 0;
  op = fop(s);
  while (op == 0xdd || op == 0xfd) {
    px = op == 0xdd ? 1 : 2;
    s->t += 4;
    op = fop(s);
  }
  if (op == 0xcb) { if (px) cbx_op(s, px); else cb_op(s); return; }
  if (op == 0xed) { ed_op(s); return; }
  s->t += cyc[op];
  main_op(s, op, px);
}
