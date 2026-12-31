/* mz1500.c -- MZ-1500 machine: memory map, I/O, video, QD, PSG.
 *
 * Translated from mzplayer (MIT, Copyright (c) 2026 nezipop; see
 * LICENSE.mzplayer): js/mz80k.js (8255/8253 wiring, key matrix, run
 * loop), js/mz700.js (banks, VRAM/ROM waits, E008h, joystick lines),
 * js/mz1500.js (PCG planes, palette/priority, PSG ports, PIO timer
 * interrupt, extension ROM), js/sio.js + js/qd.js (Z80 SIO and the
 * QuickDisk drive), js/psg.js (SN76489 x2, integer synthesis here).
 *
 * One deliberate QD deviation: eject/insert state handling.  mzplayer
 * breaks when media is ejected and re-inserted during a key wait
 * (measured 2026-12-17, SPEC.md); here eject fully resets the drive
 * side and insert restarts the motor if DTR is still asserted, so
 * both swap procedures work (DESIGN.md 4.7).
 *
 * Deliberate deviations from mzplayer, per SPEC.md:
 *  - The bundled clean-room monitor's extension ROM is all 00h at
 *    F15A-F317h, so the genuine monitor entry F15Ah ("WAIT KEY IN
 *    'Y'") that some two-stage loaders call falls through and
 *    reloads
 *    the same disk in a ~172-frame loop (measured 2026-12-18).
 *    mz1500_create() therefore patches a 23-byte Y-wait routine
 *    into the bundled monitor copy at F15Ah; a genuine ROM given
 *    via mz1500_set_rom() replaces ext wholesale and is unaffected.
 *  - The bundled monitor lacks the MUSIC note-length table the
 *    genuine monitor holds at 029Ch, which MML drivers read from
 *    ROM; a title's BGM notes droned for minutes (duration
 *    underflow).  mz1500_create() installs the table into the
 *    bundled copy, redirecting the clear-screen routine tail
 *    that ended there through a stub at 0F00h.
 *  - More bundled-monitor compatibility patches, all in
 *    mz1500_create() and all equivalent implementations written
 *    for this core (not copies of genuine ROM bytes), measured
 *    2026-12-25: 0DA6h VBLANK-edge wait (a title), a key-present
 *    delay after the 001Bh key scan via a stub at 094Ah
 *    (a title), the melody start/stop entries 02ABh/02AEh/
 *    02BEh plus QD boot BC=0300h hand-off stubs at ED70h
 *    (an MZ-5Z001 BASIC title), and the key
 *    conversion tables MZ-5Z001 BASIC reads from monitor ROM
 *    (normal/shift/graph/kana at 0BEAh/0C2Ah/0C6Ah/0CE9h;
 *    without them BASIC input echoed blanks/garbage and
 *    a title's RAM FILE Y/N prompt never accepted an answer).
 *    mz1500_set_rom() replaces monitor/ext wholesale, so a
 *    genuine ROM override is unaffected by any of them.
 *    See SPEC.md.
 *  - F0 priority compositing is the hardware rule (bit1=1: PCG over
 *    text foreground; bit1=0: text fg > PCG > text bg), with the
 *    per-cell PCGE enable bit.  mzplayer's is reversed and uses a
 *    pattern/bitmap heuristic; neither is adopted here.
 *  - Rendering is 320x200 indexed colour (palette applied), not
 *    mzplayer's 640x400 RGBA.
 * Facts only (no code) were taken from SPEC.md for the above.
 */
#include "mz1500.h"
#include "z80.h"
#include "pit8253.h"
#include "rom_data.h"
#include "basic_data.h"
#include <stdlib.h>
#include <string.h>

#define LINE_T 228
#define LINES 262
#define VIS_LINES 200
#define H_DRAW_T 160
#define TEMPO_T 102419      /* round(3579545 / 34.95) */
#define TEMPO_HIGH_T 52797  /* round(3579545 / 34.95 * 0.5155) */
#define BLINK_HALF 1278409  /* round(3579545 / 2.8) */
#define JOY_NONE 0x1e
enum { JOY_U = 1, JOY_D = 2, JOY_L = 4, JOY_R = 8, JOY_A = 16, JOY_B = 32,
       JOY_RUN = 64, JOY_SELECT = 128 };

struct mz1500 {
  z80_t cpu;
  pit8253_t pit;
  int64_t pit_t;
  uint8_t ram[65536];
  uint8_t vram[4096];
  uint8_t pcg[3][8192];       /* planes B, R, G */
  uint8_t monitor[4096];      /* IPL ROM at 0000h */
  uint8_t ext[6144];          /* extension ROM at E800h */
  int has_ext;
  uint8_t cg[4096];
  uint8_t keys[16];
  uint8_t pa, pc8255, ppi_mode, e008;
  int mon_pulse, motor, started;
  int64_t blink_from, wait_t;
  /* Phase bases for frame/tempo/blink timing, advanced in
   * run_frame(): E002h/E008h are polled in tight loops by some
   * titles, and cpu.t % period is a 64-bit modulo library call
   * on PSP Allegrex.  frame_base/tempo_base are the latest
   * period boundary at or before the frame start; blink_from
   * is the latest blink half-period boundary, blink_bit its
   * parity.  (Added 2026-12-19; state magic MZ15ST09.) */
  int64_t frame_base, tempo_base;
  int blink_bit;
  int rom_on, vio_on, lock;
  int pcg_on, pcg_plane;      /* OUT E5h/E6h */
  int pcg_wait_t;             /* PCG-RAM wait threshold (phase in
                                 228 T line); 0 = off, default 165 */
  int64_t pcg_access_n;       /* PCG window accesses (debug) */
  uint8_t pal[8], pri;        /* OUT F1h / F0h */
  int joy_present[2], joy_bits[2], joy_type[2]; /* 0=MZ-1X03 1=AM7J 2=none */
  /* 8253 counter-0 / Z80 PIO timer interrupt (BASIC music) */
  int pio_en, pio_pend, pio_expect; /* 1 = I/O direction byte next
                                       (mode 3), 2 = mask byte next */
  uint8_t pio_vec;
  int64_t c0_due;
  /* speaker (8253 counter 0 through the E008h gate); level only in P1 */
  int snd_on, snd_level;
  int64_t snd_next, snd_half;
  /* Z80 SIO (js/sio.js) */
  struct {
    uint8_t wr[8];
    int ptr, hunt, prev, overrun;
    int pin_dcd, pin_cts;
    uint8_t fifo[3];
    int fifo_n;
  } sio[2];
  /* QuickDisk drive state is at the end of the struct (cold:
   * only touched while the motor runs; keeping its ~590 KB out
   * of the hot region helps the PSP-1000's 16 KB data cache). */
  /* SN76489 x2 (js/psg.js); acc_fixed is T since last chip tick x1024 */
  struct {
    int tone[3], vol[4], cnt[4], out[3];
    int noise, lfsr, latch, nout, acc_fixed;
  } psg[2];
  int audio_rate;
  struct { int64_t t; uint8_t mask, value; } psg_log[512];
  int psg_log_n, psg_log_total;
  /* Timestamped audio events (PSG writes, speaker level changes),
   * rendered by mz1500_audio() at their CPU times.  Without this,
   * writes made during a frame all took effect for the whole next
   * audio buffer: rapid PCM (PCM voice, ~16k SOUNDMSK
   * writes/s) vanished, and note onsets were frame-quantised with
   * a DC step (a title start click), both measured
   * 2026-12-18.  kind 0 = PSG (a=mask, b=value), 1 = speaker
   * level (a=0/1). */
/* 4096 events = ~15 frames of PCM (~267/frame);
 * overflow applies PSG writes immediately (audio_event), so a
 * longer frontend pause only loses speaker edges.  Was 16384
 * (256 KB of state); shrunk for cache locality on PSP-1000. */
#define AUDIO_EV_MAX 4096
  struct { int64_t t; uint8_t kind, a, b; } audio_ev[AUDIO_EV_MAX];
  int audio_ev_head, audio_ev_n;
  int64_t audio_t_fixed; /* next sample start, T x1024 */
  int audio_started;
  int spk_level;         /* rendered speaker level */
  int32_t spk_filt;      /* speaker one-pole state, level x256 */
  int32_t psg_filt[2];   /* PSG one-pole low-pass state, level x256 */
  int32_t dc_xp[2], dc_yp[2]; /* DC blocker state per channel */
  uint8_t fb[MZ1500_FB_W * MZ1500_FB_H];
  /* Dirty tracking for mz1500_render_rgb565_cached(): cells whose
   * VRAM bytes changed, PCG patterns whose bytes changed, and a
   * global flag for palette/priority/font/reset/state-load.
   * Same-value writes do not dirty (titles often rewrite the
   * same PCG/VRAM bytes every frame).  Cleared only by the
   * cached renderer, whose dst must persist between calls.
   * (Added 2026-12-19; state magic MZ15ST11.) */
  int render_dirty_global;
  uint8_t cell_dirty[40 * 25];
  uint8_t pcg_pat_dirty[1024];
  /* QuickDisk drive (js/qd.js).  track holds the played form:
   * 256 = BREAK, then SYNC SYNC block SYNC SYNC per block. */
#define QD_TRACK_MAX 131072
#define QD_TX_MAX 70000
  struct {
    uint16_t track[QD_TRACK_MAX];
    uint16_t scratch[QD_TRACK_MAX];
    int track_len, inserted, motor, homed, dtr_on;
    int protect, dirty, ptr;
    int64_t next_t, last_t, start_t;
    uint8_t tx[QD_TX_MAX];
    int tx_len, tx_active;
  } qd;
  /* MZ-1R18 RAM FILE board (64 KB, ports EAh/EBh), cold like
   * the QD state above: only touched by BASIC's RAM: driver.
   * Present by default (see mz1500_set_ramfile); contents are
   * zeroed by calloc at create and kept across reset, like the
   * volatile real board.  (Added 2026-12-25; state magic
   * MZ15ST12.) */
  int ramfile_present;
  uint16_t ramfile_addr;
  uint8_t ramfile[65536];
};

static void pit_int(mz1500_t *m, int v);
static void pit_sync(mz1500_t *m);
static void sound_sync(mz1500_t *m);
static void render(mz1500_t *m);
static void psg_write(mz1500_t *m, int chip, uint8_t v);

/* Queue a timestamped audio event.  On overflow (no audio calls
 * for a long run) PSG writes are applied immediately so chip
 * state stays correct, and speaker edges are dropped. */
static void audio_event(mz1500_t *m, int64_t t, int kind, int a, int b) {
  int i;
  if (m->audio_ev_n >= AUDIO_EV_MAX) {
    if (kind == 0) {
      if (a & 1) psg_write(m, 0, (uint8_t)b);
      if (a & 2) psg_write(m, 1, (uint8_t)b);
    }
    return;
  }
  i = (m->audio_ev_head + m->audio_ev_n) & (AUDIO_EV_MAX - 1);
  m->audio_ev[i].t = t;
  m->audio_ev[i].kind = (uint8_t)kind;
  m->audio_ev[i].a = (uint8_t)a;
  m->audio_ev[i].b = (uint8_t)b;
  m->audio_ev_n++;
}
static void speaker_level(mz1500_t *m, int64_t t, int level) {
  if (level == m->snd_level) return;
  m->snd_level = level;
  audio_event(m, t, 1, level, 0);
}

/* ---- 8253 wiring: OUT1 -> CLK2, OUT2 -> INT (through INTMSK) ---- */
static void pit_onout(void *ctx, int n, int v) {
  mz1500_t *m = (mz1500_t *)ctx;
  if (n == 1 && v) pit8253_clock(&m->pit, 2);
  else if (n == 2) pit_int(m, v);
}
static void pit_int(mz1500_t *m, int v) {
  z80_irq(&m->cpu, (v && (m->pc8255 & 4)) ? 0xff : -1);
}
/* Counter 0 OUT0 feeds PIO INT0.  Mode 0 is the one-shot timer
 * (BASIC music, a title BGM); modes 2/3 are periodic
 * (a title: mode 2, count 0F00h, ~233 Hz interrupt driving start /
 * sound -- without it the game reads keys but never starts).
 * CLK0 is CPU/4, gate is E008h bit 0 (m->e008). */
static int64_t c0_period(mz1500_t *m) {
  pit_counter_t *k = &m->pit.c[0];
  return (int64_t)((k->cr ? k->cr : 65536) + (k->mode == 0)) * 4;
}
static void arm_c0(mz1500_t *m) {
  pit_counter_t *k = &m->pit.c[0];
  if ((k->mode == 0 || k->mode == 2 || k->mode == 3) && k->state != 0
      && m->e008 && (k->mode != 0 || !k->out))
    m->c0_due = m->cpu.t + c0_period(m);
  else
    m->c0_due = 0;
}
static void pit_sync(mz1500_t *m) {
  int64_t t = m->cpu.t;
  while (m->pit_t + LINE_T <= t) {
    m->pit_t += LINE_T;
    pit8253_clock(&m->pit, 1);
  }
  if (m->c0_due && t >= m->c0_due) {
    int mode = m->pit.c[0].mode;
    int64_t due = m->c0_due;
    m->c0_due = 0;
    if (mode == 0) {
      m->pit.c[0].ce = 0;
      pit8253_set_out(&m->pit, 0, 1);
    }
    if (m->pio_en) {
      m->pio_pend = 1;
      z80_irq(&m->cpu, m->pio_vec);
    }
    if (mode == 2 || mode == 3) {
      /* Re-arm from the previous due time (no drift); skip whole
       * periods already past so a long gap fires only once. */
      int64_t period = c0_period(m);
      due += period * ((t - due) / period + 1);
      m->c0_due = due;
    }
  }
}

/* ---- waits: VRAM access waits for horizontal blanking; ROM read +1 T.
 * (mzplayer's MZ-700-measured model, threshold 160 of the 228 T
 * line.)  PCG-RAM has its own, narrower window in the reference
 * material (170+58 clocks vs VRAM 165+63); mzplayer models no
 * PCG wait at all, which made PCG-heavy titles run fast
 * (a title, measured 2026-12-18: ~13% excess PCG throughput).
 * pwait() applies the same phase-threshold approximation with a
 * configurable threshold: default 165 keeps the reference 5 T
 * VRAM/PCG difference against the 160 VRAM threshold; 170 is
 * the reference absolute value; 0 disables.  Real-hardware
 * window values are still unconfirmed (SPEC.md section 4). ---- */
/* Phase within the 228 T line without a 64-bit modulo (library
 * call on PSP Allegrex, and VRAM/PCG accesses are frequent):
 * pit_t is always a line boundary at or before cpu.t (pit_sync
 * keeps it within one line after every instruction), so the
 * phase is the small difference, reduced by subtraction. */
static int line_phase(mz1500_t *m) {
  int32_t d = (int32_t)(m->cpu.t - m->pit_t);
  while (d >= LINE_T) d -= LINE_T;
  while (d < 0) d += LINE_T;
  return (int)d;
}
static int frame_phase(mz1500_t *m) {
  int32_t d = (int32_t)(m->cpu.t - m->frame_base);
  while (d >= MZ1500_FRAME_T) d -= MZ1500_FRAME_T;
  while (d < 0) d += MZ1500_FRAME_T;
  return (int)d;
}
static int tempo_phase(mz1500_t *m) {
  int32_t d = (int32_t)(m->cpu.t - m->tempo_base);
  while (d >= TEMPO_T) d -= TEMPO_T;
  while (d < 0) d += TEMPO_T;
  return (int)d;
}
static void vwait(mz1500_t *m) {
  int h = line_phase(m);
  if (h < H_DRAW_T) {
    int w = H_DRAW_T - h;
    m->cpu.t += w;
    m->wait_t += w;
  }
}
static void pwait(mz1500_t *m) {
  int h;
  m->pcg_access_n++;
  if (!m->pcg_wait_t) return;
  h = line_phase(m);
  if (h < m->pcg_wait_t) {
    int w = m->pcg_wait_t - h;
    m->cpu.t += w;
    m->wait_t += w;
  }
}

/* ---- memory map ---- */
static uint8_t mem_rd(void *ctx, uint16_t a) {
  mz1500_t *m = (mz1500_t *)ctx;
  /* Fast path: plain RAM (most opcode fetches and data).  The PCG
   * window starts at D000h, extension ROM at E800h, monitor below
   * 1000h, so 1000h-CFFFh is always RAM. */
  if (a >= 0x1000 && a < 0xd000) return m->ram[a];
  if (m->pcg_on && a >= 0xd000 && a < 0xf000) {
    pwait(m);
    if (m->pcg_plane < 0) return m->cg[(a - 0xd000) & 0xfff];
    return m->pcg[m->pcg_plane][a - 0xd000];
  }
  if (a >= 0xe800 && !m->lock && m->vio_on && m->has_ext)
    return m->ext[a - 0xe800];
  if (a < 0x1000) {
    if (!m->rom_on) return m->ram[a];
    m->cpu.t++;
    m->wait_t++;
    return m->monitor[a];
  }
  if (a < 0xd000) return m->ram[a];
  if (m->lock) return 0xff;
  if (!m->vio_on) return m->ram[a];
  if (a < 0xe000) { vwait(m); return m->vram[a & 0xfff]; }
  if (a <= 0xe008) {
    int r = a & 0x0f;
    if (r == 8) {
      int64_t t = m->cpu.t;
      int joy = 0, p;
      for (p = 0; p < 2; p++) {
        int bits = m->joy_bits[p];
        int data = 1, clock = 1; /* JA1/JA2 (p=0), JB1/JB2 (p=1) */
        if (!m->joy_present[p]) {
          /* unplugged: port A reads JOY_NONE pattern, port B high */
          if (p == 0) joy |= JOY_NONE & 0x06;
          else joy |= 0x18;
          continue;
        }
        if (m->joy_type[p] == 1) {
          /* AM7J: JA2 falls at phase 0; JA1 carries A,B,R,L in
           * 30T slots (active low); JA2 rise time encodes U/D:
           * center early, down mid, up late.  RUN/SELECT use the
           * TOWNS-pad encoding (L+R both with center/down/up). */
          int64_t ph = t % 180;
          int ud = (bits & JOY_U) ? 1 : (bits & JOY_D) ? 2 : 0;
          int lr = bits & (JOY_L | JOY_R);
          if (bits & (JOY_RUN | JOY_SELECT)) {
            lr = JOY_L | JOY_R;
            ud = (bits & JOY_RUN) ? ((bits & JOY_SELECT) ? 1 : 0) : 2;
          }
          if (ph < 30) data = !(bits & JOY_A);
          else if (ph < 60) data = !(bits & JOY_B);
          else if (ph < 90) data = !(lr & JOY_R);
          else if (ph < 120) data = !(lr & JOY_L);
          clock = ph >= (ud == 0 ? 15 : ud == 2 ? 60 : 105);
        } else if (p == 0) {
          /* MZ-1X03 analog: buttons during visible lines, axis
           * pulse widths during vertical blank (mzplayer model). */
          int64_t tv = frame_phase(m) - VIS_LINES * LINE_T;
          if (tv < 0) {
            data = !(bits & JOY_A);
            clock = !(bits & JOY_B);
          } else {
            static const int joy_t[3] = { 3864, 192, 10000 };
            int ax = (bits & JOY_L) ? 1 : 0, bx = (bits & JOY_R) ? 1 : 0;
            int ay = (bits & JOY_U) ? 1 : 0, by = (bits & JOY_D) ? 1 : 0;
            int wx = joy_t[ax == bx ? 0 : ax ? 1 : 2];
            int wy = joy_t[ay == by ? 0 : ay ? 1 : 2];
            data = tv >= wx;
            clock = tv >= wy;
          }
        }
        joy |= (data << (1 + 2 * p)) | (clock << (2 + 2 * p));
      }
      (void)t;
      return (uint8_t)((tempo_phase(m) < TEMPO_HIGH_T ? 1 : 0) | joy |
                       (line_phase(m) < H_DRAW_T ? 0x80 : 0));
    }
    switch (r) {
      case 0: return m->pa;
      case 1: {
        int row = m->pa & 0x0f;
        return row < 10 ? (uint8_t)(~m->keys[row] & 0xff) : 0xff;
      }
      case 2: {
        int64_t t = m->cpu.t;
        int v = m->pc8255 & 0x0f;
        /* motor bit: no cassette in P1; RDATA: 0 */
        (void)t;
        if (m->blink_bit ^ (m->cpu.t - m->blink_from >= BLINK_HALF))
          v |= 0x40;
        if (frame_phase(m) < VIS_LINES * LINE_T) v |= 0x80;
        return (uint8_t)v;
      }
      case 4: case 5: case 6:
        pit_sync(m);
        return pit8253_read(&m->pit, r - 4);
      default: return 0xff;
    }
  }
  return 0xff;
}

static void set_pa(mz1500_t *m, uint8_t v) {
  uint8_t old = m->pa;
  m->pa = v;
  if ((old & 0x80) && !(v & 0x80)) { m->blink_from = m->cpu.t; m->blink_bit = 0; }
}
static void set_pc(mz1500_t *m, uint8_t v) {
  uint8_t old = m->pc8255;
  m->pc8255 = v & 0x0f;
  if ((old ^ m->pc8255) & 4) pit_int(m, m->pit.c[2].out);
  /* tape WDATA / M-ON: no cassette in P1, but keep the relay state */
  if ((old & 8) && !(v & 8)) m->mon_pulse = 1;
  else if (!(old & 8) && (v & 8)) {
    if (m->mon_pulse) m->motor = !m->motor;
  }
  if ((old ^ m->pc8255) & 1) sound_sync(m); /* SOUNDMSK */
}
static void io_write(mz1500_t *m, int r, uint8_t v) {
  switch (r) {
    case 0: set_pa(m, v); break;
    case 1: break;
    case 2: set_pc(m, (uint8_t)((m->pc8255 & 0xf0) | (v & 0x0f))); break;
    case 3:
      if (v & 0x80) {
        m->ppi_mode = v;
        set_pa(m, 0);
        set_pc(m, 0);
        m->mon_pulse = 0;
      } else {
        int b = (v >> 1) & 7;
        if (b < 4) set_pc(m, (uint8_t)(v & 1 ? m->pc8255 | (1 << b)
                                             : m->pc8255 & ~(1 << b)));
      }
      break;
    case 4: case 5: case 6: case 7:
      pit_sync(m);
      pit8253_write(&m->pit, r - 4, v);
      if (r == 4 || r == 7) sound_sync(m);
      break;
    case 8:
      pit_sync(m);
      m->e008 = v & 1;
      pit8253_set_gate(&m->pit, 0, (v & 1) != 0);
      sound_sync(m);
      break;
    default: break;
  }
  if (r >= 4 && r <= 8) arm_c0(m);
}

static void mem_wr(void *ctx, uint16_t a, uint8_t v) {
  mz1500_t *m = (mz1500_t *)ctx;
  if (a < 0xd000) { m->ram[a] = v; return; } /* fast path, as mem_rd */
  if (m->pcg_on && a >= 0xd000 && a < 0xf000) {
    pwait(m);
    if (m->pcg_plane >= 0 && m->pcg[m->pcg_plane][a - 0xd000] != v) {
      m->pcg[m->pcg_plane][a - 0xd000] = v;
      m->pcg_pat_dirty[(a - 0xd000) >> 3] = 1;
    }
    return;
  }
  if (a >= 0xe800 && m->vio_on) { m->ram[a] = v; return; }
  if (a < 0xd000) { m->ram[a] = v; return; }
  if (m->lock) return;
  if (!m->vio_on) { m->ram[a] = v; return; }
  if (a < 0xe000) {
    int idx = a & 0xfff;
    vwait(m);
    if (m->vram[idx] != v) {
      m->vram[idx] = v;
      if ((idx & 0x3ff) < 40 * 25) m->cell_dirty[idx & 0x3ff] = 1;
    }
    return;
  }
  if (a <= 0xe008) io_write(m, a & 0x0f, v);
}

/* ---- speaker (8253 counter 0 OUT0, gated by SOUNDMSK) ----
 * MZ-1500 wiring (I/O map): OUT0 is the sound output, 8255 port C
 * bit 0 (SOUNDMSK) masks it (0 = masked, 1 = unmasked), E008h
 * bit 0 is counter 0's GATE.  Three drive styles, all rendered
 * as timestamped level events mixed into both channels:
 *  - square wave: gate open, mode 2/3 with a count (monitor
 *    bell, BASIC music tones);
 *  - control-word PCM: no count loaded (state 0), OUT0 itself
 *    toggles with the mode written (36h high / 30h low);
 *  - SOUNDMSK PCM: OUT0 held high (PCM voice: mode 5,
 *    count 1, then E002h written 03h/00h ~16k times/s, duty
 *    cycle carrying the waveform; measured 2026-12-18, silent
 *    before this was mixed). */
static void sound_sync(mz1500_t *m) {
  pit_counter_t *k = &m->pit.c[0];
  int unmasked = m->pc8255 & 1;
  int on = unmasked && (m->e008 & 1) && (k->mode == 2 || k->mode == 3) &&
           k->state != 0 && k->wlow;
  int64_t half = on ? (int64_t)(k->cr ? k->cr : 0x10000) * 2 : 0;
  if (on && (!m->snd_on || half != m->snd_half)) {
    if (!m->snd_on) m->snd_next = m->cpu.t;
    m->snd_half = half;
  }
  m->snd_on = on;
  if (!on)
    speaker_level(m, m->cpu.t, (unmasked && k->out) ? 1 : 0);
}

/* ---- PSG: SN76489 x2 (mzplayer js/psg.js, integer synthesis) ---- */
static const uint64_t psg_vol32[16] = { /* round(10^(-0.1*i) * 2^32) */
  0x100000000ULL, 0xcb59185eULL, 0xa1866ba8ULL, 0x804dce7aULL,
  0x65ea59feULL, 0x50f44d89ULL, 0x404de61fULL, 0x331426afULL,
  0x2892c18bULL, 0x203a7e5bULL, 0x1999999aULL, 0x1455b5a3ULL,
  0x10270ac4ULL, 0x0cd494a6ULL, 0x0a310900ULL, 0
};
static void psg_reset(mz1500_t *m, int chip) {
  int i;
  for (i = 0; i < 3; i++) {
    m->psg[chip].tone[i] = 1; m->psg[chip].cnt[i] = 1; m->psg[chip].out[i] = 1;
  }
  for (i = 0; i < 4; i++) m->psg[chip].vol[i] = 15;
  m->psg[chip].cnt[3] = 1;
  m->psg[chip].noise = 0; m->psg[chip].lfsr = 0x8000;
  m->psg[chip].latch = 0; m->psg[chip].nout = 1; m->psg[chip].acc_fixed = 0;
}
static void psg_write(mz1500_t *m, int chip, uint8_t v) {
  int ch;
  if (v & 0x80) {
    m->psg[chip].latch = (v >> 4) & 7;
    ch = m->psg[chip].latch >> 1;
    if (m->psg[chip].latch & 1) m->psg[chip].vol[ch] = v & 15;
    else if (ch < 3)
      m->psg[chip].tone[ch] = (m->psg[chip].tone[ch] & 0x3f0) | (v & 15);
    else { m->psg[chip].noise = v & 7; m->psg[chip].lfsr = 0x8000; }
  } else {
    ch = m->psg[chip].latch >> 1;
    if (m->psg[chip].latch & 1) m->psg[chip].vol[ch] = v & 15;
    else if (ch < 3)
      m->psg[chip].tone[ch] = (m->psg[chip].tone[ch] & 15) | ((v & 0x3f) << 4);
  }
}
static void psg_shift(mz1500_t *m, int chip) {
  int fb = (m->psg[chip].noise & 4)
    ? ((m->psg[chip].lfsr ^ (m->psg[chip].lfsr >> 3)) & 1)
    : (m->psg[chip].lfsr & 1);
  m->psg[chip].lfsr = (m->psg[chip].lfsr >> 1) | (fb << 15);
  m->psg[chip].nout = m->psg[chip].lfsr & 1;
}
/* One tick of clock/16.  Returns nonzero if any output bit
 * changed, so the stereo renderer can skip recomputing the chip
 * level on ticks where nothing flipped (most ticks, for typical
 * tone periods). */
static int psg_tick(mz1500_t *m, int chip) {
  int i, changed = 0;
  for (i = 0; i < 3; i++) {
    if (--m->psg[chip].cnt[i] <= 0) {
      m->psg[chip].cnt[i] = m->psg[chip].tone[i] ? m->psg[chip].tone[i] : 1;
      m->psg[chip].out[i] ^= 1;
      if (m->psg[chip].vol[i] < 15) changed = 1;
      if (i == 2 && (m->psg[chip].noise & 3) == 3 && m->psg[chip].out[2]) {
        int nout = m->psg[chip].nout;
        psg_shift(m, chip);
        if (m->psg[chip].nout != nout && m->psg[chip].vol[3] < 15) changed = 1;
      }
    }
  }
  if ((m->psg[chip].noise & 3) != 3 && --m->psg[chip].cnt[3] <= 0) {
    int nout = m->psg[chip].nout;
    m->psg[chip].cnt[3] = 16 << (m->psg[chip].noise & 3);
    psg_shift(m, chip);
    if (m->psg[chip].nout != nout && m->psg[chip].vol[3] < 15) changed = 1;
  }
  return changed;
}
static uint64_t psg_level32(mz1500_t *m, int chip) {
  uint64_t s = 0;
  int i;
  for (i = 0; i < 3; i++)
    if (m->psg[chip].out[i]) s += psg_vol32[m->psg[chip].vol[i]];
  if (m->psg[chip].nout) s += psg_vol32[m->psg[chip].vol[3]];
  return s;
}
/* 32-bit level for mz1500_audio(): vol32 >> 3, so one full-volume
 * channel is 2^29 and four sum to 2^31.  The stereo renderer used
 * to multiply/divide 64-bit values per segment and per sample,
 * which is library-call slow on 32-bit CPUs without 64-bit
 * multiply/divide (PSP Allegrex: a title ran slow with choppy
 * audio, 2026-12-19).  psg_render() above keeps the exact 64-bit
 * path for the captured test vectors. */
static const uint32_t psg_vol29[16] = {
  0x20000000u, 0x196b230bu, 0x1430cd75u, 0x1009b9cfu,
  0x0cbd4b3fu, 0x0a1e89b1u, 0x0809bcc3u, 0x066284d5u,
  0x05125831u, 0x04074fcbu, 0x03333333u, 0x028ab6b4u,
  0x0204e158u, 0x019a9294u, 0x01462120u, 0
};
static uint32_t psg_level29(mz1500_t *m, int chip) {
  uint32_t s = 0;
  int i;
  for (i = 0; i < 3; i++)
    if (m->psg[chip].out[i]) s += psg_vol29[m->psg[chip].vol[i]];
  if (m->psg[chip].nout) s += psg_vol29[m->psg[chip].vol[3]];
  return s;
}
/* n samples of one chip, sample_len_fixed = T/sample x1024, written
 * with the given stride/offset.  Same averaging as mzplayer render(),
 * but gain is 1/4 of mzplayer's: there one full-volume channel is
 * already full scale (level 1.0), so 3 tones + noise sum to up to
 * 4.0 and hard-clip (a title BGM measured 2026-12-18: peak
 * 32767, 14.8% of samples clipped).  With /4 the worst case
 * (4 channels at vol 0) peaks at 32767 and a single full-volume
 * channel peaks at 8192. */
static void psg_render(mz1500_t *m, int chip, int16_t *out, int n,
                       int64_t sample_len_fixed, int stride, int offset) {
  int s;
  for (s = 0; s < n; s++) {
    int64_t rem = sample_len_fixed;
    uint64_t sum = 0, avg, r, num;
    int64_t q;
    while (rem > 0) {
      int64_t step = 16384 - m->psg[chip].acc_fixed;
      if (step > rem) step = rem;
      sum += psg_level32(m, chip) * (uint64_t)step;
      rem -= step;
      m->psg[chip].acc_fixed += (int)step;
      if (m->psg[chip].acc_fixed >= 16384) {
        m->psg[chip].acc_fixed -= 16384;
        psg_tick(m, chip);
      }
    }
    avg = sum / (uint64_t)sample_len_fixed;
    r = sum % (uint64_t)sample_len_fixed;
    num = avg * 32767u + (r * 32767u) / (uint64_t)sample_len_fixed;
    q = (int64_t)((num + (1u << 31)) >> 32);
    q = (q + 2) >> 2; /* /4 gain staging, see above */
    if (q > 32767) q = 32767;
    out[s * stride + offset] = (int16_t)q;
  }
}

/* ---- QuickDisk drive (mzplayer js/qd.js) ---- */
#define QD_BYTE_T 282
#define QD_RESTORE_T 358
#define QD_IDLE_T 3579545
static uint16_t qd_crc(const uint8_t *a, size_t n) {
  uint16_t c = 0;
  size_t i;
  int k;
  for (i = 0; i < n; i++) {
    c ^= a[i];
    for (k = 0; k < 8; k++) c = (c & 1) ? (uint16_t)((c >> 1) ^ 0xa001)
                                         : (uint16_t)(c >> 1);
  }
  return c;
}
/* Append one played block (BREAK SYNC SYNC data SYNC SYNC) to dst. */
static int qd_put_block(uint16_t *dst, int cap, int *len,
                        const uint8_t *data, size_t n) {
  size_t i;
  if (*len + (int)n + 5 > cap) return -1;
  dst[(*len)++] = 256;
  dst[(*len)++] = 0x16; dst[(*len)++] = 0x16;
  for (i = 0; i < n; i++) dst[(*len)++] = data[i];
  dst[(*len)++] = 0x16; dst[(*len)++] = 0x16;
  return 0;
}
/* MZT file(s) -> played track in scratch.  Returns length or -1 when
 * the bytes are not made of MZT files (mzplayer fromMzt). */
static int qd_from_mzt(mz1500_t *m, const uint8_t *b, size_t len) {
  size_t pos = 0;
  int files = 0, blocks = 0, out = 0;
  uint8_t *blk = m->qd.tx; /* workspace; no burst during insert */
  while (pos + 128 <= len) {
    unsigned attr = b[pos];
    size_t size = b[pos + 0x12] | ((size_t)b[pos + 0x13] << 8);
    if (!attr || attr > 5 || pos + 128 + size > len) return -1;
    files++;
    blocks += 1 + (attr == 3
      ? (int)((size + 1025) / 1026 ? (size + 1025) / 1026 : 1) : 1);
    pos += 128 + size;
  }
  if (!files || pos != len) return -1;
  { /* directory block: A5h, block count, CRC */
    uint8_t dir[4];
    uint16_t c;
    dir[0] = 0xa5; dir[1] = (uint8_t)blocks;
    c = qd_crc(dir, 2); dir[2] = c & 255; dir[3] = c >> 8;
    if (qd_put_block(m->qd.scratch, QD_TRACK_MAX, &out, dir, 4)) return -1;
  }
  pos = 0;
  while (pos + 128 <= len) {
    const uint8_t *h = b + pos, *body = b + pos + 128;
    unsigned attr = h[0];
    size_t size = h[0x12] | ((size_t)h[0x13] << 8), o;
    uint8_t info[64];
    uint16_t c;
    memset(info, 0, sizeof(info));
    info[0] = (uint8_t)attr;
    memcpy(info + 1, h + 1, 17);
    info[18] = h[0x3e]; info[19] = h[0x3f];
    memcpy(info + 20, h + 0x12, 6);
    blk[0] = 0xa5; blk[1] = 0; blk[2] = 64; blk[3] = 0;
    memcpy(blk + 4, info, 64);
    c = qd_crc(blk, 68); blk[68] = c & 255; blk[69] = c >> 8;
    if (qd_put_block(m->qd.scratch, QD_TRACK_MAX, &out, blk, 70)) return -1;
    if (attr == 3) {
      for (o = 0; o < size || o == 0; o += 1026) {
        size_t chunk = size - o > 1026 ? 1026 : size - o;
        blk[0] = 0xa5;
        blk[1] = (o + 1026 >= size) ? 7 : 3;
        blk[2] = chunk & 255; blk[3] = (chunk >> 8) & 255;
        memcpy(blk + 4, body + o, chunk);
        c = qd_crc(blk, 4 + chunk);
        blk[4 + chunk] = c & 255; blk[5 + chunk] = c >> 8;
        if (qd_put_block(m->qd.scratch, QD_TRACK_MAX, &out, blk, 6 + chunk))
          return -1;
        if (size == 0) break;
      }
    } else {
      blk[0] = 0xa5; blk[1] = 5;
      blk[2] = size & 255; blk[3] = (size >> 8) & 255;
      memcpy(blk + 4, body, size);
      c = qd_crc(blk, 4 + size);
      blk[4 + size] = c & 255; blk[5 + size] = c >> 8;
      if (qd_put_block(m->qd.scratch, QD_TRACK_MAX, &out, blk, 6 + size))
        return -1;
    }
    pos += 128 + size;
  }
  if (out + 1 > QD_TRACK_MAX) return -1;
  m->qd.scratch[out++] = 256;
  return out;
}
/* Bare/QDF track -> played track in scratch (mzplayer blocks()). */
static int qd_blocks(mz1500_t *m, const uint8_t *t, size_t len) {
  size_t i = 0;
  int out = 0, first = 1;
  for (;;) {
    size_t blen;
    while (i + 2 < len && !(t[i] == 0x16 && t[i + 1] == 0x16)) i++;
    while (i < len && t[i] == 0x16) i++;
    if (i + 1 >= len) break;
    if (t[i] == 0) { i++; continue; }
    if (first || t[i] == 0xa5) {
      blen = first ? 4 : 4 + (t[i + 2] | ((size_t)t[i + 3] << 8)) + 2;
      if (i + blen > len) break;
    } else {
      /* Non-standard block (e.g. Lode Runner side B, whose custom
       * loader reads 01 D5 AA B5 seq / 01 D5 AA 96 data blocks
       * as one continuous stream, sync bytes stripped by the
       * SIO): the A5 length formula would invent a 46 KB block
       * and silently drop the tail of the track (seq 8/9/end
       * blocks), so the loader never saw the later data.  Play
       * the rest of the track as one block instead. */
      blen = len - i;
      while (blen > 0 && t[i + blen - 1] == 0) blen--;
    }
    if (qd_put_block(m->qd.scratch, QD_TRACK_MAX, &out, t + i, blen))
      return -1;
    i += blen; first = 0;
  }
  if (out + 1 > QD_TRACK_MAX) return -1;
  m->qd.scratch[out++] = 256;
  return out;
}
static void qd_start_motor(mz1500_t *m) {
  m->qd.motor = 1; m->qd.ptr = 0;
  m->qd.start_t = m->cpu.t;
  m->qd.next_t = m->cpu.t + QD_RESTORE_T;
  m->qd.last_t = m->cpu.t;
  m->sio[1].pin_dcd = 1; /* HOME high until restored */
  m->qd.homed = 0;
}
/* Install scratch[0..n) as the inserted disk (manual swap point). */
static void qd_install(mz1500_t *m, int n) {
  memcpy(m->qd.track, m->qd.scratch, (size_t)n * sizeof(uint16_t));
  m->qd.track_len = n;
  m->qd.inserted = 1;
  m->qd.motor = 0; m->qd.homed = 0; m->qd.ptr = 0;
  m->qd.dirty = 0; m->qd.tx_len = 0; m->qd.tx_active = 0;
  m->sio[0].pin_dcd = 0; /* INSERT */
  m->sio[0].pin_cts = m->qd.protect ? 1 : 0; /* PROTECT */
  m->sio[1].pin_dcd = 1; /* HOME */
  /* Deviation from mzplayer (see file header): if the program still
   * holds DTR asserted, the new disk spins up at once.  This is what
   * makes eject->insert during a key wait work. */
  if (m->qd.dtr_on) qd_start_motor(m);
}
static int qd_insert_bytes(mz1500_t *m, const uint8_t *data, size_t len,
                           int force_mzt) {
  static const uint8_t hdr[11] = { 0x2d, 0x51, 0x44, 0x20, 0x66, 0x6f,
                                   0x72, 0x6d, 0x61, 0x74, 0x2d };
  int is_qdf = len >= 16 && memcmp(data, hdr, 11) == 0, n;
  if (!m || !data || len == 0) return MZ1500_ERR_ARG;
  if (is_qdf && !force_mzt) n = qd_blocks(m, data + 16, len - 16);
  else {
    n = qd_from_mzt(m, data, len);
    if (n < 0) {
      if (force_mzt) return MZ1500_ERR_ARG;
      n = qd_blocks(m, data, len);
    }
  }
  if (n < 0) return MZ1500_ERR_ARG;
  qd_install(m, n);
  return MZ1500_OK;
}
static void sio_receive(mz1500_t *m, int ch, uint8_t b) {
  if (!(m->sio[ch].wr[3] & 1)) return;
  if (m->sio[ch].hunt) {
    if (m->sio[ch].prev == m->sio[ch].wr[6] && b == m->sio[ch].wr[7]) {
      m->sio[ch].hunt = 0; m->sio[ch].prev = -1;
    } else m->sio[ch].prev = b;
    return;
  }
  if ((m->sio[ch].wr[3] & 2) &&
      (b == m->sio[ch].wr[6] || b == m->sio[ch].wr[7])) return;
  if (m->sio[ch].fifo_n < 3) m->sio[ch].fifo[m->sio[ch].fifo_n++] = b;
  else m->sio[ch].overrun = 1;
}
static void qd_advance(mz1500_t *m, int64_t t) {
  if (!m->qd.motor) return;
  if (!m->qd.homed && t >= m->qd.start_t + QD_RESTORE_T) {
    m->qd.homed = 1; m->sio[1].pin_dcd = 0;
  }
  while (m->qd.motor && m->qd.next_t <= t && m->qd.homed) {
    uint16_t b;
    if (m->qd.ptr >= m->qd.track_len) {
      m->qd.motor = 0; m->sio[1].pin_dcd = 1; break;
    }
    b = m->qd.track[m->qd.ptr];
    if (b == 256) { /* BREAK: wait for the receiver to hunt again */
      if (!(m->sio[0].hunt && (m->sio[0].wr[3] & 1))) {
        m->qd.next_t = t; m->qd.last_t = t; break;
      }
      m->qd.ptr++; continue;
    }
    if (!(m->sio[0].hunt || m->sio[0].fifo_n < 3)) {
      m->qd.next_t = t; break; /* receiver full: drive waits */
    }
    sio_receive(m, 0, (uint8_t)b);
    m->qd.ptr++;
    m->qd.next_t += QD_BYTE_T;
    m->qd.last_t = m->qd.next_t;
  }
  if (m->qd.motor && t - m->qd.last_t > QD_IDLE_T) {
    m->qd.motor = 0; m->sio[1].pin_dcd = 1;
  }
}
static void qd_touch(mz1500_t *m) {
  if (m->qd.motor) {
    qd_advance(m, m->cpu.t);
    if (m->cpu.t > m->qd.last_t) m->qd.last_t = m->cpu.t;
  }
}
/* Transmitter stopped: collected bytes become a block on the track. */
static void qd_end_burst(mz1500_t *m) {
  int blen, out = 0, i;
  uint16_t c;
  uint8_t *b = m->qd.tx;
  if (!m->qd.tx_active) return;
  m->qd.tx_active = 0;
  blen = m->qd.tx_len; m->qd.tx_len = 0;
  if (!blen || !m->qd.inserted || m->qd.protect || b[0] == 0x16) return;
  c = qd_crc(b, (size_t)blen);
  b[blen] = c & 255; b[blen + 1] = c >> 8;
  if (blen == 2) { /* directory block replaces the first block */
    int e = 1;
    while (e < m->qd.track_len && m->qd.track[e] != 256) e++;
    if (qd_put_block(m->qd.scratch, QD_TRACK_MAX, &out, b, 4)) return;
    if (b[1] == 0) {
      if (out + 1 > QD_TRACK_MAX) return;
      m->qd.scratch[out++] = 256; /* formatted: old blocks gone */
    } else {
      for (i = e; i < m->qd.track_len; i++) {
        if (out + 1 > QD_TRACK_MAX) return;
        m->qd.scratch[out++] = m->qd.track[i];
      }
    }
    memcpy(m->qd.track, m->qd.scratch, (size_t)out * sizeof(uint16_t));
    m->qd.track_len = out; m->qd.dirty = 1;
    i = 1;
    while (i < out && m->qd.track[i] != 256) i++;
    m->qd.ptr = i; /* head right after the directory block */
  } else { /* block goes where the head is, over the block there */
    int p = m->qd.ptr < m->qd.track_len - 1 ? m->qd.ptr
                                            : m->qd.track_len - 1;
    int e, put_len;
    if (p < 0) p = 0;
    while (p < m->qd.track_len - 1 && m->qd.track[p] != 256) p++;
    e = p + 1;
    while (e < m->qd.track_len - 1 && m->qd.track[e] != 256) e++;
    for (i = 0; i < p; i++) {
      if (out + 1 > QD_TRACK_MAX) return;
      m->qd.scratch[out++] = m->qd.track[i];
    }
    put_len = blen + 2 + 5;
    if (qd_put_block(m->qd.scratch, QD_TRACK_MAX, &out, b,
                     (size_t)blen + 2)) return;
    if (p >= m->qd.track_len - 1) {
      if (out + 1 > QD_TRACK_MAX) return;
      m->qd.scratch[out++] = 256;
    } else {
      for (i = e; i < m->qd.track_len; i++) {
        if (out + 1 > QD_TRACK_MAX) return;
        m->qd.scratch[out++] = m->qd.track[i];
      }
    }
    memcpy(m->qd.track, m->qd.scratch, (size_t)out * sizeof(uint16_t));
    m->qd.track_len = out; m->qd.dirty = 1;
    m->qd.ptr = p + put_len;
  }
}
static void qd_dtr(mz1500_t *m, int v) {
  if (v && !m->qd.dtr_on) {
    qd_advance(m, m->cpu.t);
    if (m->qd.inserted) qd_start_motor(m);
  } else if (!v && m->qd.dtr_on) {
    qd_end_burst(m);
    qd_advance(m, m->cpu.t);
    m->qd.motor = 0; m->sio[1].pin_dcd = 1;
  }
  m->qd.dtr_on = v;
}

/* ---- SIO (mzplayer js/sio.js) ---- */
static uint8_t sio_read(mz1500_t *m, int port) {
  int ch = port & 1, r;
  qd_touch(m);
  if (!(port & 2)) {
    uint8_t v;
    if (!m->sio[ch].fifo_n) return 0;
    v = m->sio[ch].fifo[0];
    m->sio[ch].fifo[0] = m->sio[ch].fifo[1];
    m->sio[ch].fifo[1] = m->sio[ch].fifo[2];
    m->sio[ch].fifo_n--;
    return v;
  }
  r = m->sio[ch].ptr;
  m->sio[ch].ptr = 0;
  switch (r) {
    case 0:
      return (uint8_t)((m->sio[ch].fifo_n ? 1 : 0) | 4 |
                       (m->sio[ch].pin_dcd ? 0 : 8) |
                       (m->sio[ch].hunt ? 0x10 : 0) |
                       (m->sio[ch].pin_cts ? 0 : 0x20));
    case 1: return (uint8_t)(1 | (m->sio[ch].overrun ? 0x20 : 0));
    case 2: return ch ? m->sio[1].wr[2] : 0;
    default: return 0;
  }
}
static void sio_onctl(mz1500_t *m, int ch, int r, uint8_t v) {
  if (ch == 0) { /* transmitter enable gates the write burst */
    if (r == 5) {
      if (v & 8) { if (!m->qd.tx_active) { m->qd.tx_active = 1; m->qd.tx_len = 0; } }
      else qd_end_burst(m);
    } else if (r == -1) qd_end_burst(m);
  } else { /* DTR = QD motor */
    if (r == 5) qd_dtr(m, (v & 0x80) ? 1 : 0);
    else if (r == -1) qd_dtr(m, 0);
  }
}
static void sio_write(mz1500_t *m, int port, uint8_t v) {
  int ch = port & 1, cmd;
  qd_touch(m);
  if (!(port & 2)) { /* data: channel A feeds the QD write burst */
    if (ch == 0 && m->qd.tx_active && m->qd.tx_len < QD_TX_MAX - 2)
      m->qd.tx[m->qd.tx_len++] = v;
    return;
  }
  if (m->sio[ch].ptr) {
    int r = m->sio[ch].ptr;
    m->sio[ch].ptr = 0;
    m->sio[ch].wr[r] = v;
    if (r == 3 && (v & 0x10)) { m->sio[ch].hunt = 1; m->sio[ch].prev = -1; }
    sio_onctl(m, ch, r, v);
    return;
  }
  m->sio[ch].wr[0] = v & 0xf8;
  m->sio[ch].ptr = v & 7;
  cmd = (v >> 3) & 7;
  if (cmd == 3) { /* channel reset */
    uint8_t wr2 = m->sio[1].wr[2];
    memset(m->sio[ch].wr, 0, sizeof(m->sio[ch].wr));
    m->sio[ch].ptr = 0; m->sio[ch].hunt = 1;
    m->sio[ch].prev = -1; m->sio[ch].overrun = 0;
    m->sio[ch].fifo_n = 0;
    m->sio[1].wr[2] = wr2;
    sio_onctl(m, ch, -1, 0);
  } else if (cmd == 2) m->sio[ch].overrun = 0;
}

/* ---- I/O ports ---- */
static uint8_t io_inp(void *ctx, uint16_t port) {
  mz1500_t *m = (mz1500_t *)ctx;
  int p = port & 0xff;
  if (p >= 0xf4 && p <= 0xf7) return sio_read(m, p - 0xf4);
  /* MZ-1R18 RAM FILE: IN EAh reads ramfile[addr++] (I/O map).
   * Without the board the port reads FFh, which is how
   * MZ-5Z001 BASIC's startup probe (write 5Ah at 0000h, read
   * it back) decides "RAM:Not ready" (measured 2026-12-25). */
  if (p == 0xea && m->ramfile_present)
    return m->ramfile[m->ramfile_addr++];
  return 0xff; /* FEh printer: not connected; EBh is write-only */
}
static void banks_reset(mz1500_t *m) {
  m->rom_on = 1; m->vio_on = 1; m->lock = 0;
}
static void io_outp(void *ctx, uint16_t port, uint8_t v) {
  mz1500_t *m = (mz1500_t *)ctx;
  int p = port & 0xff;
  /* MZ-1R18 RAM FILE (I/O map): OUT EAh writes ramfile[addr++];
   * OUT EBh loads the address counter, upper byte from the
   * address bus A15-A8 (the port's high byte, i.e. B in
   * OUT (C),A) and lower byte from the data.  Writes to an
   * absent board are ignored, counter included. */
  if (p == 0xea) {
    if (m->ramfile_present) m->ramfile[m->ramfile_addr++] = v;
    return;
  }
  if (p == 0xeb) {
    if (m->ramfile_present)
      m->ramfile_addr = (uint16_t)((port & 0xff00) | v);
    return;
  }
  if (p == 0xe5) { m->pcg_on = 1; m->pcg_plane = (v & 3) - 1; return; }
  if (p == 0xe6) { m->pcg_on = 0; return; }
  if (p == 0xe4) m->pcg_on = 0; /* falls through to banks_reset */
  if (p == 0xe9 || p == 0xf2 || p == 0xf3) { /* SN76489 x2 */
    int mask = p == 0xe9 ? 3 : p == 0xf2 ? 1 : 2;
    /* Queued with its CPU time; mz1500_audio() applies it at the
     * sample it falls in (debug accessors flush up to cpu.t). */
    audio_event(m, m->cpu.t, 0, mask, v);
    if (m->psg_log_n < 512) {
      m->psg_log[m->psg_log_n].t = m->cpu.t;
      m->psg_log[m->psg_log_n].mask = (uint8_t)mask;
      m->psg_log[m->psg_log_n].value = v;
      m->psg_log_n++;
    }
    m->psg_log_total++;
    return;
  }
  if (p == 0xf0) {
    if (m->pri != (v & 3)) { m->pri = v & 3; m->render_dirty_global = 1; }
    return;
  }
  if (p == 0xf1) {
    if (m->pal[(v >> 4) & 7] != (v & 7)) {
      m->pal[(v >> 4) & 7] = v & 7;
      m->render_dirty_global = 1;
    }
    return;
  }
  if (p >= 0xf4 && p <= 0xf7) { sio_write(m, p - 0xf4, v); return; }
  if (p == 0xfc) { /* Z80 PIO port A control */
    /* Deviation from mzplayer (it only decodes the enable word):
     * a title initialises the PIO with the full sequence
     * 00 CF 3F B7 EF (vector, mode 3, direction, interrupt control
     * with mask following, mask), and its BGM driver runs from
     * the timer interrupt.  Decoding only xxxx0011 left the
     * interrupt disabled and the game silent (measured
     * 2026-12-18: no PSG writes at all during gameplay).
     * Control words: xxxxxxx0 vector; MMxxxx11 mode (mode 3 is
     * followed by a direction byte); xxxx0011 interrupt
     * enable/disable (D7); EIxxM111 interrupt control (D7 =
     * enable, D4 = mask byte follows). */
    if (m->pio_expect) { m->pio_expect = 0; return; }
    if (!(v & 1)) m->pio_vec = v;
    else if ((v & 15) == 15 && (v & 0xc0) == 0xc0)
      m->pio_expect = 1; /* mode 3: direction byte follows */
    else if ((v & 15) == 3 || (v & 15) == 7) {
      m->pio_en = (v & 0x80) != 0;
      if ((v & 15) == 7 && (v & 0x10)) m->pio_expect = 2;
      if (!m->pio_en && m->pio_pend) {
        m->pio_pend = 0;
        z80_irq(&m->cpu, -1);
      }
    }
    return;
  }
  switch (p) {
    case 0xe0: m->rom_on = 0; return;
    case 0xe1: if (!m->lock) m->vio_on = 0; return;
    case 0xe2: m->rom_on = 1; return;
    case 0xe3: if (!m->lock) m->vio_on = 1; return;
    case 0xe4: banks_reset(m); return;
    default: return; /* FEh/FFh printer: not connected */
  }
}

/* ---- video: text + PCG, correct F0 priority (SPEC.md section 3) ----
 * Four pixels at a time in one uint32 (one colour-index byte per
 * pixel, first pixel in the low byte): the per-pixel loop was the
 * single largest cost on the PSP-1000 (host profile 2026-12-19:
 * render 41% of frame time).  Output is bit-identical to the
 * per-pixel compositing: pri2=1 PCG over text, pri2=0 text fg
 * over PCG over text bg.  With pal565 != NULL the packed colours
 * go through a 64-entry pair table (two RGB565 pixels per store,
 * machine palette folded in) instead of the indexed framebuffer,
 * so a 565 frontend skips the indexed write + read-back +
 * conversion traffic entirely. */
static const uint32_t exp_bit[16] = { /* nibble -> bytes 0/1, MSB first */
  0x00000000u, 0x01000000u, 0x00010000u, 0x01010000u,
  0x00000100u, 0x01000100u, 0x00010100u, 0x01010100u,
  0x00000001u, 0x01000001u, 0x00010001u, 0x01010001u,
  0x00000101u, 0x01000101u, 0x00010101u, 0x01010101u
};
static const uint32_t exp_mask[16] = { /* nibble -> bytes 0x00/0xff */
  0x00000000u, 0xff000000u, 0x00ff0000u, 0xffff0000u,
  0x0000ff00u, 0xff00ff00u, 0x00ffff00u, 0xffffff00u,
  0x000000ffu, 0xff0000ffu, 0x00ff00ffu, 0xffff00ffu,
  0x0000ffffu, 0xff00ffffu, 0x00ffffffu, 0xffffffffu
};
static uint32_t half_colors(int tbn, int gbn, int rbn, int bbn,
                            uint32_t fg_rep, uint32_t bg_rep, int pri2) {
  uint32_t tbm = exp_mask[tbn];
  uint32_t pc = (exp_bit[gbn] << 2) | (exp_bit[rbn] << 1) | exp_bit[bbn];
  uint32_t pcm = exp_mask[gbn] | exp_mask[rbn] | exp_mask[bbn];
  if (pri2)
    return pc | (((fg_rep & tbm) | (bg_rep & ~tbm)) & ~pcm);
  return (fg_rep & tbm) | (pc & ~tbm) | (bg_rep & ~tbm & ~pcm);
}
/* Same compositing with colours packed in 3-bit fields (pixel i
 * at bits 3i), for the RGB565 path: a pixel pair's pair-table
 * index is then just packed & 0x3f / (packed >> 6) & 0x3f. */
static const uint32_t exp_bit3[16] = {
  0x000u, 0x200u, 0x040u, 0x240u, 0x008u, 0x208u, 0x048u, 0x248u,
  0x001u, 0x201u, 0x041u, 0x241u, 0x009u, 0x209u, 0x049u, 0x249u
};
static const uint32_t exp_mask3[16] = {
  0x000u, 0xe00u, 0x1c0u, 0xfc0u, 0x038u, 0xe38u, 0x1f8u, 0xff8u,
  0x007u, 0xe07u, 0x1c7u, 0xfc7u, 0x03fu, 0xe3fu, 0x1ffu, 0xfffu
};
static uint32_t half_colors3(int tbn, int gbn, int rbn, int bbn,
                             uint32_t fg_rep, uint32_t bg_rep, int pri2) {
  uint32_t tbm = exp_mask3[tbn];
  uint32_t pc = (exp_bit3[gbn] << 2) | (exp_bit3[rbn] << 1) |
                exp_bit3[bbn];
  uint32_t pcm = exp_mask3[gbn] | exp_mask3[rbn] | exp_mask3[bbn];
  if (pri2)
    return pc | (((fg_rep & tbm) | (bg_rep & ~tbm)) & ~pcm);
  return (fg_rep & tbm) | (pc & ~tbm) | (bg_rep & ~tbm & ~pcm);
}
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define STORE32(v) __builtin_bswap32(v)
#else
#define STORE32(v) (v)
#endif
static void render_to(mz1500_t *m, uint32_t *dst,
                      const uint16_t *pal565) {
  int y, cx;
  int pri2 = (m->pri & 2) != 0;
  int pcg_on = (m->pri & 1) != 0;
  uint32_t pair[64];
  int pal_id = 1, i;
  if (pal565) {
    for (i = 0; i < 64; i++)
      pair[i] = (uint32_t)pal565[m->pal[i & 7]] |
                ((uint32_t)pal565[m->pal[(i >> 3) & 7]] << 16);
  } else {
    for (i = 0; i < 8; i++) if (m->pal[i] != i) pal_id = 0;
  }
  /* Per text row, cell attributes/pattern indices are decoded
   * once and reused for the 8 scanlines (they were reloaded and
   * recomputed per scanline before; PSP-1000 frame budget). */
  for (y = 0; y < MZ1500_FB_H / 8; y++) {
    const uint8_t *vr = &m->vram[y * 40];
    uint32_t rep = pal565 ? 0x249u : 0x01010101u;
    uint16_t cgbase[40];
    int pat8[40];
    uint8_t on[40], fgc[40], bgc[40];
    uint32_t fg_rep_a[40], bg_rep_a[40];
    int fy;
    for (cx = 0; cx < 40; cx++) {
      uint8_t at = vr[0x800 + cx];
      uint8_t c00 = vr[0xc00 + cx];
      cgbase[cx] = (uint16_t)(((((at & 0x80) << 1) | vr[cx]) * 8) & 0xfff);
      pat8[cx] = (vr[0x400 + cx] | ((c00 & 0xc0) << 2)) * 8;
      on[cx] = (uint8_t)(pcg_on && (c00 & 8)); /* PCGE */
      fgc[cx] = (uint8_t)((at >> 4) & 7);
      bgc[cx] = (uint8_t)(at & 7);
      fg_rep_a[cx] = (uint32_t)fgc[cx] * rep;
      bg_rep_a[cx] = (uint32_t)bgc[cx] * rep;
    }
    for (fy = 0; fy < 8; fy++) {
    uint32_t *d = dst + (y * 8 + fy) *
                  (pal565 ? MZ1500_FB_W / 2 : MZ1500_FB_W / 4);
    for (cx = 0; cx < 40; cx++) {
      uint32_t fg_rep = fg_rep_a[cx];
      uint32_t bg_rep = bg_rep_a[cx];
      uint8_t tb = m->cg[cgbase[cx] + fy];
      int pa = pat8[cx] + fy;
      uint8_t gb = on[cx] ? m->pcg[2][pa] : 0;
      uint8_t rb = on[cx] ? m->pcg[1][pa] : 0;
      uint8_t bb = on[cx] ? m->pcg[0][pa] : 0;
      uint32_t h0, h1;
      if ((tb == 0 || tb == 0xff) && !(gb | rb | bb)) {
        /* Solid cell (no PCG pixels): one colour throughout,
         * either priority.  Common for margins/background. */
        if (pal565) {
          uint32_t w = STORE32(pair[(tb ? fgc[cx] : bgc[cx]) * 9]);
          *d++ = w; *d++ = w; *d++ = w; *d++ = w;
        } else if (pal_id) {
          uint32_t w = STORE32(tb ? fg_rep : bg_rep);
          *d++ = w; *d++ = w;
        } else {
          uint32_t c = m->pal[tb ? fgc[cx] : bgc[cx]];
          uint32_t w = STORE32(c * 0x01010101u);
          *d++ = w; *d++ = w;
        }
        continue;
      }
      if (pal565) {
        h0 = half_colors3(tb >> 4, gb >> 4, rb >> 4, bb >> 4,
                          fg_rep, bg_rep, pri2);
        h1 = half_colors3(tb & 15, gb & 15, rb & 15, bb & 15,
                          fg_rep, bg_rep, pri2);
        *d++ = STORE32(pair[h0 & 0x3f]);
        *d++ = STORE32(pair[(h0 >> 6) & 0x3f]);
        *d++ = STORE32(pair[h1 & 0x3f]);
        *d++ = STORE32(pair[(h1 >> 6) & 0x3f]);
        continue;
      }
      h0 = half_colors(tb >> 4, gb >> 4, rb >> 4, bb >> 4,
                       fg_rep, bg_rep, pri2);
      h1 = half_colors(tb & 15, gb & 15, rb & 15, bb & 15,
                       fg_rep, bg_rep, pri2);
      if (pal_id) {
        *d++ = STORE32(h0);
        *d++ = STORE32(h1);
      } else {
        uint8_t *b = (uint8_t *)d;
        b[0] = m->pal[h0 & 7]; b[1] = m->pal[(h0 >> 8) & 7];
        b[2] = m->pal[(h0 >> 16) & 7]; b[3] = m->pal[(h0 >> 24) & 7];
        b[4] = m->pal[h1 & 7]; b[5] = m->pal[(h1 >> 8) & 7];
        b[6] = m->pal[(h1 >> 16) & 7]; b[7] = m->pal[(h1 >> 24) & 7];
        d += 2;
      }
    }
    }
  }
}
static void render(mz1500_t *m) { render_to(m, (uint32_t *)m->fb, NULL); }
void mz1500_render_indexed(mz1500_t *m) { if (m) render(m); }
void mz1500_render_rgb565(mz1500_t *m, uint32_t *dst,
                          const uint16_t pal565[8]) {
  if (m && dst && pal565) render_to(m, dst, pal565);
}
void mz1500_render_invalidate(mz1500_t *m) {
  if (m) m->render_dirty_global = 1;
}
/* Dirty-cell RGB565 render: dst must hold the previous frame
 * (same buffer every call).  Only cells whose VRAM bytes or
 * whose PCG pattern bytes changed since the last cached render
 * are redrawn; palette/priority/font changes and explicit
 * invalidation force a full render.  Output is pixel-identical
 * to mz1500_render_rgb565().  Gameplay on PSP-1000
 * measured render 7.5 ms/frame full-screen (2026-12-19 perf
 * log) against a 16.688 ms budget; its screen is mostly static
 * between character moves, so this is the co-bottleneck fix. */
void mz1500_render_rgb565_cached(mz1500_t *m, uint32_t *dst,
                                 const uint16_t pal565[8]) {
  int y, cx, i;
  int pri2, pcg_on;
  uint32_t pair[64];
  if (!m || !dst || !pal565) return;
  if (m->render_dirty_global) {
    render_to(m, dst, pal565);
    m->render_dirty_global = 0;
    memset(m->cell_dirty, 0, sizeof(m->cell_dirty));
    memset(m->pcg_pat_dirty, 0, sizeof(m->pcg_pat_dirty));
    return;
  }
  pri2 = (m->pri & 2) != 0;
  pcg_on = (m->pri & 1) != 0;
  for (i = 0; i < 64; i++)
    pair[i] = (uint32_t)pal565[m->pal[i & 7]] |
              ((uint32_t)pal565[m->pal[(i >> 3) & 7]] << 16);
  for (y = 0; y < MZ1500_FB_H / 8; y++) {
    const uint8_t *vr = &m->vram[y * 40];
    int list[40], n = 0, fy, k;
    uint16_t cgbase[40];
    int pat8[40];
    uint8_t on[40], fgc[40], bgc[40];
    uint32_t fg_rep_a[40], bg_rep_a[40];
    for (cx = 0; cx < 40; cx++) {
      int cell = y * 40 + cx;
      if (!m->cell_dirty[cell]) {
        uint8_t c00;
        if (!pcg_on) continue;
        c00 = vr[0xc00 + cx];
        if (!(c00 & 8)) continue; /* PCGE off: pattern unused */
        if (!m->pcg_pat_dirty[vr[0x400 + cx] | ((c00 & 0xc0) << 2)])
          continue;
      }
      list[n++] = cx;
    }
    if (!n) continue;
    for (k = 0; k < n; k++) {
      uint8_t at, c00;
      cx = list[k];
      at = vr[0x800 + cx];
      c00 = vr[0xc00 + cx];
      cgbase[cx] = (uint16_t)(((((at & 0x80) << 1) | vr[cx]) * 8) & 0xfff);
      pat8[cx] = (vr[0x400 + cx] | ((c00 & 0xc0) << 2)) * 8;
      on[cx] = (uint8_t)(pcg_on && (c00 & 8));
      fgc[cx] = (uint8_t)((at >> 4) & 7);
      bgc[cx] = (uint8_t)(at & 7);
      fg_rep_a[cx] = (uint32_t)fgc[cx] * 0x249u;
      bg_rep_a[cx] = (uint32_t)bgc[cx] * 0x249u;
    }
    for (fy = 0; fy < 8; fy++) {
      uint32_t *row = dst + (y * 8 + fy) * (MZ1500_FB_W / 2);
      for (k = 0; k < n; k++) {
        uint32_t *d;
        uint32_t fg_rep, bg_rep, h0, h1;
        uint8_t tb, gb, rb, bb;
        int pa;
        cx = list[k];
        d = row + cx * 4;
        fg_rep = fg_rep_a[cx];
        bg_rep = bg_rep_a[cx];
        tb = m->cg[cgbase[cx] + fy];
        pa = pat8[cx] + fy;
        gb = on[cx] ? m->pcg[2][pa] : 0;
        rb = on[cx] ? m->pcg[1][pa] : 0;
        bb = on[cx] ? m->pcg[0][pa] : 0;
        if ((tb == 0 || tb == 0xff) && !(gb | rb | bb)) {
          uint32_t w = STORE32(pair[(tb ? fgc[cx] : bgc[cx]) * 9]);
          d[0] = w; d[1] = w; d[2] = w; d[3] = w;
          continue;
        }
        h0 = half_colors3(tb >> 4, gb >> 4, rb >> 4, bb >> 4,
                          fg_rep, bg_rep, pri2);
        h1 = half_colors3(tb & 15, gb & 15, rb & 15, bb & 15,
                          fg_rep, bg_rep, pri2);
        d[0] = STORE32(pair[h0 & 0x3f]);
        d[1] = STORE32(pair[(h0 >> 6) & 0x3f]);
        d[2] = STORE32(pair[h1 & 0x3f]);
        d[3] = STORE32(pair[(h1 >> 6) & 0x3f]);
      }
    }
  }
  memset(m->cell_dirty, 0, sizeof(m->cell_dirty));
  memset(m->pcg_pat_dirty, 0, sizeof(m->pcg_pat_dirty));
}

/* ---- lifecycle ---- */
static void power_on(mz1500_t *m) {
  int i;
  m->pcg_on = 0;
  m->pcg_plane = -1;
  for (i = 0; i < 8; i++) m->pal[i] = (uint8_t)i;
  m->pri = 0;
  banks_reset(m);
  z80_reset(&m->cpu);
  z80_irq(&m->cpu, -1);
  m->pa = 0xff; m->pc8255 = 0; m->mon_pulse = 0;
  m->ppi_mode = 0x9b; m->e008 = 0;
  pit8253_init(&m->pit, m, pit_onout);
  m->pit_t = m->cpu.t;
  m->blink_from = m->cpu.t;
  m->blink_bit = 0;
  m->frame_base = m->cpu.t - (m->cpu.t % MZ1500_FRAME_T);
  m->tempo_base = m->cpu.t - (m->cpu.t % TEMPO_T);
  m->motor = 0;
  m->pio_en = 0; m->pio_vec = 0; m->pio_pend = 0; m->pio_expect = 0;
  m->c0_due = 0;
  m->snd_on = 0; m->snd_level = 0; m->snd_next = 0; m->snd_half = 0;
  for (i = 0; i < 2; i++) {
    memset(m->sio[i].wr, 0, sizeof(m->sio[i].wr));
    m->sio[i].ptr = 0; m->sio[i].hunt = 1;
    m->sio[i].prev = -1; m->sio[i].overrun = 0;
    m->sio[i].pin_dcd = 1; m->sio[i].pin_cts = 1;
    m->sio[i].fifo_n = 0;
    psg_reset(m, i);
  }
  m->qd.track_len = 0; m->qd.inserted = 0; m->qd.motor = 0;
  m->qd.homed = 0; m->qd.dtr_on = 0; m->qd.protect = 1;
  m->qd.dirty = 0; m->qd.ptr = 0; m->qd.tx_len = 0; m->qd.tx_active = 0;
  m->qd.next_t = m->qd.last_t = m->qd.start_t = 0;
  m->audio_rate = 44100;
  m->psg_log_n = 0; m->psg_log_total = 0;
  m->audio_ev_head = 0; m->audio_ev_n = 0;
  m->audio_t_fixed = 0; m->audio_started = 0;
  m->spk_level = 0; m->spk_filt = 0;
  m->psg_filt[0] = m->psg_filt[1] = 0;
  m->dc_xp[0] = m->dc_xp[1] = m->dc_yp[0] = m->dc_yp[1] = 0;
  m->render_dirty_global = 1;
  render(m);
}

mz1500_t *mz1500_create(void) {
  mz1500_t *m = (mz1500_t *)calloc(1, sizeof(*m));
  uint32_t s;
  int i;
  if (!m) return NULL;
  /* RAM starts at zero (mzplayer MZ1500 constructor).  VRAM characters
   * start at the same pseudo-random fill mzplayer uses (seed 5EEDh
   * with zero RAM), colours white on blue (71h). */
  s = 0x5eed;
  for (i = 0; i < 0x800; i++) {
    s = s * 1103515245u + 12345u;
    m->vram[i] = (uint8_t)(s >> 24);
  }
  memset(m->vram + 0x800, 0x71, 0x800);
  memcpy(m->monitor, mz1500_rom_monitor, 4096);
  memcpy(m->ext, mz1500_rom_monitor + 4096, 6144);
  m->has_ext = 1;
  { /* Patch the bundled monitor only (rom_data.c is GENERATED):
     * its ext area F15A-F317h is all 00h, so F15Ah "WAIT KEY IN
     * 'Y'" (genuine monitor entry, called by some two-stage
     * loaders before EA0Eh QD BOOT) fell through and the same disk
     * reloaded in a ~172-frame loop, making manual swap succeed
     * only in a narrow window (measured 2026-12-18).  Install a
     * Y-wait there: save AF and 8255 PA, select key row 1, wait
     * for bit7 (Y, active low), restore PA and AF, return.
     * mz1500_set_rom() replaces ext wholesale, so a genuine ROM
     * override is unaffected by this patch. */
    static const uint8_t y_wait[23] = {
      0xf5,                   /* PUSH AF */
      0x3a, 0x00, 0xe0,       /* LD A,(E000h) ; 8255 PA */
      0xf5,                   /* PUSH AF */
      0x3e, 0x01,             /* LD A,01h ; key row 1 */
      0x32, 0x00, 0xe0,       /* LD (E000h),A */
      0x3a, 0x01, 0xe0,       /* loop: LD A,(E001h) ; 8255 PB */
      0xcb, 0x7f,             /* BIT 7,A ; Y, active low */
      0x20, 0xf9,             /* JR NZ,loop */
      0xf1,                   /* POP AF */
      0x32, 0x00, 0xe0,       /* LD (E000h),A ; restore PA */
      0xf1,                   /* POP AF */
      0xc9                    /* RET */
    };
    memcpy(m->ext + 0x95a, y_wait, sizeof(y_wait)); /* F15Ah */
  }
  { /* Patch the bundled monitor only: the genuine monitor holds
     * the MUSIC note-length table at 029Ch (length digit 0-9 ->
     * 1,2,3,4,6,8,12,16,24,32; duration = value x tempo ticks),
     * and MML sound drivers read it from ROM (a title's driver:
     * LD HL,029Ch / ADD HL,BC / LD E,(HL)).  The bundled monitor
     * has code there instead, so a title's jingle notes lasted
     * ~68 frames each and length-5 notes computed duration
     * 0 x tempo - gate, underflowing to ~65533 ticks -- one BGM
     * note droning for minutes (measured 2026-12-18; with a
     * genuine ROM the same notes step every ~4 frames).
     * Install the table at 029Ch.  That overwrites the RET
     * ending the clear-screen routine at 0278h and an uncalled
     * variant routine at 029Dh, so redirect the routine's tail
     * (LD (1194h),A / RET at 0299h) through a stub in the zero
     * padding at 0F00h.  mz1500_set_rom() replaces the monitor
     * wholesale, so a genuine ROM override is unaffected. */
    static const uint8_t len_table[10] = {
      1, 2, 3, 4, 6, 8, 12, 16, 24, 32
    };
    static const uint8_t tail_stub[4] = {
      0x32, 0x94, 0x11,       /* LD (1194h),A */
      0xc9                    /* RET */
    };
    m->monitor[0x299] = 0xc3; /* JP 0F00h (was LD (1194h),A) */
    m->monitor[0x29a] = 0x00;
    m->monitor[0x29b] = 0x0f;
    memcpy(m->monitor + 0x29c, len_table, sizeof(len_table));
    memcpy(m->monitor + 0xf00, tail_stub, sizeof(tail_stub));
  }
  { /* Patch the bundled monitor only: the genuine monitor entry
     * 0DA6h waits for a VBLANK edge (8255 port C bit 7, E002h),
     * but the bundled monitor is all 00h there, so callers fell
     * through instantly (a title's miss animation ran in 5
     * frames instead of the genuine-ROM duration, measured
     * 2026-12-25).  Install a 17-byte equivalent wait in the
     * zero area at 0DA6h: wait for bit 7 low, then high (one
     * edge), preserving AF.  mz1500_set_rom() replaces the
     * monitor wholesale, so a genuine ROM is unaffected. */
    static const uint8_t vblank_wait[17] = {
      0xf5,                   /* PUSH AF */
      0x3a, 0x02, 0xe0,       /* wait_lo: LD A,(E002h) */
      0xe6, 0x80,             /* AND 80h ; VBLANK bit */
      0x28, 0xf9,             /* JR Z,wait_lo */
      0x3a, 0x02, 0xe0,       /* wait_hi: LD A,(E002h) */
      0xe6, 0x80,             /* AND 80h */
      0x20, 0xf9,             /* JR NZ,wait_hi */
      0xf1,                   /* POP AF */
      0xc9                    /* RET */
    };
    memcpy(m->monitor + 0xda6, vblank_wait, sizeof(vblank_wait));
  }
  { /* Patch the bundled monitor only: the 001Bh key-input entry
     * (JP 033Fh) returns with no delay when a key is down, while
     * the genuine monitor delays on every call (about 20k T,
     * the 0372h-count loop inside 033Fh, which the bundled scan
     * only runs when no key is down).  a title's castle-select
     * cursor therefore ran far too fast while a key was held
     * (measured 2026-12-25).  Redirect 001Bh to a 21-byte stub
     * in the zero padding at 094Ah: call the existing scan, and
     * only when it reports a key (A != 0) run the same 0372h
     * delay loop before returning, preserving AF/BC.
     * mz1500_set_rom() replaces the monitor wholesale, so a
     * genuine ROM override is unaffected. */
    static const uint8_t key_delay[21] = {
      0xcd, 0x3f, 0x03,       /* CALL 033Fh ; existing key scan */
      0xf5,                   /* PUSH AF */
      0xb7,                   /* OR A ; key down? */
      0x28, 0x0c,             /* JR Z,no_key */
      0xc5,                   /* PUSH BC */
      0x01, 0x72, 0x03,       /* LD BC,0372h */
      0x0b,                   /* delay: DEC BC */
      0x78,                   /* LD A,B */
      0xb1,                   /* OR C */
      0x20, 0xfb,             /* JR NZ,delay */
      0xc1,                   /* POP BC */
      0xf1,                   /* POP AF */
      0xc9,                   /* RET */
      0xf1,                   /* no_key: POP AF */
      0xc9                    /* RET */
    };
    m->monitor[0x1c] = 0x4a;  /* 001Bh: JP 094Ah (was JP 033Fh) */
    m->monitor[0x1d] = 0x09;
    memcpy(m->monitor + 0x94a, key_delay, sizeof(key_delay));
  }
  { /* Patch the bundled monitor only: the genuine melody
     * start/stop entries 02ABh (load RATIO from 11A1h, then
     * start), 02AEh (start with HL = RATIO) and 02BEh (stop)
     * overlap the bundled monitor's scroll tail (02A8h-) and
     * cursor-address calculation (02B6h-02CBh), so MZ-5Z001
     * BASIC (a title) calling them corrupted the
     * screen (measured 2026-12-25).  Relocate the scroll tail
     * to the zero padding at 0B20h and the cursor calculation
     * to 0B40h, put an equivalent 19-byte melody-start stub at
     * 0B2Dh (reject RATIO < 0100h, load 8253 counter 0 from HL,
     * unmask the speaker via E008h, as the bundled 0463h does
     * for the 0044h vector), and inline the 10-byte melody stop
     * at 02BEh (8253 counter-0 control 36h, mask via E008h, as
     * the bundled 047Bh does for the 0047h vector), ending at
     * 02C7h with 02CCh onwards unchanged.  mz1500_set_rom()
     * replaces the monitor wholesale, so a genuine ROM
     * override is unaffected. */
    static const uint8_t scroll_tail[13] = {
      0x62,                   /* LD H,D */
      0x6b,                   /* LD L,E */
      0x13,                   /* INC DE */
      0x36, 0x00,             /* LD (HL),00h */
      0x01, 0x27, 0x00,       /* LD BC,0027h */
      0xed, 0xb0,             /* LDIR */
      0xc3, 0x00, 0x0b        /* JP 0B00h (its RET returns) */
    };
    static const uint8_t melody_start[19] = {
      0x7c,                   /* LD A,H */
      0xb7,                   /* OR A ; RATIO < 0100h? */
      0xc8,                   /* RET Z ; no output */
      0x7d,                   /* LD A,L */
      0x32, 0x04, 0xe0,       /* LD (E004h),A ; 8253 counter 0 lo */
      0x7c,                   /* LD A,H */
      0x32, 0x04, 0xe0,       /* LD (E004h),A ; counter 0 hi */
      0x3e, 0x01,             /* LD A,01h */
      0x32, 0x08, 0xe0,       /* LD (E008h),A ; speaker unmask */
      0xc9                    /* RET */
    };
    static const uint8_t cursor_calc[22] = {
      0x3a, 0x72, 0x11,       /* LD A,(1172h) ; cursor row */
      0x6f,                   /* LD L,A */
      0x26, 0x00,             /* LD H,00h */
      0x29, 0x29, 0x29,       /* ADD HL,HL x3 */
      0x54,                   /* LD D,H */
      0x5d,                   /* LD E,L */
      0x29, 0x29,             /* ADD HL,HL x2 */
      0x19,                   /* ADD HL,DE ; row x 40 */
      0x3a, 0x71, 0x11,       /* LD A,(1171h) ; cursor column */
      0x5f,                   /* LD E,A */
      0x16, 0xd0,             /* LD D,D0h */
      0x19,                   /* ADD HL,DE ; + D000h */
      0xc9                    /* RET */
    };
    static const uint8_t melody_stop[10] = {
      0x3e, 0x36,             /* LD A,36h */
      0x32, 0x07, 0xe0,       /* LD (E007h),A ; 8253 control */
      0xaf,                   /* XOR A */
      0x32, 0x08, 0xe0,       /* LD (E008h),A ; speaker mask */
      0xc9                    /* RET */
    };
    memcpy(m->monitor + 0xb20, scroll_tail, sizeof(scroll_tail));
    memcpy(m->monitor + 0xb2d, melody_start, sizeof(melody_start));
    memcpy(m->monitor + 0xb40, cursor_calc, sizeof(cursor_calc));
    m->monitor[0x2a8] = 0xc3; /* JP 0B20h (scroll tail) */
    m->monitor[0x2a9] = 0x20;
    m->monitor[0x2aa] = 0x0b;
    m->monitor[0x2ab] = 0x2a; /* LD HL,(11A1h) ; RATIO */
    m->monitor[0x2ac] = 0xa1;
    m->monitor[0x2ad] = 0x11;
    m->monitor[0x2ae] = 0xc3; /* JP 0B2Dh (melody start) */
    m->monitor[0x2af] = 0x2d;
    m->monitor[0x2b0] = 0x0b;
    /* 02B1h-02B5h keep the old scroll-tail bytes, now unreached. */
    m->monitor[0x2b6] = 0xc3; /* JP 0B40h (cursor calculation) */
    m->monitor[0x2b7] = 0x40;
    m->monitor[0x2b8] = 0x0b;
    /* 02B9h-02BDh keep the old cursor bytes, now unreached. */
    memcpy(m->monitor + 0x2be, melody_stop, sizeof(melody_stop));
    /* 02C8h-02CBh keep the old cursor tail, now unreached;
     * 02CCh onwards is unchanged. */
  }

  { /* Patch the bundled monitor only: MZ-5Z001 BASIC scans the
     * key matrix itself but converts scan index
     * L = row*8 + (7-bit) (rows 1-6, so L = 08h-37h) to a
     * display code through tables it reads from monitor ROM
     * with the ROM banked in: normal at 0BEAh+L, shift at
     * 0C2Ah+L, graph at 0C6Ah+L, kana at 0CE9h+L (table
     * pointers in its RAM work area at 0A20h/0A32h/0A66h/
     * 0A44h), then calls 0BCEh to convert display code to
     * ASCII.  The bundled monitor has its own conversion
     * tables elsewhere (0860h/08B0h scan tables, 0660h
     * ASCII->display, 0760h display->ASCII; its 0BB9h/0BCEh
     * entries are already equivalent for all 256 codes,
     * measured 2026-12-25) but zeros/other code at the
     * genuine table addresses, so BASIC input echoed blanks
     * or garbage (Y read F0h = no key) and a title's
     * "RAM FILE (Y/N)" prompt never accepted an
     * answer, while its earlier F1/any-key waits (RAM-side
     * tables) worked.  Install the four 48-entry tables
     * (rows 1-6; row 0/7 use BASIC's RAM tables) at
     * 0BF2h/0C32h/0C72h/0CF1h.  The normal table is exactly
     * the bundled scan table at 0860h mapped through its
     * ASCII->display conversion; the other faces are the
     * keyboard legends' display codes, verified key by key
     * (48 keys x 4 modes) against genuine-ROM BASIC echo.
     * Installing them overwrites the bundled 0C07h
     * display->ASCII routine and the 0BD1h ASCII->display
     * routine with its control-code table at 0BE7h, so both
     * are relocated into the zero padding at 0B56h/0B63h
     * (control table at 0B79h) and the 0BB9h/0BCEh jumps
     * retargeted; the melody/scroll/cursor stubs above
     * likewise moved from 0C14h-0C49h to 0B20h-0B55h.
     * mz1500_set_rom() replaces the monitor wholesale, so a
     * genuine ROM override is unaffected. */
    static const uint8_t key_normal[48] = {
      0x19, 0x1a, 0x55, 0x68, 0x69, 0xf0, 0xf0, 0xf0,
      0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
      0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,
      0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
      0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28,
      0x6b, 0x6a, 0x2a, 0x00, 0x20, 0x29, 0x2f, 0x2e
    };
    static const uint8_t key_shift[48] = {
      0x19, 0x1a, 0x55, 0x50, 0x80, 0xf0, 0xf0, 0xf0,
      0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
      0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,
      0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
      0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x52,
      0x59, 0xde, 0xdd, 0x00, 0x60, 0x54, 0x51, 0x57
    };
    static const uint8_t key_graph[48] = {
      0x3d, 0x5a, 0x6d, 0x36, 0x4a, 0xf0, 0xf0, 0xf0,
      0x72, 0x33, 0x5d, 0x71, 0x70, 0x46, 0x73, 0x53,
      0x3c, 0x1e, 0x5e, 0x78, 0x56, 0x43, 0x77, 0x76,
      0x5c, 0x41, 0x44, 0x1c, 0x32, 0x1d, 0x1f, 0x5f,
      0xd0, 0xd1, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7,
      0xdc, 0xdb, 0xda, 0x00, 0xd9, 0xd8, 0x42, 0x4d
    };
    static const uint8_t key_kana[48] = {
      0x86, 0x91, 0xa0, 0xb4, 0xb8, 0xf0, 0xf0, 0xf0,
      0x94, 0x9c, 0x84, 0x82, 0x96, 0x97, 0x87, 0x81,
      0xa2, 0x8e, 0xb0, 0xad, 0x8c, 0x8f, 0xab, 0xaa,
      0x98, 0x93, 0x9a, 0x92, 0x88, 0x90, 0x83, 0x8a,
      0xa3, 0x85, 0xa4, 0xa5, 0xa6, 0x95, 0x89, 0xa1,
      0xa9, 0xa8, 0xa7, 0x00, 0x8b, 0xaf, 0xae, 0xac
    };
    /* Relocated bundled routines (was 0C07h / 0BD1h). */
    static const uint8_t disp_to_ascii[13] = {
      0xe5,                   /* PUSH HL */
      0xd5,                   /* PUSH DE */
      0x5f,                   /* LD E,A */
      0x16, 0x00,             /* LD D,00h */
      0x21, 0x60, 0x07,       /* LD HL,0760h */
      0x19,                   /* ADD HL,DE */
      0x7e,                   /* LD A,(HL) */
      0xd1,                   /* POP DE */
      0xe1,                   /* POP HL */
      0xc9                    /* RET */
    };
    static const uint8_t ascii_to_disp[22] = {
      0xe5,                   /* PUSH HL */
      0xd5,                   /* PUSH DE */
      0x5f,                   /* LD E,A */
      0x16, 0x00,             /* LD D,00h */
      0xfe, 0x20,             /* CP 20h */
      0x30, 0x05,             /* JR NC,+5 */
      0x21, 0x79, 0x0b,       /* LD HL,0B79h (control table) */
      0x18, 0x03,             /* JR +3 */
      0x21, 0x60, 0x06,       /* LD HL,0660h */
      0x19,                   /* ADD HL,DE */
      0x7e,                   /* LD A,(HL) */
      0xd1,                   /* POP DE */
      0xe1,                   /* POP HL */
      0xc9                    /* RET */
    };
    static const uint8_t ctrl_table[20] = {
      0xf0, 0xf0, 0xf0, 0xf3, 0xf0, 0xf5, 0xf0, 0xf0,
      0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0, 0xf0,
      0xf0, 0xf0, 0xf0, 0xf0
    };
    memcpy(m->monitor + 0xb56, disp_to_ascii, sizeof(disp_to_ascii));
    memcpy(m->monitor + 0xb63, ascii_to_disp, sizeof(ascii_to_disp));
    memcpy(m->monitor + 0xb79, ctrl_table, sizeof(ctrl_table));
    m->monitor[0xbb9] = 0xc3; /* JP 0B63h (was JP 0BD1h) */
    m->monitor[0xbba] = 0x63;
    m->monitor[0xbbb] = 0x0b;
    m->monitor[0xbce] = 0xc3; /* JP 0B56h (was JP 0C07h) */
    m->monitor[0xbcf] = 0x56;
    m->monitor[0xbd0] = 0x0b;
    memcpy(m->monitor + 0xbf2, key_normal, sizeof(key_normal));
    memcpy(m->monitor + 0xc32, key_shift, sizeof(key_shift));
    memcpy(m->monitor + 0xc72, key_graph, sizeof(key_graph));
    memcpy(m->monitor + 0xcf1, key_kana, sizeof(key_kana));
  }
  { /* Patch the bundled extension ROM only: the genuine QD
     * boot hand-off passes BC=0300h to the loaded program, but
     * the bundled extension ROM never sets it, so MZ-5Z001
     * BASIC skipped its AUTO RUN (measured 2026-12-25 with
     * a title).  Two stubs in the zero area at
     * ED70h: the normal path at F57Eh (LD DE,F35Bh / PUSH DE /
     * JP (HL)) is redirected to set BC=0300h first, and the
     * relocation path at F671h is redirected to a stub that
     * repeats the original DE/BC/IX register setup, then
     * reuses the common tail at F696h (LDIR / POP DE / POP BC /
     * LD HL,1300h / JP CF00h) to copy a 9-byte CF00h stub that
     * adds LD BC,0300h between the LDIR and the bank switch.
     * The tape path at F67Fh is unchanged.  mz1500_set_rom()
     * replaces ext wholesale, so a genuine ROM override is
     * unaffected. */
    static const uint8_t qd_normal[8] = {
      0x01, 0x00, 0x03,       /* LD BC,0300h */
      0x11, 0x5b, 0xf3,       /* LD DE,F35Bh ; return address */
      0xd5,                   /* PUSH DE */
      0xe9                    /* JP (HL) */
    };
    static const uint8_t qd_reloc[35] = {
      0xed, 0x5b, 0x06, 0x11, /* LD DE,(1106h) */
      0xed, 0x4b, 0x04, 0x11, /* LD BC,(1104h) */
      0xdd, 0x2a, 0x08, 0x11, /* LD IX,(1108h) */
      0xc5,                   /* PUSH BC */
      0xd5,                   /* PUSH DE */
      0x21, 0x92, 0xed,       /* LD HL,ED92h ; CF00h stub below */
      0x11, 0x00, 0xcf,       /* LD DE,CF00h */
      0x01, 0x09, 0x00,       /* LD BC,0009h */
      0xc3, 0x96, 0xf6,       /* JP F696h ; LDIR/POP/HL/JP CF00h */
      /* ED92h: copied to CF00h and executed there. */
      0xed, 0xb0,             /* LDIR ; relocate the program */
      0x01, 0x00, 0x03,       /* LD BC,0300h */
      0xd3, 0xe0,             /* OUT (E0h),A ; monitor ROM off */
      0xdd, 0xe9              /* JP (IX) */
    };
    memcpy(m->ext + 0x570, qd_normal, sizeof(qd_normal)); /* ED70h */
    memcpy(m->ext + 0x578, qd_reloc, sizeof(qd_reloc));   /* ED78h */
    m->ext[0xd7e] = 0xc3;     /* F57Eh: JP ED70h */
    m->ext[0xd7f] = 0x70;
    m->ext[0xd80] = 0xed;
    m->ext[0xe71] = 0xc3;     /* F671h: JP ED78h */
    m->ext[0xe72] = 0x78;
    m->ext[0xe73] = 0xed;
  }
  { /* Patch the bundled extension ROM only: the genuine QD
     * read-next-file entry FA00h is all FFh in the bundled
     * extension ROM (FFh = RST 38h, so callers looped through
     * the interrupt handler beeping and never loaded).
     * Lode Runner's boot program calls it with (1130h)=03h,
     * (1132h)=destination, (1134h)=length to read the second
     * QD file ("LR DEMOFILE", 3000h bytes to 4000h) after the
     * monitor boot load, and HALTs on carry (measured
     * 2026-12-26: genuine ROM reaches the game, bundled
     * monitor never left the RST 38h loop).  Install a
     * 152-byte equivalent in the FFh area at FA00h: reject
     * (1130h) != 03h, start the QD and skip the files already
     * read via the bundled F4CDh (its (113Dh) count is
     * incremented by the boot load, and it leaves the next
     * file's info block at 10F0h), read the data block(s)
     * to (1132h) capped at
     * (1134h) bytes (type 03h chunks continue, 05h/07h end),
     * advancing (1132h)/(1134h), then motor off, increment
     * (113Dh), return carry clear; any timeout returns carry
     * set with the motor off.  Block reading reuses the
     * bundled F462h sync hunt and F44Ch byte read, consuming
     * the CRC and trailing sync byte as F492h does.
     * mz1500_set_rom() replaces ext wholesale, so a genuine
     * ROM override is unaffected. */
    static const uint8_t qd_fa00[152] = {
      0x3a, 0x30, 0x11, 0xfe, 0x03, 0x20, 0x34, 0xcd, 0xcd, 0xf4, 0x38, 0x2f,
      0x2a, 0x32, 0x11, 0xed, 0x4b, 0x34, 0x11, 0xcd, 0x44, 0xfa, 0x38, 0x23,
      0x22, 0x32, 0x11, 0xed, 0x43, 0x34, 0x11, 0x3a, 0xe5, 0x11, 0xfe, 0x03,
      0x28, 0xed, 0xfe, 0x05, 0x28, 0x04, 0xfe, 0x07, 0x20, 0x0d, 0x3e, 0x05,
      0xd3, 0xf7, 0xaf, 0xd3, 0xf7, 0x21, 0x3d, 0x11, 0x34, 0xb7, 0xc9, 0x3e,
      0x05, 0xd3, 0xf7, 0xaf, 0xd3, 0xf7, 0x37, 0xc9, 0xe5, 0xc5, 0xcd, 0x62,
      0xf4, 0x38, 0x49, 0xcd, 0x4c, 0xf4, 0x38, 0x44, 0x32, 0xe5, 0x11, 0xcd,
      0x4c, 0xf4, 0x38, 0x3c, 0x5f, 0xcd, 0x4c, 0xf4, 0x38, 0x36, 0x57, 0xc1,
      0xe1, 0x7a, 0xb3, 0x28, 0x16, 0xd5, 0xcd, 0x4c, 0xf4, 0xd1, 0x38, 0x26,
      0xf5, 0x78, 0xb1, 0x28, 0x06, 0xf1, 0x77, 0x23, 0x0b, 0x18, 0x01, 0xf1,
      0x1b, 0x18, 0xe6, 0xe5, 0xc5, 0xcd, 0x4c, 0xf4, 0x38, 0x0e, 0xcd, 0x4c,
      0xf4, 0x38, 0x09, 0xcd, 0x4c, 0xf4, 0x38, 0x04, 0xc1, 0xe1, 0xb7, 0xc9,
      0xc1, 0xe1, 0x37, 0xc9, 0xc1, 0xe1, 0x37, 0xc9
    };
    memcpy(m->ext + 0x1200, qd_fa00, sizeof(qd_fa00)); /* FA00h */
  }
  memcpy(m->cg, mz1500_rom_font, 4096);
  m->pcg_wait_t = 165; /* default PCG-RAM wait threshold */
  m->ramfile_present = 1; /* MZ-1R18 fitted by default (calloc
                             already zeroed its 64 KB) */
  z80_init(&m->cpu, m, mem_rd, mem_wr, io_inp, io_outp);
  m->cpu.ram = m->ram; /* direct-RAM fast path (z80.h) */
  power_on(m);
  return m;
}

void mz1500_destroy(mz1500_t *m) { free(m); }

void mz1500_reset(mz1500_t *m) {
  int inserted, track_len, protect, dirty, audio_rate;
  if (!m) return;
  /* Power-on state (palette/priority/PCG enable included: leaving
   * a previous title's F0/F1 in place hid BASIC under a solid
   * PCG plane), keeping the inserted QD media and audio rate.
   * Track bytes are not touched by power_on(), and neither is
   * the RAM FILE board (present flag, address counter, or its
   * 64 KB: the real board keeps its contents across reset). */
  inserted = m->qd.inserted; track_len = m->qd.track_len;
  protect = m->qd.protect; dirty = m->qd.dirty;
  audio_rate = m->audio_rate;
  power_on(m);
  m->qd.inserted = inserted; m->qd.track_len = track_len;
  m->qd.protect = protect; m->qd.dirty = dirty;
  m->audio_rate = audio_rate;
  m->started = 0;
}

int mz1500_get_rom(const mz1500_t *m, uint8_t *monitor, uint8_t *cgrom) {
  if (!m) return MZ1500_ERR_ARG;
  if (monitor) {
    memcpy(monitor, m->monitor, 4096);
    memcpy(monitor + 4096, m->ext, 6144);
  }
  if (cgrom) memcpy(cgrom, m->cg, 4096);
  return MZ1500_OK;
}

int mz1500_set_rom(mz1500_t *m, const uint8_t *monitor, const uint8_t *cgrom) {
  if (!m) return MZ1500_ERR_ARG;
  if (monitor) {
    memcpy(m->monitor, monitor, 4096);
    memcpy(m->ext, monitor + 4096, 6144);
    m->has_ext = 1;
  }
  if (cgrom) memcpy(m->cg, cgrom, 4096);
  m->render_dirty_global = 1; /* font may have changed */
  return MZ1500_OK;
}

/* ---- media ---- */
int mz1500_load_qd(mz1500_t *m, const uint8_t *data, size_t len) {
  return qd_insert_bytes(m, data, len, 0);
}
int mz1500_load_mzt_as_qd(mz1500_t *m, const uint8_t *data, size_t len) {
  return qd_insert_bytes(m, data, len, 1);
}
int mz1500_qd_export(mz1500_t *m, uint8_t *out, size_t *len) {
  static const uint8_t hdr[16] = { 0x2d, 0x51, 0x44, 0x20, 0x66, 0x6f,
    0x72, 0x6d, 0x61, 0x74, 0x2d, 0xff, 0xff, 0xff, 0xff, 0xff };
  size_t need = 16;
  int i;
  if (!m || !len) return MZ1500_ERR_ARG;
  if (!m->qd.inserted) { *len = 0; return MZ1500_ERR_ARG; }
  for (i = 0; i < m->qd.track_len; i++)
    if (m->qd.track[i] != 256) need++;
  if (!out) { *len = need; return MZ1500_OK; }
  if (*len < need) { *len = need; return MZ1500_ERR_ARG; }
  memcpy(out, hdr, 16);
  need = 16;
  for (i = 0; i < m->qd.track_len; i++)
    if (m->qd.track[i] != 256) out[need++] = (uint8_t)m->qd.track[i];
  *len = need;
  return MZ1500_OK;
}
void mz1500_qd_eject(mz1500_t *m) {
  if (!m) return;
  /* Full drive-side reset (mzplayer leaves dtrOn/motor state behind,
   * which breaks eject->insert; see file header).  dtr_on is kept:
   * the line is still asserted by the program, so the next insert
   * spins up in qd_install. */
  m->qd.inserted = 0; m->qd.track_len = 0;
  m->qd.motor = 0; m->qd.homed = 0; m->qd.ptr = 0;
  m->qd.dirty = 0; m->qd.tx_len = 0; m->qd.tx_active = 0;
  m->sio[0].pin_dcd = 1; m->sio[0].pin_cts = 1;
  m->sio[1].pin_dcd = 1;
}
void mz1500_qd_set_protect(mz1500_t *m, int protect) {
  if (!m) return;
  m->qd.protect = protect ? 1 : 0;
  if (m->qd.inserted) m->sio[0].pin_cts = m->qd.protect ? 1 : 0;
}
int mz1500_qd_inserted(const mz1500_t *m) { return m ? m->qd.inserted : 0; }
int mz1500_qd_dirty(const mz1500_t *m) { return m ? m->qd.dirty : 0; }

int mz1500_load_basic(mz1500_t *m) {
  /* Bundled 1500 BASIC, started as mzplayer runFile(name, body,
   * 1200h, 1200h): generated 128-byte header at 10F0h. */
  static const char name[] = "1500 BASIC";
  uint8_t h[128];
  int k;
  if (!m) return MZ1500_ERR_ARG;
  memset(h, 0, sizeof(h));
  h[0] = 1;
  for (k = 0; k < 17; k++)
    h[1 + k] = k < (int)sizeof(name) - 1 ? (uint8_t)name[k] : 13;
  h[0x12] = mz1500_basic_len & 255; h[0x13] = (mz1500_basic_len >> 8) & 255;
  h[0x14] = 0x00; h[0x15] = 0x12; h[0x16] = 0x00; h[0x17] = 0x12;
  memcpy(m->ram + 0x10f0, h, 128);
  memcpy(m->ram + 0x1200, mz1500_basic_body, mz1500_basic_len);
  { /* Compatibility patches to the bundled BASIC copy only
     * (basic_data.c is GENERATED; genuine MZ-5Z001 loaded from QD
     * is unaffected).  Measured 2026-12-25 against a BASIC title, which
     * needs MZ-5Z001 syntax the bundled BASIC lacks:
     *  - :' apostrophe comments (statement dispatch hook 22ECh
     *    -> stub 4C4Ah in a zero hole of the LIST name-pointer
     *    table; ' jumps to the REM handler 2444h);
     *  - PRTY n (same hook: literal "PRTY" text, which the
     *    genuine-format LOAD conversion leaves untokenized,
     *    evaluates n and writes F0h priority bits);
     *  - CLS n (dispatch entry -> stub 4BA4h: optional numeric
     *    argument consumed, then monitor clear 013Ch);
     *  - CCOLOR with omitted arguments (dispatch -> 4BB1h and
     *    the 5989h/59C2h fixes: empty fields keep current
     *    values instead of syntax-erroring);
     *  - graphics [plane,color] prefix for BOX/PAINT/
     *    PATTERN/LINE/BLINE/CIRCLE/SET/RESET/KPATTERN and
     *    PATTERN ,size (stubs at FD00h above the BASIC memory top
     *    FC6Fh; startup clear count at 121Ah shortened so
     *    the stubs survive startup;
     *    plane mask at 9DC0h, plot routine 7867h and colour
     *    derivation 78B2h hooked, BOX fill/outline at 7B40h);
     *  - FONT$(mode,code) read / FONT$(mode,code)=string
     *    assignment (HCOPY keyword entry renamed, stub
     *    8C00h in the unused zero area, primary-expression
     *    hook at 2016h);
     *  - FPRINT [x,y][,]code[,code...] / FPRINT code
     *    (dispatch DEh -> stub: PCG pattern cell write;
     *    genuine writes pattern code argument-1 with the
     *    high two bits in plane-3 bits 7-6, measured from
     *    its initial scene VRAM vs genuine MZ-5Z001);
     *  - CHR$(a,b,...) multiple arguments (function table
     *    entry A4h -> stub after the POKE wrapper);
     *  - POKE into the low monitor-overlay code area
     *    (0000h-0FFFh) is ignored: genuine programs patch
     *    the genuine monitor copy there (a BASIC title line 9), which
     *    would corrupt the bundled overlay layout;
     *  - INIT"CRT:I" (6CC5h check -> stub 4BF8h: 'G' graphics
     *    setup as before, 'I' clears the graphics flag);
     *  - QD sequential file I/O WOPEN#n/ROPEN#n/PRINT#n/
     *    INPUT#n/CLOSE#n + bare CLOSE in genuine BSD format
     *    (attr 03h, info block type 02h, data chunks of
     *    2-byte sequence + 1024 text bytes, final type 07h
     *    sequence FFFFh, CR records + 1Ah; measured against
     *    genuine MZ-5Z001).  Native tape WOPEN/ROPEN/CLOSE
     *    and PRINT/T, INPUT/T are kept for the no-# forms.
     *    Directory scan 71B3h is taught BSD info/body block
     *    types so DIR/SAVE/LOAD skip BSD files.  The 1026-
     *    byte chunk buffer is reserved below the string area
     *    at open and reused.  Code lives in measured zero/
     *    unused areas (1056h state, 8B85h, A050h/A14Eh with
     *    the 1227h startup clear shortened, FBB0h with the
     *    BASIC memory top lowered FC6Fh->FBAFh (bytes free
     *    22944->22752, LIMIT caps patched), FC73h above the
     *    memory top with a JP FD00h at FC70h for the graphics
     *    stubs that call through the zero slide, FF7Eh,
     *    0913h, 4BC8h) and in the PATTERN string buffer
     *    83F1h, which the 8521h PATTERN hook saves/restores
     *    on the stack around the original handler. */
    static const struct { uint16_t addr; uint16_t len; uint8_t b[1024]; }
    patch[] = {
      /* 3-dimensional arrays (genuine MZ-5Z001 allows 4; the
       * subscript-list parser at 2C86h caps dimensions at 2
       * with CP 2 at 2CC8h, while allocation/reference loops
       * are already generic and dimension sizes at 9C19h..
       * fit 4.  CP 3 is safe because the parser saves/restores
       * the 1st/2nd dimension sizes around nested subscript
       * expressions; 4 would also need the 3rd saved.
       * a BASIC program line 1010: DIM R$(3,3,3),... */
      { 0x2cc8, 1, { 0x03 } },
      { 0x4c4a, 58, { 0xfe,0x27,0xca,0x44,0x24,0xfe,0x50,0x20,0x25,
                      0xe5,0x11,0x80,0x4c,0x06,0x04,0x1a,0xbe,0x20,
                      0x18,0x23,0x13,0x10,0xf8,0x7e,0xfe,0x41,0x38,
                      0x05,0xfe,0x5b,0x38,0x0b,0xf1,0xcd,0xc5,0x77,
                      0xe6,0x03,0xd3,0xf0,0xc3,0x4a,0x25,0xe1,0x3e,0x50,0xfe,
                      0x80,0xc2,0xcc,0x23,0xc3,0xf1,0x22,0x50,0x52,
                      0x54,0x59 } },
      { 0x4ba4, 36, { 0xcd,0xde,0x1d,0xcd,0xf1,0x59,0x28,0x03,0xcd,
                      0xc5,0x77,0xc3,0x3c,0x01,0xcd,0xde,0x1d,0xcd,
                      0xf1,0x59,0xc8,0xc3,0x45,0x59,0x23,0xcd,0xde,
                      0x1d,0xfe,0x2c,0x20,0x01,0x23,0xc3,0x8f,0x59 } },
      { 0x4bf8, 19, { 0xfe,0x47,0x20,0x03,0xc3,0xca,0x6c,0xfe,0x49,
                      0xc2,0xbb,0x21,0xaf,0x32,0xe1,0x9d,0xc3,0xcd,
                      0x6c } },
      { 0x8c00, 237, {
                      0x0e,0x28,0xcd,0xed,0x1d,0xcd,0x0c,0x2c,0x7b,0x32,0xc7,0x9d,
                      0x0e,0x2c,0xcd,0xed,0x1d,0xcd,0x0c,0x2c,0xed,0x53,0xc8,0x9d,
                      0x0e,0x29,0xcd,0xed,0x1d,0xc9,0xcd,0x00,0x8c,0x0e,0x3d,0xcd,
                      0xed,0x1d,0xcd,0xc5,0x6d,0xcd,0x6d,0x1e,0xe5,0x2a,0xe2,0x9b,
                      0x11,0x98,0x9b,0x3a,0xe1,0x9b,0x4f,0x06,0x00,0xb7,0x28,0x02,
                      0xed,0xb0,0xcd,0xcf,0x77,0x06,0x01,0xc5,0x78,0xd3,0xe5,0x2a,
                      0xc8,0x9d,0x29,0x29,0x29,0x11,0x00,0xd0,0x19,0x78,0x3d,0x87,
                      0x87,0x87,0x5f,0x16,0x00,0x21,0x98,0x9b,0x19,0xeb,0x01,0x08,
                      0x00,0xed,0xb0,0xc1,0x78,0xd3,0xe6,0x04,0x78,0xfe,0x04,0x20,
                      0xd6,0xcd,0xdc,0x77,0xe1,0xc9,0xcd,0xde,0x1d,0x7e,0xfe,0x80,
                      0x20,0x6b,0x23,0x7e,0xfe,0xdd,0x20,0x64,0x23,0xcd,0x00,0x8c,
                      0x3a,0xc7,0x9d,0xb7,0x20,0x1d,0xe5,0xcd,0x4a,0x00,0x2a,0xc8,
                      0x9d,0x29,0x29,0x29,0x11,0x00,0xd0,0x19,0x11,0x98,0x9b,0x01,
                      0x08,0x00,0xed,0xb0,0xcd,0x4d,0x00,0x0e,0x08,0x18,0x35,0xe5,
                      0xcd,0xcf,0x77,0x06,0x01,0xc5,0x78,0xd3,0xe5,0x2a,0xc8,0x9d,
                      0x29,0x29,0x29,0x11,0x00,0xd0,0x19,0x78,0x3d,0x87,0x87,0x87,
                      0x5f,0x16,0x00,0x21,0x98,0x9b,0x19,0xeb,0x01,0x08,0x00,0xed,
                      0xb0,0xc1,0x78,0xd3,0xe6,0x04,0x78,0xfe,0x04,0x20,0xd6,0xcd,
                      0xdc,0x77,0x0e,0x18,0x21,0x98,0x9b,0xcd,0x9c,0x2f,0xe1,0xc9,
                      0x2b,0xc3,0x19,0x20,0x46,0x4f,0x4e,0x54,0xa4,
                      } },
      { 0x4b88, 2, { 0xe8,0x8c } },
      { 0x23c8, 2, { 0x1e,0x8c } },
      { 0x2016, 3, { 0xc3,0x72,0x8c } },
      { 0xfd00, 586, {
                      0xcd, 0xde, 0x1d, 0xfe, 0x5b, 0x20, 0x28, 0x23, 0xcd, 0x46, 0x2c, 0xe6,
                      0x07, 0x32, 0xc0, 0x9d, 0x0e, 0x2c, 0xcd, 0xed, 0x1d, 0xcd, 0x46, 0x2c,
                      0xc3, 0x1e, 0x8d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                      0x0e, 0x5d, 0xcd, 0xed, 0x1d, 0xaf, 0x32, 0xe3, 0x9d, 0x37, 0xc9, 0xb7,
                      0xc9, 0x3a, 0xe3, 0x9d, 0xf5, 0xcd, 0x70, 0xfc, 0xcd, 0xb5, 0x7a, 0xaf,
                      0x32, 0xc0, 0x9d, 0xf1, 0x32, 0xe3, 0x9d, 0xc9, 0x3a, 0xe3, 0x9d, 0xf5,
                      0xcd, 0x70, 0xfc, 0xcd, 0x6b, 0x81, 0xaf, 0x32, 0xc0, 0x9d, 0xf1, 0x32,
                      0xe3, 0x9d, 0xc9, 0x3a, 0xe3, 0x9d, 0xf5, 0xcd, 0xde, 0x1d, 0xfe, 0x2c,
                      0x20, 0x01, 0x23, 0xcd, 0x70, 0xfc, 0xcd, 0x21, 0x85, 0xaf, 0x32, 0xc0,
                      0x9d, 0xf1, 0x32, 0xe3, 0x9d, 0xc9, 0x3a, 0xe3, 0x9d, 0xf5, 0xcd, 0x70,
                      0xfc, 0xcd, 0x71, 0x79, 0xaf, 0x32, 0xc0, 0x9d, 0xf1, 0x32, 0xe3, 0x9d,
                      0xc9, 0x3a, 0xe3, 0x9d, 0xf5, 0xcd, 0x70, 0xfc, 0xcd, 0x74, 0x79, 0xaf,
                      0x32, 0xc0, 0x9d, 0xf1, 0x32, 0xe3, 0x9d, 0xc9, 0x3a, 0xe3, 0x9d, 0xf5,
                      0xcd, 0x70, 0xfc, 0xcd, 0x35, 0x7d, 0xaf, 0x32, 0xc0, 0x9d, 0xf1, 0x32,
                      0xe3, 0x9d, 0xc9, 0x3a, 0xe3, 0x9d, 0xf5, 0xcd, 0x70, 0xfc, 0xcd, 0x08,
                      0x79, 0xaf, 0x32, 0xc0, 0x9d, 0xf1, 0x32, 0xe3, 0x9d, 0xc9, 0x3a, 0xe3,
                      0x9d, 0xf5, 0xcd, 0x70, 0xfc, 0xcd, 0x0c, 0x79, 0xaf, 0x32, 0xc0, 0x9d,
                      0xf1, 0x32, 0xe3, 0x9d, 0xc9, 0x3a, 0xe3, 0x9d, 0xf5, 0xcd, 0x70, 0xfc,
                      0xcd, 0x72, 0x86, 0xaf, 0x32, 0xc0, 0x9d, 0xf1, 0x32, 0xe3, 0x9d, 0xc9,
                      0xcd, 0x11, 0x78, 0xd8, 0x3a, 0xfd, 0x9d, 0x5f, 0x3a, 0xe3, 0x9d, 0x57,
                      0x3a, 0xc0, 0x9d, 0x32, 0xc1, 0x9d, 0x06, 0x01, 0x3a, 0xc1, 0x9d, 0xb7,
                      0x28, 0x0b, 0xcb, 0x0f, 0x32, 0xc1, 0x9d, 0x38, 0x04, 0xcb, 0x1b, 0x18,
                      0x13, 0x78, 0xd3, 0xe5, 0x7e, 0xcb, 0x1b, 0x30, 0x03, 0xb1, 0x18, 0x07,
                      0x7a, 0xb7, 0x20, 0x04, 0x79, 0x2f, 0xa6, 0x77, 0x04, 0x78, 0xfe, 0x04,
                      0x20, 0xd6, 0xd3, 0xe6, 0xc9, 0xf5, 0x3a, 0xc0, 0x9d, 0xb7, 0x28, 0x05,
                      0xf1, 0x3a, 0xfd, 0x9d, 0xc9, 0xf1, 0xb7, 0x20, 0x03, 0xc3, 0xb5, 0x78,
                      0xc3, 0xbb, 0x78, 0x3a, 0xc0, 0x9d, 0xb7, 0x28, 0x0d, 0x3a, 0xff, 0x9d,
                      0xfe, 0x01, 0x28, 0x03, 0xc3, 0xa3, 0x7b, 0xc3, 0x4b, 0x7b, 0x3a, 0xff,
                      0x9d, 0xfe, 0x08, 0xd2, 0x9b, 0x7b, 0x32, 0xfd, 0x9d, 0xc3, 0x4b, 0x7b,
                      0xcd, 0x0c, 0x2c, 0xd5, 0x0e, 0x2c, 0xcd, 0xed, 0x1d, 0xcd, 0x46, 0x2c,
                      0xd1, 0x4f, 0x7a, 0xfe, 0x10, 0xd8, 0x79, 0x12, 0xc9, 0xaf, 0x32, 0xc2,
                      0x9d, 0xcd, 0xde, 0x1d, 0xcd, 0x0c, 0x2c, 0x7a, 0xb7, 0xc2, 0xbb, 0x21,
                      0x53, 0xe5, 0x21, 0x98, 0x9b, 0x3a, 0xc2, 0x9d, 0x4f, 0x06, 0x00, 0x09,
                      0x72, 0x3c, 0x32, 0xc2, 0x9d, 0xe1, 0xcd, 0xde, 0x1d, 0xfe, 0x2c, 0x20,
                      0x03, 0x23, 0x18, 0xd9, 0xfe, 0x29, 0xc2, 0xc1, 0x1a, 0x23, 0xe5, 0x21,
                      0x98, 0x9b, 0x3a, 0xc2, 0x9d, 0x4f, 0xcd, 0x9c, 0x2f, 0xe1, 0xc9, 0xcd,
                      0x70, 0xfc, 0xcd, 0x79, 0x24, 0xaf, 0x32, 0xc0, 0x9d, 0xc9, 0xcd, 0xde,
                      0x1d, 0xfe, 0x5b, 0x20, 0x21, 0x23, 0xcd, 0x0c, 0x2c, 0x7b, 0x32, 0xc3,
                      0x9d, 0x0e, 0x2c, 0xcd, 0xed, 0x1d, 0xcd, 0x0c, 0x2c, 0x7b, 0x32, 0xc4,
                      0x9d, 0x0e, 0x5d, 0xcd, 0xed, 0x1d, 0xcd, 0xde, 0x1d, 0xfe, 0x2c, 0x20,
                      0x01, 0x23, 0xcd, 0xde, 0x1d, 0xfe, 0x0d, 0xc8, 0xfe, 0x3a, 0xc8, 0xcd,
                      0x0c, 0x2c, 0xed, 0x53, 0xc5, 0x9d, 0xe5, 0x3a, 0xc4, 0x9d, 0xcd, 0x76,
                      0x00, 0x3a, 0xc3, 0x9d, 0x5f, 0x16, 0x00, 0x19, 0xaf, 0x32, 0xc8, 0x9d,
                      0xe5, 0x2a, 0xc5, 0x9d, 0x2b, 0x7d, 0x32, 0xc9, 0x9d, 0x3a, 0x8f, 0x11,
                      0x32, 0xca, 0x9d, 0x7c, 0xe6, 0x03, 0x0f, 0x0f, 0xf6, 0x08, 0x32, 0xcb,
                      0x9d, 0xe1, 0x06, 0x04, 0xcd, 0x22, 0x10, 0x00, 0x00, 0x00, 0xe1, 0x3a,
                      0xc3, 0x9d, 0x3c, 0xfe, 0x28, 0x20, 0x0d, 0xaf, 0x32, 0xc3, 0x9d, 0x3a,
                      0xc4, 0x9d, 0x3c, 0x32, 0xc4, 0x9d, 0x18, 0x03, 0x32, 0xc3, 0x9d, 0xcd,
                      0xde, 0x1d, 0xfe, 0x2c, 0x20, 0x03, 0x23, 0x18, 0x99, 0xc9,
                      } },
      { 0x121a, 2, { 0x6a,0x57 } },
      { 0x23ca, 2, { 0xba,0xfe } },
      { 0x231e, 2, { 0x4a,0xff } },
      { 0x2133, 2, { 0x71,0xfe } },
      { 0x233e, 2, { 0x5c,0xfe } },
      { 0x23aa, 2, { 0x31,0xfd } },
      { 0x23b6, 2, { 0x44,0xfd } },
      { 0x23c2, 2, { 0x57,0xfd } },
      { 0x23a6, 2, { 0x72,0xfd } },
      { 0x23a8, 2, { 0x85,0xfd } },
      { 0x23b4, 2, { 0x98,0xfd } },
      { 0x23b0, 2, { 0xab,0xfd } },
      { 0x23b2, 2, { 0xbe,0xfd } },
      { 0x23c6, 2, { 0xd1,0xfd } },
      { 0x7867, 3, { 0xc3,0xe4,0xfd } },
      { 0x78b2, 3, { 0xc3,0x25,0xfe } },
      { 0x7b40, 3, { 0xc3,0x3b,0xfe } },
      { 0x22ec, 5, { 0xc3,0x4a,0x4c,0x00,0x00 } },
      { 0x2376, 2, { 0x55,0x8d } },
      { 0x2386, 2, { 0xb1,0x4b } },
      { 0x5989, 6, { 0xc3,0xbc,0x4b,0x00,0x00,0x00 } },
      { 0x59c2, 3, { 0xc8,0x00,0x00 } },
      { 0x6cc5, 3, { 0xc3,0xf8,0x4b } },
      { 0x8ced, 155, {
                      0xe5, 0xcd, 0x4a, 0x00, 0x21, 0x00, 0xd4, 0x0e, 0x04, 0xaf, 0x77, 0x23,
                      0x3c, 0x20, 0xfb, 0x0d, 0x20, 0xf7, 0x21, 0x00, 0xdc, 0x3e, 0x08, 0x0e,
                      0x04, 0x06, 0x00, 0x77, 0x23, 0x10, 0xfc, 0xc6, 0x40, 0x0d, 0x20, 0xf5,
                      0xcd, 0x4d, 0x00, 0xe1, 0xc9, 0xcd, 0xed, 0x8c, 0x3e, 0x01, 0xd3, 0xf0,
                      0xc9, 0x32, 0xc7, 0x9d, 0xfe, 0x02, 0x30, 0x05, 0x3a, 0xc0, 0x9d, 0x18,
                      0x01, 0xaf, 0x32, 0xfd, 0x9d, 0xc3, 0x24, 0xfd, 0xcd, 0xcf, 0x77, 0x06,
                      0x01, 0x78, 0xd3, 0xe5, 0x21, 0x00, 0xd0, 0x11, 0x01, 0xd0, 0x36, 0x00,
                      0xc5, 0x01, 0xff, 0x1f, 0xed, 0xb0, 0xc1, 0x78, 0xd3, 0xe6, 0x04, 0x78,
                      0xfe, 0x04, 0x20, 0xe5, 0xcd, 0xdc, 0x77, 0xc9, 0xcd, 0xde, 0x1d, 0xcd,
                      0xf1, 0x59, 0x28, 0x05, 0xcd, 0xc5, 0x77, 0x18, 0x02, 0x3e, 0x01, 0xb7,
                      0x28, 0x20, 0xfe, 0x04, 0x30, 0x1c, 0xe5, 0x47, 0xcb, 0x48, 0x28, 0x05,
                      0xc5, 0xcd, 0x31, 0x8d, 0xc1, 0xcb, 0x40, 0x28, 0x0c, 0xcd, 0x3c, 0x01,
                      0x3a, 0xe1, 0x9d, 0xb7, 0x28, 0x03, 0xcd, 0xed, 0x8c, 0xe1, 0xc9,
                      } },
      { 0xff4a, 52, {
                      0xcd, 0x70, 0xfc, 0x3a, 0xc0, 0x9d, 0xb7, 0x28, 0x23, 0x3a, 0x8f, 0x11,
                      0xf5, 0x3a, 0xc0, 0x9d, 0xe6, 0x07, 0x07, 0x07, 0x07, 0x07, 0x47, 0x3a,
                      0xc7, 0x9d, 0xe6, 0x07, 0xb0, 0x32, 0x8f, 0x11, 0xcd, 0x79, 0x24, 0xf1,
                      0x32, 0x8f, 0x11, 0xaf, 0x32, 0xc0, 0x9d, 0xc9, 0xcd, 0x79, 0x24, 0xaf,
                      0x32, 0xc0, 0x9d, 0xc9,
                      } },
      { 0xa501, 147, { /* overlay source for 1056h */
                      0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
                      0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
                      0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x23,
                      0xcd,0xde,0x1d,0xc5,0xd5,0x0e,0x00,0x16,0x00,0x1e,0x00,0x7e,
                      0xfe,0x30,0x38,0x1a,0xfe,0x3a,0x30,0x16,0x23,0x1c,0xd6,0x30,
                      0x47,0x79,0xfe,0x0d,0x30,0x08,0x87,0x87,0x81,0x87,0x80,0x4f,
                      0x18,0xe5,0x16,0x01,0x18,0xe1,0x7b,0xb7,0xca,0xc1,0x1a,0x7a,
                      0xb7,0x20,0x0b,0x79,0xb7,0x28,0x07,0xfe,0x80,0x30,0x03,0xd1,
                      0xc1,0xc9,0x3e,0x40,0xc3,0xc3,0x1a,0x4f,0x3a,0x18,0x9e,0xb7,
                      0x28,0x10,0x3a,0x56,0x10,0xb9,0x20,0x0a,0x3a,0x18,0x9e,0xb8,
                      0xc8,0x3e,0x3b,0xc3,0xc3,0x1a,0x3e,0x2c,0xc3,0xc3,0x1a,0xcd,
                      0x79,0x10,0xcd,0xbd,0x10,0xcd,0xde,0x1d,0xfe,0x2c,0xc2,0xc1,
                      0x1a,0x23,0xc9,
                      } },
      { 0x8b85, 118, {
                      0xf5,0xcd,0xa9,0x70,0xf1,0xc3,0xc3,0x1a,0x2a,0x5e,0x10,0xed,
                      0x5b,0x5a,0x10,0x19,0x23,0x23,0xc9,0x2a,0xe8,0x9b,0xed,0x5b,
                      0x71,0x10,0xb7,0xed,0x52,0x38,0x28,0x2a,0xe8,0x9b,0xed,0x5b,
                      0x5e,0x10,0xb7,0xed,0x52,0x38,0x1c,0x28,0x1a,0x2a,0xe8,0x9b,
                      0x11,0x02,0x04,0xb7,0xed,0x52,0xed,0x5b,0x16,0x9c,0xe5,0xb7,
                      0xed,0x52,0xe1,0x38,0x0d,0x22,0x5e,0x10,0x22,0xe8,0x9b,0x2a,
                      0xe8,0x9b,0x22,0x71,0x10,0xc9,0x3e,0x06,0xc3,0xc3,0x1a,0xcd,
                      0xde,0x1d,0xfe,0x0d,0xc8,0xfe,0x3a,0xc9,0xfe,0x03,0xca,0xc0,
                      0x71,0x00,0x00,0x00,0x00,0x00,0x3e,0x01,0x32,0xd0,0x9d,0xc3,
                      0xda,0x71,0xe6,0xfd,0xc2,0x52,0x71,0xc3,0xf5,0x71,
                      } },
      { 0xfbb0, 172, {
                      0xcd,0xde,0x1d,0xfe,0x23,0xc2,0xb4,0x38,0x3e,0x03,0x18,0x0a,
                      0xcd,0xde,0x1d,0xfe,0x23,0xc2,0x01,0x39,0x3e,0x04,0x32,0x73,
                      0x10,0xcd,0x79,0x10,0x47,0x3a,0x18,0x9e,0xb7,0x28,0x05,0x3e,
                      0x2b,0xc3,0xc3,0x1a,0x78,0x32,0x56,0x10,0xcd,0xde,0x1d,0xfe,
                      0x2c,0xc2,0xc1,0x1a,0x23,0xcd,0xc5,0x6d,0x22,0x14,0x9e,0xcd,
                      0x6d,0x1e,0x2a,0xe2,0x9b,0x3a,0xe1,0x9b,0xfe,0x11,0x38,0x02,
                      0x3e,0x10,0x4f,0x06,0x00,0x11,0x02,0x9e,0xb7,0x28,0x02,0xed,
                      0xb0,0x3e,0x0d,0x12,0xcd,0x8b,0x58,0x3a,0x3a,0x9e,0xfe,0x01,
                      0x28,0x05,0x3e,0x3b,0xc3,0xc3,0x1a,0x21,0x02,0x9e,0x11,0x60,
                      0x10,0x01,0x11,0x00,0xed,0xb0,0xcd,0x98,0x8b,0x21,0x00,0x00,
                      0x22,0x5a,0x10,0x22,0x5c,0x10,0xaf,0x32,0x57,0x10,0x32,0x59,
                      0x10,0x3a,0x73,0x10,0xfe,0x04,0xca,0x13,0x09,0xcd,0x77,0x70,
                      0xdb,0xf6,0xe6,0x08,0x20,0x05,0x3e,0x32,0xc3,0x85,0x8b,0xdb,
                      0xf6,0xe6,0x20,0x20,0x05,0x3e,0x2e,0xc3,0x85,0x8b,0xcd,0xa9,
                      0x70,0xc3,0x1e,0x09,
                      } },
      { 0x9dbe, 21, { /* overlay source for 0913h */
                      0x06,0x00,0xcd,0x50,0xa0,0x21,0x00,0x04,0x22,0x5a,0x10,0x3a,
                      0x73,0x10,0x32,0x18,0x9e,0x2a,0x14,0x9e,0xc9,
                      } },
      { 0xa050, 253, {
                      0x78,0x32,0x75,0x10,0x21,0x60,0x10,0x11,0x02,0x9e,0x01,0x11,
                      0x00,0xed,0xb0,0xcd,0x57,0x71,0x3a,0xd5,0x9d,0x32,0x58,0x10,
                      0xaf,0x32,0x74,0x10,0xcd,0xb3,0x71,0x38,0x20,0xcd,0xfe,0x71,
                      0xcd,0xa5,0x51,0x20,0xf3,0x3a,0x75,0x10,0xb7,0x28,0x07,0x3e,
                      0x01,0x32,0x74,0x10,0x18,0xe6,0x3a,0xf0,0x10,0xfe,0x03,0xc8,
                      0x3e,0x3d,0xc3,0x85,0x8b,0x3a,0x75,0x10,0xb7,0xc0,0x3e,0x28,
                      0xc3,0x85,0x8b,0xc5,0xd5,0xe5,0x78,0x32,0x77,0x10,0x3a,0x57,
                      0x10,0xe6,0x01,0xc2,0xd9,0xfc,0xaf,0x32,0x18,0x9e,0x06,0x01,
                      0xcd,0x50,0xa0,0x3e,0x03,0x32,0x18,0x9e,0x3a,0x74,0x10,0xb7,
                      0x28,0x09,0xaf,0x32,0x18,0x9e,0x3e,0x2a,0xc3,0x85,0x8b,0xdb,
                      0xf6,0xe6,0x20,0x20,0x09,0xaf,0x32,0x18,0x9e,0x3e,0x2e,0xc3,
                      0x85,0x8b,0x21,0x30,0x11,0x36,0x00,0x11,0x31,0x11,0x01,0x3f,
                      0x00,0xed,0xb0,0x3e,0x03,0x32,0x30,0x11,0x21,0x60,0x10,0x11,
                      0x31,0x11,0x01,0x11,0x00,0xed,0xb0,0x3a,0x77,0x10,0xb7,0x28,
                      0x16,0x3a,0x59,0x10,0xb7,0x20,0x10,0x2a,0x5a,0x10,0x11,0xf9,
                      0x03,0xb7,0xed,0x52,0x30,0x05,0x2a,0x5a,0x10,0x18,0x03,0x21,
                      0xf9,0x03,0x22,0x44,0x11,0x3e,0x02,0x21,0x30,0x11,0x01,0x40,
                      0x00,0xcd,0xb8,0x73,0x3a,0x57,0x10,0xf6,0x01,0x32,0x57,0x10,
                      0xc3,0xd9,0xfc,0xcd,0xde,0x1d,0xfe,0x23,0x28,0x09,0xcd,0xee,
                      0xff,0xca,0x6d,0xa1,0xc3,0x53,0x39,0xcd,0x79,0x10,0x47,0xcd,
                      0xee,0xff,0x28,0x01,0xc9,0x3a,0x56,0x10,0xb8,0xc0,0xc3,0x6d,
                      0xa1,
                      } },
      { 0xfc73, 135, {
                      0xc5,0xe5,0x32,0x76,0x10,0x2a,0x5a,0x10,0x11,0x00,0x04,0xb7,
                      0xed,0x52,0x38,0x05,0x06,0x00,0xcd,0x9b,0xa0,0xcd,0x8d,0x8b,
                      0x3a,0x76,0x10,0x77,0x2a,0x5a,0x10,0x23,0x22,0x5a,0x10,0xe1,
                      0xc1,0xc9,0xc5,0xd5,0x3a,0x57,0x10,0xe6,0x04,0x20,0x31,0x2a,
                      0x5a,0x10,0x11,0x00,0x04,0xb7,0xed,0x52,0x38,0x05,0xcd,0x7e,
                      0xff,0x38,0x21,0xcd,0x8d,0x8b,0x7e,0x32,0x76,0x10,0x2a,0x5a,
                      0x10,0x23,0x22,0x5a,0x10,0x3a,0x76,0x10,0xfe,0x1a,0x28,0x04,
                      0xd1,0xc1,0xb7,0xc9,0x3a,0x57,0x10,0xf6,0x04,0x32,0x57,0x10,
                      0xd1,0xc1,0x3e,0x1a,0x37,0xc9,0x3a,0x77,0x10,0xb7,0xca,0x9f,
                      0x84,0x3a,0x5b,0x10,0xfe,0x04,0xd2,0x9f,0x84,0xcd,0x8d,0x8b,
                      0x36,0x00,0x2a,0x5a,0x10,0x23,0x22,0x5a,0x10,0x18,0xea,0xe1,
                      0xd1,0xc1,0xc9,
                      } },
      { 0xff7e, 121, {
                      0x3a,0x57,0x10,0xe6,0x02,0x20,0x2f,0xcd,0xbe,0xff,0xd0,0x06,
                      0x00,0xcd,0x50,0xa0,0x3a,0x5c,0x10,0x32,0x75,0x10,0x3a,0x75,
                      0x10,0xb7,0x28,0x11,0x3d,0x32,0x75,0x10,0x21,0xff,0xff,0x22,
                      0xd1,0x9d,0xcd,0xfb,0x70,0x38,0x06,0x18,0xe9,0xcd,0xbe,0xff,
                      0xd0,0x3e,0x29,0xc3,0x85,0x8b,0x3a,0x57,0x10,0xf6,0x04,0x32,
                      0x57,0x10,0x37,0xc9,0x2a,0x5e,0x10,0x11,0x02,0x04,0xed,0x53,
                      0xd1,0x9d,0xcd,0xfb,0x70,0xd8,0x3a,0xce,0x9d,0xfe,0x03,0x28,
                      0x0c,0xfe,0x07,0x20,0xd8,0x3a,0x57,0x10,0xf6,0x02,0x32,0x57,
                      0x10,0x21,0x00,0x00,0x22,0x5a,0x10,0x2a,0x5c,0x10,0x23,0x22,
                      0x5c,0x10,0xb7,0xc9,0x3a,0x18,0x9e,0xfe,0x03,0xc8,0xfe,0x04,
                      0xc9,
                      } },
      { 0x83f1, 255, {
                      0xcd,0xde,0x1d,0xfe,0x23,0x28,0x03,0xc3,0x7c,0x24,0x06,0x03,
                      0xcd,0xd9,0x10,0xcd,0xd8,0x8b,0xc8,0xcd,0xc5,0x6d,0x22,0x14,
                      0x9e,0x3a,0xe0,0x9b,0xb7,0x20,0x11,0xcd,0xe3,0x43,0x21,0xc0,
                      0x9b,0x7e,0xfe,0x0d,0x28,0x17,0xcd,0x73,0xfc,0x23,0x18,0xf5,
                      0x2a,0xe2,0x9b,0x3a,0xe1,0x9b,0x47,0xb7,0x28,0x07,0x7e,0xcd,
                      0x73,0xfc,0x23,0x10,0xf9,0x2a,0x14,0x9e,0xcd,0xde,0x1d,0xfe,
                      0x2c,0x28,0x0c,0xfe,0x3b,0x28,0x0d,0xcd,0xd8,0x8b,0x28,0x0f,
                      0xc3,0xc1,0x1a,0x3e,0x0d,0xcd,0x73,0xfc,0x23,0xcd,0xd8,0x8b,
                      0xc8,0x18,0xb0,0x3e,0x0d,0xc3,0x73,0xfc,0xcd,0xde,0x1d,0xfe,
                      0x23,0x28,0x03,0xc3,0x15,0x32,0x06,0x04,0xcd,0xd9,0x10,0xcd,
                      0x3e,0x2e,0x22,0x14,0x9e,0xd5,0x3a,0xeb,0x9b,0x32,0x78,0x10,
                      0xcd,0x4e,0xa1,0x3a,0x78,0x10,0xcb,0x7f,0x20,0x09,0xcd,0x83,
                      0x3b,0xe1,0xcd,0x6c,0x3c,0x18,0x0e,0x78,0x32,0xe1,0x9b,0x21,
                      0xb0,0x9e,0x22,0xe2,0x9b,0xd1,0xcd,0x23,0x24,0x2a,0x14,0x9e,
                      0xcd,0xe5,0x1d,0xc0,0x18,0xc9,0x2a,0x5e,0x10,0x3a,0x77,0x10,
                      0xb7,0x28,0x09,0x36,0xff,0x23,0x36,0xff,0x3e,0x07,0x18,0x09,
                      0xed,0x5b,0x5c,0x10,0x73,0x23,0x72,0x3e,0x03,0x2a,0x5e,0x10,
                      0x01,0x02,0x04,0xcd,0xb8,0x73,0x2a,0x5c,0x10,0x23,0x22,0x5c,
                      0x10,0x21,0x00,0x00,0x22,0x5a,0x10,0x3a,0x59,0x10,0x3c,0x32,
                      0x59,0x10,0x3a,0x77,0x10,0xb7,0xca,0xf6,0xfc,0x3a,0x58,0x10,
                      0x47,0x3a,0x59,0x10,0x80,0x3c,0xcd,0xf2,0x73,0xcd,0xa9,0x70,
                      0xc3,0xf6,0xfc,
                      } },
      { 0xa14e, 70, {
                      0x11,0xb0,0x9e,0x06,0x00,0xcd,0x99,0xfc,0x38,0x11,0xfe,0x0d,
                      0x28,0x0d,0x78,0xfe,0xff,0x30,0x06,0x3a,0x76,0x10,0x12,0x13,
                      0x04,0x18,0xea,0x3e,0x0d,0x12,0xc9,0x22,0x14,0x9e,0x3a,0x18,
                      0x9e,0xfe,0x04,0x28,0x0c,0x3e,0x1a,0xcd,0x73,0xfc,0x06,0x01,
                      0xcd,0x9b,0xa0,0x18,0x03,0xcd,0xa9,0x70,0xaf,0x32,0x18,0x9e,
                      0x2a,0xe8,0x9b,0x22,0x71,0x10,0x2a,0x14,0x9e,0xc9,
                      } },
      { 0x4bc8, 47, {
                      0xe5,0x21,0xf1,0x84,0x06,0x80,0x2b,0x5e,0x2b,0x56,0xd5,0x10,
                      0xf9,0x21,0x00,0x01,0x39,0x5e,0x23,0x56,0xeb,0xcd,0x6a,0x77,
                      0xcd,0x24,0x85,0x22,0x14,0x9e,0x21,0xf1,0x83,0x06,0x80,0xd1,
                      0x72,0x23,0x73,0x23,0x10,0xf9,0xe1,0x2a,0x14,0x9e,0xc9,
                      } },
      { 0x1227, 2, { 0xaf,0x04 } },
      { 0x1995, 2, { 0x7f,0xf9 } },
      { 0x12ee, 2, { 0x7f,0xf9 } },
      { 0x12f7, 2, { 0x7f,0xf9 } },
      { 0x93da, 2, { 0x7f,0xf9 } },
      { 0x93f8, 2, { 0xaf,0xfc } },
      { 0xfc70, 3, { 0xc3,0x00,0xfd } },
      { 0x2344, 2, { 0x59,0x84 } },
      { 0x2350, 2, { 0xb0,0xfb } },
      { 0x2352, 2, { 0xbc,0xfb } },
      { 0x2354, 2, { 0x2b,0xa1 } },
      { 0x2479, 3, { 0xc3,0xf1,0x83 } },
      { 0x8521, 3, { 0xc3,0xc8,0x4b } },
      { 0x71d1, 3, { 0xc3,0xe1,0x8b } },
      { 0x71f1, 3, { 0xc3,0xf3,0x8b } },
      { 0x5165, 2, { 0x18,0x0c } }, /* filename string expression (CHAIN AN$) */
      { 0x7809, 4, { 0xcd,0x16,0x8d,0x00 } },
      /* RUN"file" inside a program (a BASIC program line 1560:
       * RUN"QD:file" after the title key wait).  The RUN
       * handler 263Fh CALLs the LOAD handler 4F1Dh, whose
       * tail at 5054h jumps to Ready when the running flag
       * 9C00h is set, so a program RUN"file" silently ended
       * (direct RUN"file" and CHAIN worked; genuine MZ-5Z001
       * loads and runs).  Route the RUN handler's LOAD call
       * through a wrapper at 4C84h (zero padding after the
       * PRTY stub) that points HL at a CR byte (7744h, as
       * the CHAIN tail does) so the RUN handler does not
       * parse a line number out of the new program text at
       * the old statement's offset, and replace the 5054h
       * tail check with a stub at FC5Ch (above the BASIC
       * memory top, between the FBB0h patch and the FC70h
       * JP) that returns through 505Bh when the stack return
       * address is the wrapper's 4C87h, preserving the
       * running-flag check (and error line/ON ERROR state)
       * for plain LOAD/MERGE. */
      { 0x2644, 3, { 0xcc,0x84,0x4c } }, /* CALL Z,4C84h */
      /* FPRINT cell-write trampoline: the FPRINT stub at
       * FEBAh is above the D000h VRAM window, so its own
       * CALL 004Ah (bank VRAM in) made the stub vanish and
       * execution NOP-slid to Ready (a BASIC program line
       * 9020 FPRINT[0,0]2,...).  The stub now stages the
       * four plane bytes at 9DC8h..9DCBh and calls this
       * trampoline in the overlay padding at 1022h (source
       * A4CDh in the BASIC image), below the window.
       * Entry: B=4, HL=VRAM address. */
      { 0xa4cd, 21, { 0xcd,0x4a,0x00,0x11,0xc8,0x9d,0x1a,0x77,
                      0x13,0xc5,0x01,0x00,0x04,0x09,0xc1,0x10,
                      0xf5,0xcd,0x4d,0x00,0xc9 } },
      { 0x4c84, 7, { 0xcd,0x1d,0x4f,0x21,0x44,0x77,0xc9 } },
      { 0x5054, 7, { 0xc3,0x5c,0xfc,0x00,0x00,0x00,0x00 } },
      { 0xfc5c, 20, { 0xe1,0xe5,0x11,0x87,0x4c,0xb7,0xed,0x52,
                      0x28,0x07,0x3a,0x00,0x9c,0xb7,0xc2,0xd0,
                      0x19,0xc3,0x5b,0x50 } },
      /* USR(addr,"string") argument registers (a BASIC program
       * line 4030: USR(&HC4CB,"FONT"), whose the machine-code stub
       * builds "FONT 3"/"FONT 2"/"FONT 1" from B=length and
       * DE=string pointer to load the PCG FONT planes).
       * Genuine MZ-5Z001 passes B=string length, C=0,
       * DE=string pointer (measured); the bundled handler
       * at 3354h set only C=length with B=0, so the stub
       * built a 2-byte filename " 3" etc., the monitor QD
       * search printed the stray "3 T 3 T..." text, no
       * FONT file loaded, and the PCG planes ended empty
       * (black game screen, only the text prompt).  Route
       * 3354h through a stub at FFF7h (free above the
       * FF7Eh patch) that sets B=C=length, keeping the
       * bundled C convention as well, then jumps to the
       * original 335Fh call sequence.  Numeric/no-arg USR
       * paths are untouched. */
      { 0x3354, 3, { 0xc3,0xf7,0xff } }, /* JP FFF7h */
      { 0xfff7, 5, { 0x47,0x4f,0xc3,0x5f,0x33 } },
      /* RST 18h QD functions 2Dh/2Fh/30h (a BASIC programM
       * QD load routine at C512h: B=filename length,
       * DE=filename, RST 18h/2Dh, RST 18h/2Fh, then
       * HL=load address and RST 18h/30h repeated until
       * carry).  Genuine MZ-5Z001 dispatches RST 18h by
       * the byte after the RST (handler 022Ah, table
       * 018Ah: 2Dh->19E8h, 2Fh->1CC6h, 30h->1CEAh);
       * the bundled BASIC RST 18h entry (overlay 0018h
       * -> 0419h) only prints the string at DE until CR,
       * so STARTM printed "FONT 3" repeatedly, no FONT
       * file ever loaded, and the PCG planes ended empty
       * even after the USR B=length fix above (measured
       * 2026-12-26; this was also the original stray
       * "3 T 3 T..." text, with the broken filename).
       * Route overlay 0018h (source 94C3h) to a stub at
       * 8B00h (zero hole before the 8B85h patch; the
       * 8978h part of the hole is a BASIC work table):
       * 2Dh records B/DE and clears the done flag at 8B63h,
       * 2Fh is a no-op, 30h loads the whole file once
       * through the RUN wrapper 4C84h (LOAD handler with
       * a built quoted-filename text at 8B64h, so the
       * 5054h running-flag tail returns normally) and
       * returns carry set to end the caller's loop;
       * any other following byte falls through to the
       * original 0419h print handler with the return
       * address unadvanced, preserving bundled BASIC's
       * own RST 18h print calls.  The load honours the
       * BASIC LIMIT protection like LOAD"file" (a BASIC title
       * sets LIMIT &HBFFF before USR), unlike genuine
       * RST 18h which loads regardless. */
      /* LOAD-conversion staging vs string heap (a BASIC title
       * CHAIN to a data file: the initial scene filled
       * with pattern 2 and only right-panel fragments,
       * while PCG planes and palette matched genuine).
       * The common LOAD handler stages the raw genuine
       * BTX file ending at (9E16h)-0100h = F9F7h (4FF3h)
       * without looking at the string-heap bottom
       * (9BE8h); CHAIN/MERGE keep variables, and its
       * heap already reached F9D1h, so the 20,894-byte
       * staging overwrote 38 heap bytes (five R$ room
       * strings incl. the initial "K6,K5,K4,J9", plus
       * U$), the scene dispatch on A$(0)="K6" never
       * matched, and only the pattern-2 fill and panel
       * fragments drew.  The converted program itself
       * ends at E1A4h and is not the culprit; genuine
       * MZ-5Z001 loads its native format directly with
       * no staging.  Stubs above a further lowered BASIC
       * memory top (FBAFh->FAFFh, bytes free
       * 22752->22576; the 8A43h zero hole turned
       * out to be BASIC work space clobbered
       * during a BASIC program), gated on the
       * LOAD mode 9E13h (2=MERGE, 3=CHAIN) so plain LOAD/
       * RUN"file" placement is unchanged: FB00h first runs
       * the string garbage collector at 2E76h (preserves
       * BC/DE/HL; compacts live strings to the memory top
       * and fixes descriptors), then caps the staging end
       * at min((9E16h)-0100h,(9BE8h)) and rejoins at
       * 4FFDh; FB3Fh additionally requires the staging
       * base to clear the kept variable block end (9C16h),
       * not just A217h, so an oversized CHAIN/MERGE raises
       * OM instead of silently corrupting; FB26h saves the
       * statement remainder (originally copied at the
       * staging end, itself inside the heap) into the
       * fixed buffer at FB60h, and the restore at 505Bh
       * reads it back from there.  The GC is what lets
       * its second area transition fit at all
       * (a CHAIN to a second-area file from the B side,
       * 21,051 raw bytes, measured 2026-12-26): by then
       * the kept variables sit at A217h..A4C7h after the
       * 7714h relocation and the uncollected heap bottom
       * was F216h, so the capped staging base 9FDBh fell
       * 1,260 bytes short of the variable end and raised
       * QD:Memory capacity error in 15040 on device,
       * while genuine MZ-5Z001 (no staging copy) loads
       * it.  Live strings are far smaller than the
       * garbage-filled heap, so collecting first raises
       * the heap bottom enough for the staging to clear
       * the variables. */
      { 0x4ff3, 7, { 0xc3,0x00,0xfb,0x00,0x00,0x00,0x00 } },
      { 0x5009, 3, { 0xc3,0x3f,0xfb } }, /* JP FB3Fh */
      { 0x5015, 3, { 0xc3,0x26,0xfb } }, /* JP FB26h */
      { 0x505b, 21, { 0x21,0x60,0xfb,0x11,0x50,0x9a,0xd5,
                      0x7e,0x12,0x23,0x13,0xfe,0x0d,0x20,0xf8,
                      0xe1,0xc9,0x00,0x00,0x00,0x00 } },
      { 0xfb00, 95, {
                      /* FB00h: staging end, GC first for MERGE/CHAIN */
                      0x2a,0x16,0x9e,0x11,0x00,0xff,0x19,0xd2,0xb9,0x1c,0x3a,
                      0x13,0x9e,0xfe,0x02,0xda,0xfd,0x4f,0xcd,0x76,0x2e,0xe5,
                      0xed,0x5b,0xe8,0x9b,0xb7,0xed,0x52,0xe1,0x38,0x03,0x2a,
                      0xe8,0x9b,0xc3,0xfd,0x4f,
                      /* FB26h: save statement remainder to FB60h */
                      0xd1,0x11,0x60,0xfb,0x2a,0x14,0x9e,0x06,0x4f,0x7e,0x12,
                      0x23,0x13,0xfe,0x0d,0x28,0x05,0x10,0xf6,0x3e,0x0d,0x12,
                      0xc3,0x21,0x50,
                      /* FB3Fh: staging base must clear A217h (plain)
                       * or the kept variable end (9C16h) (MERGE/CHAIN) */
                      0x3a,0x13,0x9e,0xfe,0x02,0x11,0x17,0xa2,0x38,0x04,0xed,
                      0x5b,0x16,0x9c,0xb7,0xed,0x52,0xda,0xb9,0x1c,0xe1,0x22,
                      0x04,0x11,0xc3,0x26,0xfb,0x00,0x00,0x00,0x00,0x00,
                      } },
      { 0x94c3, 3, { 0xc3,0x00,0x8b } }, /* overlay 0018h: JP 8B00h */
      { 0x8b00, 92, {
                      0xe3, 0x7e, 0xfe, 0x2d, 0x28, 0x0c, 0xfe, 0x2f, 0x28, 0x17, 0xfe, 0x30,
                      0x28, 0x17, 0xe3, 0xc3, 0x19, 0x04, 0x23, 0xe3, 0x78, 0x32, 0x60, 0x8b,
                      0xed, 0x53, 0x61, 0x8b, 0xaf, 0x32, 0x63, 0x8b, 0xc9, 0x23, 0xe3, 0xaf,
                      0xc9, 0x23, 0xe3, 0x3a, 0x63, 0x8b, 0xb7, 0x20, 0x2d, 0x3e, 0x01, 0x32,
                      0x63, 0x8b, 0xc5, 0xd5, 0xe5, 0x2a, 0x61, 0x8b, 0x11, 0x65, 0x8b, 0x3a,
                      0x60, 0x8b, 0x4f, 0x06, 0x00, 0xed, 0xb0, 0x3e, 0x22, 0x12, 0x13, 0x3e,
                      0x0d, 0x12, 0x3e, 0x22, 0x32, 0x64, 0x8b, 0x21, 0x64, 0x8b, 0xfb, 0xcd,
                      0x84, 0x4c, 0xf3, 0xe1, 0xd1, 0xc1, 0x37, 0xc9,
                      } },
      /* MUSIC tempo/length (a BASIC title opening music far too slow,
       * measured 2026-12-26 vs genuine MZ-5Z001): a BASIC title line
       * 1490 sets TEMPO 5, but the bundled TEMPO handler only
       * stored 9E95h (used by the monitor melody wait at
       * 5BD0h) while MUSIC re-initialised its own tempo byte
       * 8966h to 4, octave 8965h to 2, length 8967h to 5 and
       * volume 8968h/8969h to 0 at every MUSIC statement.
       * Genuine MZ-5Z001 keeps O/T/L/V state across MUSIC
       * statements (measured: T1/L1/O3/V5 all persist) and
       * TEMPO 1-7 overrides the T value (default 4; the
       * bundled duration table at 8D90h already matches
       * genuine for T1-7 x length1-9).  So: TEMPO also
       * writes 8966h (handler rewritten in place, error
       * exit via the JP NC,21BBh at 5AB9h), and the MUSIC
       * re-init at 8F1Ah is skipped (body initial values
       * 2/4/5/0/0 stand).  Also genuine note-length digits
       * persist to following notes without a digit (a BASIC title
       * "#D1ER4": E inherits length 1; bundled used the
       * default length 5, stretching each such note from
       * 12 to 63 frames at TEMPO 5) and length 0 is the
       * shortest note, half of length 1 (a BASIC title C$ is all
       * length 0 after "+D0"; bundled skipped length-0
       * notes entirely and L0 silenced the rest).  The
       * length reader at 90B1h now stores an explicit
       * digit into 8967h, and returns length-1 with bit 7
       * of C set for length 0 (transform stub in the
       * skipped re-init area at 8F1Ch; C holds only the
       * +/-/# prefix flags 0-3 there and is overwritten
       * by the caller afterwards); the duration routine
       * at 90C7h then halves the length-1 duration via
       * the stub at 8F24h. */
      { 0x5af0, 16, { 0xcd,0x46,0x2c,0x3d,0xfe,0x07,0x30,0xc1,
                      0x3c,0x32,0x95,0x9e,0x32,0x66,0x89,0xc9 } },
      { 0x8f1a, 22, { 0x18,0x14, /* JR 8F30h: skip state re-init */
                      /* 8F1Ch: A=length -> A=length-1, C bit7 if 0 */
                      0xb7,0x20,0x03,0xcb,0xf9,0xc9,0x3d,0xc9,
                      0xcb,0x3a,0xcb,0x1b,0xc9, /* 8F24h: SRL D; RR E */
                      0,0,0,0,0,0,0 } },
      { 0x90b1, 22, { 0xcd,0xab,0x8f,0x38,0x0b,0xd6,0x30,0xfe,
                      0x0a,0x30,0x05,0x23,0x05,0x32,0x67,0x89,
                      0x3a,0x67,0x89,0xc3,0x1c,0x8f } },
      { 0x90c7, 31, { 0x5f,0x3a,0x66,0x89,0x3d,0x57,0x87,0x87,
                      0x87,0x82,0x83,0x87,0x5f,0x16,0x00,0xe5,
                      0x21,0x90,0x8d,0x19,0x5e,0x23,0x56,0xe1,
                      0xcb,0x79,0xc2,0x24,0x8f,0xc9,0x00 } }
,
      /* LOAD conversion speed (a BASIC title HIT ANY KEY to game
       * start far slower than genuine MZ-5Z001, measured
       * 2026-12-26: explanation key to initial scene
       * 7823 frames bundled vs 1208 genuine; title text
       * 2900 vs 1451).  The QD read itself is identical
       * (282 T/byte in the core, ~99 frames for the
       * a 20,894-byte data file); the cost is the bundled
       * BASIC's genuine-format LOAD conversion, which
       * detokenizes each line to text (526Ah, token-name
       * linear scan at 5328h over the 172-entry table at
       * 6843h), retokenizes it (1AFAh, keyword linear scan
       * at 1B25h over all 148 entries at 4714h for every
       * character), and for CHAIN/MERGE inserts it line
       * by line (1BD7h), relinking the whole program
       * (1C6Fh CPIR scan) after every inserted line.
       * PC sampling of the explanation-to-scene interval
       * put 4022/7823 frames in the tokenizer page,
       * 1373 in detokenize, 989 in insert/relink; after
       * the fix the QD driver wait (644 frames, as in
       * genuine) dominates again.
       * Fixes, all on the bundled BASIC copy only:
       *  - keyword table at 4714h reordered grouped by
       *    first character (< = > A-Z, length-descending
       *    within a group as before, so longest match is
       *    preserved; the FONT$ rename is folded in) with
       *    a bucket pointer table at FA7Ch; the tokenizer
       *    scan at 1B25h is rewritten in place to scan
       *    only the matching bucket (match tail stub at
       *    FAB6h, literal-copy stub at FADBh);
       *  - detokenize token lookup at 5328h rewritten in
       *    place: single-byte tokens use a pointer index
       *    at F980h (first table entry wins, so 8Fh still
       *    prints PRINT, not ?), FEh/FFh tokens use a
       *    tight scan; the name table itself is unchanged
       *    so the SAVE-side longest-match scan at 55DAh
       *    is unaffected (its entry-skip helper, formerly
       *    at 5391h inside the rewritten range, moves to
       *    FAE2h and the 5638h call follows);
       *  - relink at 1C6Fh starts at the inserted/deleted
       *    line (9B5Ah) instead of the program start: the
       *    previous line's link already points at that
       *    address, and only following lines shifted.
       *    The plain-LOAD full relink at 5261h goes
       *    through a stub at FAF3h that resets 9B5Ah to
       *    the program start A215h first.
       * Index/stub space F980h-FAFFh comes from lowering
       * the BASIC memory top FAFFh->F97Fh (bytes free
       * 22576->22192; startup clear count at 121Ah and
       * the four top immediates follow).  The CHAIN
       * staging margin for its B-side CHAIN to a second-area file
       * shrinks by the same 384 bytes but still fits
       * (verified headless). */
      { 0x4714, 954, {
                      0x02,0x3c,0x3d,0x86,0x02,0x3c,0x3e,0x84,0x01,0x3c,0x8b,0x02,
                      0x3d,0x3c,0x85,0x02,0x3d,0x3e,0x87,0x02,0x3e,0x3c,0x83,0x02,
                      0x3e,0x3d,0x88,0x01,0x3e,0x8a,0x08,0x41,0x53,0x43,0x43,0x48,
                      0x52,0x24,0x28,0xd8,0x04,0x41,0x42,0x53,0x28,0xc9,0x04,0x41,
                      0x53,0x43,0x28,0xa6,0x04,0x41,0x54,0x4e,0x28,0xc4,0x84,0x41,
                      0x58,0x49,0x53,0xbe,0x03,0x41,0x4e,0x44,0xd0,0x85,0x42,0x4c,
                      0x49,0x4e,0x45,0xcd,0x84,0x42,0x45,0x45,0x50,0xd7,0x83,0x42,
                      0x4f,0x58,0xce,0x87,0x43,0x4f,0x4e,0x53,0x4f,0x4c,0x45,0xaf,
                      0x86,0x43,0x43,0x4f,0x4c,0x4f,0x52,0xbc,0x86,0x43,0x49,0x52,
                      0x43,0x4c,0x45,0xd3,0x86,0x43,0x52,0x45,0x53,0x45,0x54,0xac,
                      0x86,0x43,0x55,0x52,0x53,0x4f,0x52,0xaa,0x85,0x43,0x48,0x41,
                      0x49,0x4e,0xc8,0x05,0x43,0x48,0x52,0x24,0x28,0xa4,0x85,0x43,
                      0x4c,0x4f,0x53,0x45,0xa3,0x85,0x43,0x4f,0x4c,0x4f,0x52,0xd0,
                      0x84,0x43,0x4f,0x4e,0x54,0xa6,0x04,0x43,0x4f,0x53,0x28,0xc2,
                      0x84,0x43,0x53,0x45,0x54,0xab,0x04,0x43,0x53,0x52,0x48,0xda,
                      0x04,0x43,0x53,0x52,0x56,0xdb,0x83,0x43,0x4c,0x52,0x9d,0x83,
                      0x43,0x4c,0x53,0xb4,0x88,0x44,0x45,0x46,0x20,0x4b,0x45,0x59,
                      0x28,0x82,0x87,0x44,0x45,0x46,0x41,0x55,0x4c,0x54,0xcb,0x86,
                      0x44,0x45,0x46,0x20,0x46,0x4e,0x9a,0x84,0x44,0x41,0x54,0x41,
                      0x81,0x83,0x44,0x49,0x4d,0x99,0x83,0x44,0x49,0x52,0xc0,0x85,
                      0x45,0x52,0x52,0x4f,0x52,0xb8,0x84,0x45,0x44,0x49,0x54,0xc6,
                      0x84,0x45,0x4c,0x53,0x45,0xbd,0x04,0x45,0x58,0x50,0x28,0xc5,
                      0x83,0x45,0x4e,0x44,0x92,0x03,0x45,0x52,0x4c,0xae,0x03,0x45,
                      0x52,0x4e,0xac,0x86,0x46,0x50,0x52,0x49,0x4e,0x54,0xde,0x05,
                      0x46,0x52,0x41,0x43,0x28,0xd6,0x85,0x46,0x4f,0x4e,0x54,0x24,
                      0xdd,0x83,0x46,0x4f,0x52,0x8a,0x86,0x47,0x50,0x52,0x49,0x4e,
                      0x54,0xb6,0x85,0x47,0x4f,0x53,0x55,0x42,0x8e,0x84,0x47,0x4f,
                      0x54,0x4f,0x8d,0x83,0x47,0x45,0x54,0xa7,0x08,0x48,0x45,0x58,
                      0x43,0x48,0x52,0x24,0x28,0xd9,0x05,0x48,0x45,0x58,0x24,0x28,
                      0xd7,0x84,0x48,0x53,0x45,0x54,0xba,0x85,0x49,0x4e,0x50,0x55,
                      0x54,0x9b,0x84,0x49,0x4e,0x49,0x54,0xbb,0x84,0x49,0x4e,0x50,
                      0x40,0xa8,0x04,0x49,0x4e,0x54,0x28,0xc6,0x82,0x49,0x46,0x8b,
                      0x03,0x4a,0x4f,0x59,0xad,0x88,0x4b,0x45,0x59,0x20,0x4c,0x49,
                      0x53,0x54,0xdb,0x88,0x4b,0x50,0x41,0x54,0x54,0x45,0x52,0x4e,
                      0xdc,0x06,0x4c,0x45,0x46,0x54,0x24,0x28,0xa0,0x85,0x4c,0x41,
                      0x42,0x45,0x4c,0xca,0x85,0x4c,0x49,0x4d,0x49,0x54,0xa5,0x04,
                      0x4c,0x45,0x4e,0x28,0xa3,0x84,0x4c,0x49,0x4e,0x45,0xcc,0x84,
                      0x4c,0x49,0x53,0x54,0x85,0x84,0x4c,0x4f,0x41,0x44,0x95,0x84,
                      0x4c,0x4f,0x43,0x4b,0xc3,0x04,0x4c,0x4f,0x47,0x28,0xc7,0x83,
                      0x4c,0x45,0x54,0x89,0x03,0x4c,0x4e,0x28,0xc8,0x85,0x4d,0x45,
                      0x52,0x47,0x45,0xc1,0x05,0x4d,0x49,0x44,0x24,0x28,0xa2,0x85,
                      0x4d,0x55,0x53,0x49,0x43,0x9e,0x03,0x4d,0x4f,0x44,0xd4,0x85,
                      0x4e,0x4f,0x49,0x53,0x45,0xd6,0x84,0x4e,0x45,0x58,0x54,0x90,
                      0x83,0x4e,0x45,0x57,0x87,0x03,0x4e,0x4f,0x54,0xd3,0x84,0x4f,
                      0x55,0x54,0x40,0xa9,0x82,0x4f,0x4e,0x94,0x02,0x4f,0x52,0xd1,
                      0x88,0x50,0x4f,0x53,0x49,0x54,0x49,0x4f,0x4e,0xd9,0x87,0x50,
                      0x41,0x54,0x54,0x45,0x52,0x4e,0xda,0x87,0x50,0x43,0x49,0x52,
                      0x43,0x4c,0x45,0xbf,0x86,0x50,0x43,0x4f,0x4c,0x4f,0x52,0xb2,
                      0x06,0x50,0x4f,0x49,0x4e,0x54,0x28,0xdc,0x85,0x50,0x41,0x49,
                      0x4e,0x54,0xd4,0x05,0x50,0x45,0x45,0x4b,0x28,0xa8,0x85,0x50,
                      0x48,0x4f,0x4d,0x45,0xb5,0x85,0x50,0x4c,0x49,0x4e,0x45,0xad,
                      0x85,0x50,0x4d,0x4f,0x44,0x45,0xa4,0x85,0x50,0x4d,0x4f,0x56,
                      0x45,0xb0,0x85,0x50,0x52,0x49,0x4e,0x54,0x88,0x85,0x50,0x53,
                      0x4b,0x49,0x50,0xb9,0x85,0x50,0x54,0x45,0x53,0x54,0x83,0x84,
                      0x50,0x41,0x47,0x45,0xb7,0x84,0x50,0x4c,0x4f,0x54,0x93,0x84,
                      0x50,0x4f,0x4b,0x45,0x98,0x04,0x50,0x4f,0x53,0x48,0xdd,0x04,
                      0x50,0x4f,0x53,0x56,0xde,0x83,0x50,0x41,0x4c,0xcf,0x87,0x52,
                      0x45,0x53,0x54,0x4f,0x52,0x45,0x9c,0x07,0x52,0x49,0x47,0x48,
                      0x54,0x24,0x28,0xa1,0x86,0x52,0x45,0x4e,0x41,0x4d,0x45,0xc2,
                      0x86,0x52,0x45,0x53,0x55,0x4d,0x45,0xb3,0x86,0x52,0x45,0x54,
                      0x55,0x52,0x4e,0x8f,0x85,0x52,0x45,0x53,0x45,0x54,0xd2,0x85,
                      0x52,0x4c,0x49,0x4e,0x45,0xae,0x85,0x52,0x4d,0x4f,0x56,0x45,
                      0xb1,0x85,0x52,0x4f,0x50,0x45,0x4e,0xa2,0x84,0x52,0x45,0x41,
                      0x44,0x84,0x04,0x52,0x4e,0x44,0x28,0xc0,0x83,0x52,0x45,0x4d,
                      0x80,0x83,0x52,0x55,0x4e,0x86,0x07,0x53,0x50,0x41,0x43,0x45,
                      0x24,0x28,0xd5,0x86,0x53,0x45,0x41,0x52,0x43,0x48,0xc9,0x85,
                      0x53,0x4f,0x55,0x4e,0x44,0xd5,0x05,0x53,0x54,0x52,0x24,0x28,
                      0xa5,0x84,0x53,0x41,0x56,0x45,0x96,0x04,0x53,0x47,0x4e,0x28,
                      0xca,0x04,0x53,0x49,0x4e,0x28,0xc1,0x04,0x53,0x49,0x5a,0x45,
                      0xab,0x04,0x53,0x50,0x43,0x28,0xaa,0x04,0x53,0x51,0x52,0x28,
                      0xcb,0x04,0x53,0x54,0x45,0x50,0x9f,0x84,0x53,0x54,0x4f,0x50,
                      0x91,0x84,0x53,0x57,0x41,0x50,0xc5,0x83,0x53,0x45,0x54,0xd1,
                      0x85,0x54,0x45,0x4d,0x50,0x4f,0x9f,0x04,0x54,0x41,0x42,0x28,
                      0xa9,0x04,0x54,0x41,0x4e,0x28,0xc3,0x84,0x54,0x48,0x45,0x4e,
                      0x8c,0x02,0x54,0x4f,0x9e,0x86,0x55,0x4e,0x4c,0x4f,0x43,0x4b,
                      0xc4,0x05,0x55,0x53,0x49,0x4e,0x47,0xb5,0x84,0x55,0x53,0x52,
                      0x28,0xa0,0x86,0x56,0x45,0x52,0x49,0x46,0x59,0x97,0x85,0x56,
                      0x4f,0x49,0x43,0x45,0xd8,0x04,0x56,0x41,0x4c,0x28,0xa7,0x85,
                      0x57,0x4f,0x50,0x45,0x4e,0xa1,0x84,0x57,0x41,0x49,0x54,0xc7,
                      0x03,0x58,0x4f,0x52,0xd2,0x00,
                      } },
      { 0xf980, 252, {
                      0x7b,0x6a,0x50,0x69,0x00,0x00,0xff,0x6b,0xf0,0x68,0x92,0x68,
                      0xe8,0x68,0xa7,0x6a,0x00,0x00,0xbf,0x68,0xd5,0x69,0x26,0x6a,
                      0x68,0x6a,0xa2,0x6b,0xc0,0x6a,0xc0,0x69,0x00,0x00,0x5f,0x69,
                      0x00,0x00,0x5f,0x6c,0x62,0x6a,0xfa,0x6a,0x7b,0x6b,0xf4,0x6b,
                      0x85,0x6b,0x19,0x6b,0x47,0x6a,0x6b,0x6b,0x00,0x00,0x68,0x6c,
                      0xc3,0x6b,0xd3,0x6b,0xdf,0x6a,0xdd,0x6b,0xaa,0x69,0xc7,0x69,
                      0xd9,0x6a,0xa3,0x69,0xe4,0x69,0xb1,0x69,0x00,0x6b,0x32,0x6b,
                      0x02,0x6a,0x94,0x6a,0x6c,0x68,0xa7,0x6b,0xd8,0x68,0x9c,0x69,
                      0x88,0x6a,0xd0,0x68,0xb8,0x6b,0x2c,0x6a,0xad,0x6a,0x06,0x6b,
                      0x7d,0x69,0x2b,0x69,0x63,0x68,0x01,0x69,0xc6,0x6a,0x89,0x68,
                      0xce,0x69,0xcc,0x6a,0x38,0x6b,0x26,0x6b,0x00,0x00,0x41,0x69,
                      0x6e,0x6a,0x32,0x6c,0x60,0x6b,0x00,0x00,0x00,0x00,0x76,0x6b,
                      0x00,0x00,0x00,0x00,0x66,0x69,0x00,0x00,0x00,0x00,0x00,0x00,
                      0x18,0x6a,0x32,0x69,0xeb,0x69,0x1f,0x6a,0x00,0x00,0x00,0x00,
                      0x00,0x00,0x80,0x6b,0x00,0x00,0x00,0x00,0xe0,0x68,0x9a,0x6a,
                      0xb3,0x6a,0x12,0x69,0x8e,0x6a,0x00,0x00,0x00,0x00,0x00,0x00,
                      0x70,0x6c,0x13,0x6b,0x2c,0x6b,0x09,0x6a,0x00,0x00,0x44,0x6b,
                      0x21,0x6c,0x16,0x6c,0x00,0x00,0x00,0x00,0x3d,0x6c,0x6c,0x6c,
                      0x49,0x6b,0xd8,0x6b,0x52,0x6c,0x46,0x6c,0x4a,0x6c,0x42,0x6c,
                      0x4e,0x6c,0x56,0x6c,0x83,0x6c,0x86,0x6c,0x80,0x6c,0x77,0x6c,
                      0x7a,0x6c,0x00,0x00,0xce,0x6b,0x7d,0x6c,0x74,0x6c,0x89,0x6c,
                      } },
      { 0xfa7c, 58, {
                      0x14,0x47,0x1f,0x47,0x27,0x47,0x32,0x47,0x59,0x47,0x6b,0x47,
                      0xd8,0x47,0x03,0x48,0x2b,0x48,0x46,0x48,0x60,0x48,0x77,0x48,
                      0x94,0x48,0x99,0x48,0xad,0x48,0xf1,0x48,0x0b,0x49,0x22,0x49,
                      0x30,0x49,0xbe,0x49,0xbe,0x49,0x1a,0x4a,0x74,0x4a,0x91,0x4a,
                      0xa6,0x4a,0xbb,0x4a,0xc8,0x4a,0xcd,0x4a,0xcd,0x4a,
                      } },
      { 0xfab6, 36, {
                      0x1a,0x32,0x58,0x9b,0xf1,0xc1,0xf1,0xd1,0x3a,0x58,0x9b,0x4f,
                      0xcd,0x4f,0x70,0xcb,0x78,0x28,0x04,0x3e,0x80,0x12,0x13,0x79,
                      0x12,0x13,0xd6,0x80,0xfe,0x02,0xda,0x7b,0x1b,0xc3,0xfa,0x1a,
                      } },
      { 0xfadb, 7, {
                      0x7e,0x12,0x13,0x23,0xc3,0xfa,0x1a,
                      } },
      { 0xfae2, 17, {
                      0xdd,0x7e,0x00,0x87,0x30,0x01,0x3c,0xcb,0x3f,0xce,0x02,0x5f,
                      0x16,0x00,0xdd,0x19,0xc9,
                      } },
      { 0xfaf3, 9, {
                      0x21,0x15,0xa2,0x22,0x5a,0x9b,0xc3,0x6f,0x1c,
                      } },
      { 0x1b25, 84, {
                      0x4f,0xfe,0x41,0x38,0x08,0xfe,0x5b,0x30,0x48,0xd6,0x3e,0x18,
                      0x0a,0xfe,0x3c,0x38,0x40,0xfe,0x3f,0x30,0x3c,0xd6,0x3c,0xd5,
                      0xe5,0x6f,0x26,0x00,0x29,0x11,0x7c,0xfa,0x19,0x5e,0x23,0x56,
                      0xe1,0x1a,0x47,0x13,0x1a,0xb9,0x20,0x21,0xd5,0xc5,0xe5,0x78,
                      0xe6,0x7f,0x47,0x13,0x23,0x05,0xca,0xb6,0xfa,0x1a,0xbe,0x20,
                      0x02,0x18,0xf4,0xe1,0xc1,0xd1,0x78,0xe6,0x7f,0x83,0x5f,0x30,
                      0x01,0x14,0x13,0x18,0xd8,0xd1,0xc3,0xdb,0xfa,0xc3,0xdb,0xfa,
                      } },
      { 0x5328, 126, {
                      0x06,0x00,0xfe,0xfe,0x38,0x05,0x47,0x4e,0x23,0x18,0x1f,0x4f,
                      0xe5,0x79,0x87,0xc6,0x80,0x6f,0x26,0xf9,0x30,0x01,0x24,0x5e,
                      0x23,0x56,0x7a,0xb3,0x28,0x09,0xeb,0x7e,0xe6,0x3f,0x57,0x23,
                      0x23,0x18,0x39,0xe1,0x18,0x51,0xe5,0x11,0x43,0x68,0x1a,0xb7,
                      0x28,0x25,0x67,0x13,0xcb,0x7c,0x28,0x0b,0x1a,0xb8,0x20,0x0f,
                      0x13,0x1a,0xb9,0x28,0x19,0x18,0x09,0x78,0xb7,0x20,0x05,0x1a,
                      0xb9,0x28,0x0f,0x13,0x7c,0xe6,0x3f,0x83,0x5f,0x30,0x01,0x14,
                      0x13,0x18,0xd7,0xe1,0x18,0x21,0x13,0xeb,0x7a,0xe6,0x3f,0x57,
                      0x7e,0xcd,0xa6,0x53,0x23,0x15,0x20,0xf8,0xe1,0x78,0xb7,0x20,
                      0x0e,0x79,0xfe,0x97,0x28,0x04,0xfe,0x94,0x20,0x05,0x3e,0x02,
                      0x32,0x2c,0x9e,0xc3,0x71,0x52,
                      } },
      { 0x1c6f, 3, { 0x2a,0x5a,0x9b } }, /* LD HL,(9B5Ah) relink */
      { 0x5261, 3, { 0xc3,0xf3,0xfa } }, /* JP FAF3h full relink */
      { 0x5639, 2, { 0xe2,0xfa } }       /* CALL FAE2h skip helper */
    };
    unsigned pi;
    for (pi = 0; pi < sizeof(patch) / sizeof(patch[0]); pi++)
      memcpy(m->ram + patch[pi].addr, patch[pi].b, patch[pi].len);
  }
  m->cpu.sp = 0x10f0;
  m->cpu.pc = 0x1200;
  m->cpu.halted = 0;
  m->started = 1;
  return MZ1500_OK;
}

int mz1500_load_tape(mz1500_t *m, const uint8_t *data, size_t len) {
  /* Direct MZT/MZF load+exec, as mzplayer runFile(): header at 10F0h,
   * body bytes in 1000h-CFFFh go to RAM (others dropped), SP=10F0h,
   * PC=exec.  Header fields: size 12h, load 14h, exec 16h. */
  size_t size, k;
  unsigned load, exec;
  if (!m || !data || len < 128) return MZ1500_ERR_ARG;
  size = data[0x12] | ((size_t)data[0x13] << 8);
  load = data[0x14] | (data[0x15] << 8);
  exec = data[0x16] | (data[0x17] << 8);
  if (size > len - 128) size = len - 128;
  memcpy(m->ram + 0x10f0, data, 128);
  for (k = 0; k < size; k++) {
    unsigned a = (load + (unsigned)k) & 0xffff;
    if (a >= 0x1000 && a < 0xd000) m->ram[a] = data[128 + k];
  }
  m->cpu.sp = 0x10f0;
  m->cpu.pc = (uint16_t)exec;
  m->cpu.halted = 0;
  m->started = 1;
  return MZ1500_OK;
}

/* ---- input ---- */
void mz1500_set_key(mz1500_t *m, int row, uint8_t bits) {
  if (m && row >= 0 && row < 16) m->keys[row] = bits;
}
uint8_t mz1500_key_row(const mz1500_t *m, int row) {
  return (m && row >= 0 && row < 16) ? m->keys[row] : 0;
}
void mz1500_set_joy(mz1500_t *m, int port, uint8_t bits) {
  if (!m || port < 0 || port > 1) return;
  if (m->joy_type[port] == 2) { /* disconnected: bits ignored */
    m->joy_present[port] = 0;
    m->joy_bits[port] = 0;
    return;
  }
  m->joy_present[port] = 1;
  m->joy_bits[port] = bits;
}
void mz1500_set_joy_type(mz1500_t *m, int port, int type) {
  if (!m || port < 0 || port > 1) return;
  if (type == 2) { /* unplug: reads as no stick at E008h */
    m->joy_type[port] = 2;
    m->joy_present[port] = 0;
    m->joy_bits[port] = 0;
    return;
  }
  m->joy_type[port] = type ? 1 : 0;
  m->joy_present[port] = 1;
}
int mz1500_joy_present(const mz1500_t *m, int port) {
  if (!m || port < 0 || port > 1) return 0;
  return m->joy_present[port];
}
void mz1500_set_ramfile(mz1500_t *m, int present) {
  if (m) m->ramfile_present = present ? 1 : 0;
}
int mz1500_ramfile_present(const mz1500_t *m) {
  return m ? m->ramfile_present : 0;
}

/* ---- run ---- */
static void run_frame(mz1500_t *m, int do_render) {
  int64_t lim;
  if (!m) return;
  /* Advance phase bases to the latest boundary at or before now
   * (cpu.t only moves inside run_frame, so each loop runs at
   * most a couple of iterations). */
  while (m->frame_base + MZ1500_FRAME_T <= m->cpu.t)
    m->frame_base += MZ1500_FRAME_T;
  while (m->tempo_base + TEMPO_T <= m->cpu.t)
    m->tempo_base += TEMPO_T;
  while (m->blink_from + BLINK_HALF <= m->cpu.t) {
    m->blink_from += BLINK_HALF;
    m->blink_bit ^= 1;
  }
  lim = m->cpu.t + MZ1500_FRAME_T;
  while (m->cpu.t < lim) {
    /* mzplayer wraps cpu.takeInt to release the PIO line */
    if (m->cpu.int_line && m->cpu.iff1 && !m->cpu.ei_delay &&
        !m->cpu.nmi_pending) {
      m->cpu.ipc = m->cpu.pc;
      m->cpu.t0 = m->cpu.t;
      m->cpu.acc = 0; m->cpu.wacc = 0; m->cpu.i_int = 1;
      z80_take_int(&m->cpu);
      if (m->pio_pend) {
        m->pio_pend = 0;
        z80_irq(&m->cpu, -1);
      }
    } else {
      z80_step(&m->cpu);
    }
    if (!m->started && m->cpu.pc >= 0x1200 && m->cpu.pc < 0xd000)
      m->started = 1;
    if (m->cpu.t - m->pit_t >= LINE_T) pit_sync(m);
    if (m->snd_on) {
      while (m->snd_next <= m->cpu.t) {
        speaker_level(m, m->snd_next, !m->snd_level);
        m->snd_next += m->snd_half;
      }
    }
  }
  if (do_render) render(m);
}
void mz1500_run_frame(mz1500_t *m) { run_frame(m, 1); }
void mz1500_run_frame_no_render(mz1500_t *m) { run_frame(m, 0); }

const uint8_t *mz1500_framebuffer(mz1500_t *m) {
  return m ? m->fb : NULL;
}

int mz1500_set_audio_rate(mz1500_t *m, int sample_rate_hz) {
  if (!m || sample_rate_hz < 8000 || sample_rate_hz > 192000)
    return MZ1500_ERR_ARG;
  m->audio_rate = sample_rate_hz;
  return MZ1500_OK;
}

/* Apply queued PSG writes with t <= upto_t (debug accessors;
 * consumes them, so a later mz1500_audio() will not re-apply).
 * Speaker events are left queued. */
static void flush_psg_events(mz1500_t *m, int64_t upto_t) {
  int i, kept = 0;
  for (i = 0; i < m->audio_ev_n; i++) {
    int idx = (m->audio_ev_head + i) % AUDIO_EV_MAX;
    if (m->audio_ev[idx].kind == 0 && m->audio_ev[idx].t <= upto_t) {
      if (m->audio_ev[idx].a & 1) psg_write(m, 0, m->audio_ev[idx].b);
      if (m->audio_ev[idx].a & 2) psg_write(m, 1, m->audio_ev[idx].b);
    } else {
      int dst = (m->audio_ev_head + kept) % AUDIO_EV_MAX;
      m->audio_ev[dst] = m->audio_ev[idx];
      kept++;
    }
  }
  m->audio_ev_n = kept;
}

/* Stereo rendering from timestamped events: each sample is the
 * time-average of PSG level (left chip 0, right chip 1) plus the
 * mono speaker duty, split at event times and PSG tick
 * boundaries, then DC-blocked (y = x - xp + 0.995*yp, as
 * mzplayer's audio.js).  The DC blocker removes the unipolar
 * offset whose step at note onset was a title's start
 * click; speaker amplitude 8192 matches one full-volume PSG
 * channel's peak.  The speaker contribution additionally goes
 * through a one-pole low-pass (alpha SPK_ALPHA/256 per sample):
 * an isolated SOUNDMSK mask step in silence (a title game
 * start, measured 2026-12-18: -8185 in one sample, both
 * channels, 0.56 s after SPACE and before the BGM) otherwise
 * clicks at full amplitude, while duty-cycle PCM (Thunder
 * Force voice) keeps its average level through a linear
 * filter.  Alpha 64/256 measured 2026-12-18: that step's
 * sample-to-sample delta 6881 -> 1964, PCM voice
 * RMS 2764 -> 2035 (peak 7636, still clearly audible), Door
 * Door BGM RMS unchanged.  Alpha 32 halved the step again
 * but cut voice RMS to 1560 (corner ~900 Hz, muffled).  Alpha is per-sample at the frontend rate, so the
 * corner scales with sample rate; rates near 44.1 kHz are the
 * norm.
 * The PSG contribution likewise goes through a one-pole
 * low-pass (alpha PSG_ALPHA/256, corner ~6.9 kHz at 44.1 kHz):
 * a title uses only full-volume on/off tones up to ~2.4 kHz
 * (tone 47, no noise channel, no speaker; measured
 * 2026-12-18), whose square harmonics above 10 kHz carry
 * 1.6% of title energy (plus ~0.3% inharmonic foldback at
 * 1.9 kHz) and read as slight noise through a flat digital
 * path, where the real analogue output softens them.  Alpha
 * 160/256 measured on captured audio: a title screen >10 kHz
 * energy 1.56% -> 0.46%, RMS 5619 -> 5448; a title BGM
 * >10 kHz 0.62% -> 0.18%, RMS 4065 -> 4017.  The speaker
 * path is not filtered here (it has its own smoothing), so
 * PCM voice level is unchanged. */
#define SPK_AMP 8192
#define SPK_ALPHA 64 /* /256 per sample */
#define PSG_ALPHA 160 /* /256 per sample */
/* Advance one PSG chip by elapsed T x1024 in bulk.  The stereo
 * renderer used to step segment by segment at every chip tick
 * (16 T: ~3733 segments per frame, each with 64-bit multiplies
 * and per-chip loops), which cost ~4.0 ms/frame on the PSP-1000
 * (perf log 2026-12-19) for 735 samples.  Chip level only
 * changes when an audible output flips or a write event lands,
 * so the renderer now chunks at those boundaries and catches
 * the chip state up here with modulo arithmetic.  Final
 * cnt/out/lfsr/nout/acc_fixed are identical to stepping
 * psg_tick() tick by tick. */
static void psg_advance(mz1500_t *m, int chip, int elapsed) {
  int acc = m->psg[chip].acc_fixed + elapsed;
  int ticks = acc >> 14; /* tick = 16 T x1024 = 16384 */
  int i, flips2 = 0, out2_before = m->psg[chip].out[2], shifts = 0;
  m->psg[chip].acc_fixed = acc & 16383;
  if (!ticks) return;
  for (i = 0; i < 3; i++) {
    int cnt = m->psg[chip].cnt[i];
    if (ticks < cnt) {
      m->psg[chip].cnt[i] = cnt - ticks;
    } else {
      int per = m->psg[chip].tone[i] ? m->psg[chip].tone[i] : 1;
      int rem = ticks - cnt;
      int flips = 1 + rem / per;
      m->psg[chip].cnt[i] = per - (rem % per);
      if (flips & 1) m->psg[chip].out[i] ^= 1;
      if (i == 2) flips2 = flips;
    }
  }
  if ((m->psg[chip].noise & 3) == 3) {
    /* Noise clocked by tone 2 rising edges (psg_tick). */
    shifts = out2_before ? flips2 / 2 : (flips2 + 1) / 2;
  } else {
    int cnt = m->psg[chip].cnt[3];
    if (ticks < cnt) {
      m->psg[chip].cnt[3] = cnt - ticks;
    } else {
      int per = 16 << (m->psg[chip].noise & 3);
      int rem = ticks - cnt;
      shifts = 1 + rem / per;
      m->psg[chip].cnt[3] = per - (rem % per);
    }
  }
  while (shifts-- > 0) psg_shift(m, chip);
}
/* Ticks until the next audible output flip on this chip, or a
 * huge value if nothing audible can flip (all volumes 15).
 * Noise in mode 3 flips with tone 2, so its cnt bounds it. */
static int psg_flip_ticks(mz1500_t *m, int chip) {
  int best = 0x3fffffff, i;
  for (i = 0; i < 3; i++)
    if (m->psg[chip].vol[i] < 15 && m->psg[chip].cnt[i] < best)
      best = m->psg[chip].cnt[i];
  if (m->psg[chip].vol[3] < 15) {
    int c = (m->psg[chip].noise & 3) == 3 ? m->psg[chip].cnt[2]
                                          : m->psg[chip].cnt[3];
    if (c < best) best = c;
  }
  return best;
}
int mz1500_audio(mz1500_t *m, int16_t *out, int max_frames) {
  int64_t sample_len_fixed;
  int s;
  if (!m || !out || max_frames < 0) return MZ1500_ERR_ARG;
  sample_len_fixed = ((int64_t)MZ1500_CPU_HZ * 1024 + m->audio_rate / 2) /
                     m->audio_rate;
  if (!m->audio_started) {
    m->audio_t_fixed = m->cpu.t * 1024 -
                       (int64_t)max_frames * sample_len_fixed;
    m->audio_started = 1;
  } else if (m->cpu.t * 1024 - m->audio_t_fixed >
             (int64_t)MZ1500_CPU_HZ * 1024) {
    /* Over a second behind (frontend pause): resync to now. */
    m->audio_t_fixed = m->cpu.t * 1024 -
                       (int64_t)max_frames * sample_len_fixed;
    while (m->audio_ev_n > 0 &&
           m->audio_ev[m->audio_ev_head].t * 1024 < m->audio_t_fixed) {
      int idx = m->audio_ev_head;
      if (m->audio_ev[idx].kind == 0) {
        if (m->audio_ev[idx].a & 1) psg_write(m, 0, m->audio_ev[idx].b);
        if (m->audio_ev[idx].a & 2) psg_write(m, 1, m->audio_ev[idx].b);
      } else m->spk_level = m->audio_ev[idx].a;
      m->audio_ev_head = (m->audio_ev_head + 1) & (AUDIO_EV_MAX - 1);
      m->audio_ev_n--;
    }
  }
  { /* reciprocal for /sample_len_fixed without 64-bit division */
    uint32_t inv = (uint32_t)((1ULL << 32) / (uint64_t)sample_len_fixed);
    uint32_t level[2];
    /* Cached next-event time (T x1024), refreshed on consume, so
     * the segment loop does not recompute t * 1024 per segment. */
    int64_t ev_t = m->audio_ev_n > 0
                     ? m->audio_ev[m->audio_ev_head].t * 1024 : 0;
    level[0] = psg_level29(m, 0);
    level[1] = psg_level29(m, 1);
    for (s = 0; s < max_frames; s++) {
      int64_t pos = m->audio_t_fixed;
      int rem = (int)sample_len_fixed;
      uint64_t sum[2] = { 0, 0 };
      int spk_sum = 0;
      int ch;
      while (rem > 0) {
        int seg = rem;
        int flip_seg[2];
        /* next event boundary */
        if (m->audio_ev_n > 0) {
          int64_t ev_off = ev_t - pos;
          if (ev_off <= 0) {
            int idx = m->audio_ev_head;
            if (m->audio_ev[idx].kind == 0) {
              if (m->audio_ev[idx].a & 1) {
                psg_write(m, 0, m->audio_ev[idx].b);
                level[0] = psg_level29(m, 0);
              }
              if (m->audio_ev[idx].a & 2) {
                psg_write(m, 1, m->audio_ev[idx].b);
                level[1] = psg_level29(m, 1);
              }
            } else m->spk_level = m->audio_ev[idx].a;
            m->audio_ev_head = (m->audio_ev_head + 1) & (AUDIO_EV_MAX - 1);
            m->audio_ev_n--;
            if (m->audio_ev_n > 0)
              ev_t = m->audio_ev[m->audio_ev_head].t * 1024;
            continue;
          }
          if (ev_off < seg) seg = (int)ev_off;
        }
        /* Next audible flip per chip (level is constant until
         * then); chunk there instead of at every 16 T tick. */
        for (ch = 0; ch < 2; ch++) {
          int ft = psg_flip_ticks(m, ch);
          flip_seg[ch] = ft >= 0x3fffffff ? 0x3fffffff
                        : ft * 16384 - m->psg[ch].acc_fixed;
          if (flip_seg[ch] < seg) seg = flip_seg[ch];
        }
        if (level[0]) sum[0] += (uint64_t)level[0] * (uint32_t)seg;
        if (level[1]) sum[1] += (uint64_t)level[1] * (uint32_t)seg;
        if (m->spk_level) spk_sum += seg;
        for (ch = 0; ch < 2; ch++) {
          psg_advance(m, ch, seg);
          if (seg == flip_seg[ch]) level[ch] = psg_level29(m, ch);
        }
        pos += seg;
        rem -= seg;
      }
      m->audio_t_fixed = pos;
      { /* speaker duty -> one-pole low-pass (see SPK_ALPHA);
         * target = spk_sum * SPK_AMP / sample_len_fixed via inv */
        int32_t target = (int32_t)(((uint64_t)(uint32_t)spk_sum * inv) >> 19);
        m->spk_filt += (int32_t)(((target * 256 - m->spk_filt) *
                                 SPK_ALPHA) >> 8);
      }
      for (ch = 0; ch < 2; ch++) {
        /* x = sum / (sample_len_fixed * 65536): level is frac*2^29,
         * average frac = sum/(sample_len*2^29), scaled by 32767
         * with /4 gain staging (psg_render) ~= sum/(sample_len*2^16).
         * Split multiply keeps every product 32x32->64. */
        uint64_t a = sum[ch] >> 16;
        int32_t x = (int32_t)((((a >> 16) * inv) >> 16) +
                              (((a & 0xffffu) * inv) >> 32));
        int32_t y;
        m->psg_filt[ch] += (int32_t)(((x * 256 - m->psg_filt[ch]) *
                                     PSG_ALPHA) >> 8);
        x = m->psg_filt[ch] / 256;
        x += m->spk_filt / 256;
        /* dc_yp is y x256 so the 0.995 decay does not stall at a
         * small constant offset (integer y/200 truncation). */
        y = x - m->dc_xp[ch] +
            (m->dc_yp[ch] - m->dc_yp[ch] / 200) / 256;
        m->dc_xp[ch] = x;
        m->dc_yp[ch] = y * 256;
        if (y > 32767) y = 32767;
        if (y < -32768) y = -32768;
        out[s * 2 + ch] = (int16_t)y;
      }
    }
  }
  return max_frames;
}

/* Save state: magic + size + whole state struct (pointers restored
 * on load).  Same-build/same-architecture only. */
/* ST10: state layout changed (QD moved to struct tail, audio
 * event queue 16384 -> 4096, z80 ram pointer) for PSP-1000
 * cache locality, 2026-12-19.  ST11: dirty-render tracking
 * arrays added, same day.  ST12: MZ-1R18 RAM FILE state
 * (64 KB + address counter + present flag) added 2026-12-25.
 * Older states are unreadable. */
#define MZ1500_STATE_MAGIC "MZ15ST12"
size_t mz1500_state_size(mz1500_t *m) {
  return m ? 16 + sizeof(*m) : 0;
}
int mz1500_state_save(mz1500_t *m, uint8_t *out, size_t len) {
  uint32_t n;
  if (!m || !out || len < 16 + sizeof(*m)) return MZ1500_ERR_ARG;
  memcpy(out, MZ1500_STATE_MAGIC, 8);
  n = (uint32_t)sizeof(*m);
  memcpy(out + 8, &n, 4);
  memset(out + 12, 0, 4);
  memcpy(out + 16, m, sizeof(*m));
  return MZ1500_OK;
}
int mz1500_state_load(mz1500_t *m, const uint8_t *in, size_t len) {
  uint32_t n;
  if (!m || !in || len < 16 + sizeof(*m)) return MZ1500_ERR_ARG;
  if (memcmp(in, MZ1500_STATE_MAGIC, 8) != 0) return MZ1500_ERR_ARG;
  memcpy(&n, in + 8, 4);
  if (n != sizeof(*m)) return MZ1500_ERR_ARG;
  memcpy(m, in + 16, sizeof(*m));
  m->cpu.ctx = m; m->cpu.ram = m->ram;
  m->cpu.rd = mem_rd; m->cpu.wr = mem_wr;
  m->cpu.inp = io_inp; m->cpu.outp = io_outp; m->cpu.onreti = NULL;
  m->pit.ctx = m;
  m->pit.onout = pit_onout;
  m->render_dirty_global = 1; /* frontend dst does not match state */
  render(m);
  return MZ1500_OK;
}

/* ---- debug accessors ---- */
int64_t mz1500_cpu_t(const mz1500_t *m) { return m ? m->cpu.t : 0; }
int64_t mz1500_wait_t(const mz1500_t *m) { return m ? m->wait_t : 0; }
void mz1500_set_pcg_wait(mz1500_t *m, int threshold_t) {
  if (!m) return;
  m->pcg_wait_t = threshold_t < 0 ? 0
                : threshold_t > LINE_T ? LINE_T : threshold_t;
}
int mz1500_pcg_wait(const mz1500_t *m) { return m ? m->pcg_wait_t : 0; }
int64_t mz1500_pcg_access_count(const mz1500_t *m) {
  return m ? m->pcg_access_n : 0;
}
uint16_t mz1500_pc(const mz1500_t *m) { return m ? m->cpu.pc : 0; }
uint8_t mz1500_ram_peek(const mz1500_t *m, uint16_t a) {
  return m ? m->ram[a] : 0;
}
uint8_t mz1500_pri(const mz1500_t *m) { return m ? m->pri : 0; }
const uint8_t *mz1500_palette(const mz1500_t *m) { return m ? m->pal : NULL; }
const uint8_t *mz1500_vram(const mz1500_t *m) { return m ? m->vram : NULL; }
const uint8_t *mz1500_pcg(const mz1500_t *m, int plane) {
  return (m && plane >= 0 && plane < 3) ? m->pcg[plane] : NULL;
}

int mz1500_psg_get_state(const mz1500_t *m, int chip,
                         mz1500_psg_state_t *st) {
  int i;
  if (!m || !st || chip < 0 || chip > 1) return MZ1500_ERR_ARG;
  flush_psg_events((mz1500_t *)m, m->cpu.t);
  for (i = 0; i < 3; i++) {
    st->tone[i] = m->psg[chip].tone[i];
    st->out[i] = m->psg[chip].out[i];
  }
  for (i = 0; i < 4; i++) {
    st->vol[i] = m->psg[chip].vol[i];
    st->cnt[i] = m->psg[chip].cnt[i];
  }
  st->noise = m->psg[chip].noise;
  st->lfsr = m->psg[chip].lfsr;
  st->latch = m->psg[chip].latch;
  st->nout = m->psg[chip].nout;
  st->acc = m->psg[chip].acc_fixed / 1024;
  return MZ1500_OK;
}
int mz1500_psg_render_debug(mz1500_t *m, int chip, int16_t *out, int n,
                            int tps) {
  if (!m || !out || chip < 0 || chip > 1 || n < 0 || tps <= 0)
    return MZ1500_ERR_ARG;
  flush_psg_events(m, m->cpu.t);
  psg_render(m, chip, out, n, (int64_t)tps * 1024, 1, 0);
  return MZ1500_OK;
}
int mz1500_psg_write_count(const mz1500_t *m) {
  return m ? m->psg_log_total : 0;
}
int mz1500_psg_write_get(const mz1500_t *m, int i,
                         int64_t *t, int *mask, int *value) {
  if (!m || i < 0 || i >= m->psg_log_n) return MZ1500_ERR_ARG;
  if (t) *t = m->psg_log[i].t;
  if (mask) *mask = m->psg_log[i].mask;
  if (value) *value = m->psg_log[i].value;
  return MZ1500_OK;
}
