/* mz1500.h -- MZ-1500 emulator core, public API (DESIGN.md section 4.3).
 *
 * C99, no OS dependencies, integer only, all state in one struct
 * (no globals).  Allocation happens only in mz1500_create().
 *
 * Provenance: translated from mzplayer (MIT, Copyright (c) 2026 nezipop;
 * see LICENSE.mzplayer) with the F0 priority compositing corrected to the
 * hardware rule (SPEC.md section 3).  No code from mz800emu (GPLv3).
 */
#ifndef MZ1500_H
#define MZ1500_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mz1500 mz1500_t;

#define MZ1500_FB_W 320
#define MZ1500_FB_H 200
#define MZ1500_FRAME_T 59736 /* 228 T x 262 lines */
#define MZ1500_CPU_HZ 3579545

/* Return codes for the int-returning functions. */
#define MZ1500_OK 0
#define MZ1500_ERR_ARG (-1)      /* bad argument / bad image */
#define MZ1500_ERR_NOT_IMPL (-2) /* not implemented (tape-via-monitor) */

mz1500_t *mz1500_create(void);
void mz1500_destroy(mz1500_t *m);
/* CPU reset + bank reset (mzplayer reset() semantics; RAM/VRAM/PCG kept). */
void mz1500_reset(mz1500_t *m);

/* ROM: monitor 10240 bytes (IPL 4KB + extension 6KB at E800h-FFFFh),
 * cgrom 4096 bytes.  Either may be NULL to keep the bundled compatible
 * ROM (mzplayer MZP-1500 monitor / MZFONT700, clean room, MIT).
 * Does not reset the machine; call mz1500_reset() afterwards. */
int mz1500_set_rom(mz1500_t *m, const uint8_t *monitor, const uint8_t *cgrom);
/* Copy the current ROM images out (monitor 10240 bytes, cgrom
 * 4096 bytes; either may be NULL).  On a fresh instance this
 * gives the bundled compatible ROMs with all runtime patches
 * applied, as shipped in samples/MONITOR1500.ROM and
 * samples/CGROM1500.ROM. */
int mz1500_get_rom(const mz1500_t *m, uint8_t *monitor, uint8_t *cgrom);

/* Media.  QD: load_qd takes a .qdf image (or a bare track, or MZT
 * bytes, auto-detected as mzplayer's insert does); load_mzt_as_qd
 * forces MZT->QD conversion (one or more MZT files in a row, as .q20).
 * Both may be called while the machine is running: manual swap with
 * no reset, by direct insert-replace or after mz1500_qd_eject()
 * (DESIGN.md 4.7; both procedures work).  Inserted media start
 * write-protected (mzplayer default); mz1500_qd_set_protect(m, 0)
 * allows write-back, qd_export then gives the .qdf image (call with
 * out=NULL to query the size in *len).  load_tape does a direct
 * MZT/MZF load+exec (128-byte header at 10F0h, body to RAM,
 * SP=10F0h, PC=exec).  load_basic starts the bundled clean-room
 * 1500 BASIC (MIT) the same way at 1200h. */
int mz1500_load_qd(mz1500_t *m, const uint8_t *data, size_t len);
int mz1500_load_mzt_as_qd(mz1500_t *m, const uint8_t *data, size_t len);
int mz1500_load_tape(mz1500_t *m, const uint8_t *data, size_t len);
int mz1500_load_basic(mz1500_t *m);
int mz1500_qd_export(mz1500_t *m, uint8_t *out, size_t *len);
void mz1500_qd_eject(mz1500_t *m);
void mz1500_qd_set_protect(mz1500_t *m, int protect);
int mz1500_qd_inserted(const mz1500_t *m);
int mz1500_qd_dirty(const mz1500_t *m); /* written since insert */

/* Input: key matrix rows 0-9, bits = keys held down (1 = down).
 * Joystick ports 0/1 (JA/JB lines at E008h bits 1-2 / 3-4).
 * Bits: U=1 D=2 L=4 R=8 A=16 B=32 RUN=64 SELECT=128
 * (RUN/SELECT only meaningful for AM7J TOWNS-pad encoding).
 * Ports start disconnected; software that detects a stick sees
 * none until a type is selected.  mz1500_set_joy_type selects
 * MZ-1X03 analog or AM7J digital adapter emulation (serial
 * protocol on JA1/JA2 resp. JB1/JB2, both ports) and plugs it in;
 * MZ1500_JOY_NONE unplugs it again.  Setting joystick bits also
 * plugs the selected stick/adapter in (ignored while NONE). */
enum { MZ1500_JOY_MZ1X03 = 0, MZ1500_JOY_AM7J = 1, MZ1500_JOY_NONE = 2 };
void mz1500_set_key(mz1500_t *m, int row, uint8_t bits);
uint8_t mz1500_key_row(const mz1500_t *m, int row); /* debug/test */
void mz1500_set_joy(mz1500_t *m, int port, uint8_t bits);
void mz1500_set_joy_type(mz1500_t *m, int port, int type);
int mz1500_joy_present(const mz1500_t *m, int port);

/* MZ-1R18 RAM FILE board (64 KB, ports EAh/EBh): present by
 * default, so MZ-5Z001 BASIC's RAM: device works out of the box
 * (a title asks for INIT"RAM:$FFFF"); set present=0 to
 * emulate a machine without the board (IN EAh reads FFh, writes
 * are ignored, contents are kept for when it is plugged back
 * in).  Contents survive mz1500_reset() (volatile board: zeroed
 * at create, not persisted across power-off) and are included
 * in save states.  BASIC probes for the board at startup, so
 * changing this after BASIC has booted needs a reset to take
 * effect there. */
void mz1500_set_ramfile(mz1500_t *m, int present);
int mz1500_ramfile_present(const mz1500_t *m);

/* Run one frame (59736 T; may overshoot by a few T, instruction unit).
 * Framebuffer: 320x200 indexed colours 0-7, palette already applied. */
void mz1500_run_frame(mz1500_t *m);
const uint8_t *mz1500_framebuffer(mz1500_t *m);
/* Run one frame without rendering into the indexed framebuffer,
 * for frontends that render directly (below) and would otherwise
 * pay for both passes plus the indexed->native conversion and its
 * memory traffic (PSP-1000: a title slow, 2026-12-19). */
void mz1500_run_frame_no_render(mz1500_t *m);
/* Render the current frame into the indexed framebuffer
 * (mz1500_framebuffer), for frontends that split run/render. */
void mz1500_render_indexed(mz1500_t *m);
/* Render the current frame as RGB565: dst receives 320x200 uint16
 * pixels (two per uint32 store; dst must be 4-byte aligned),
 * pal565[8] gives the frontend colour for each MZ colour 0-7.
 * The machine palette (F1h) is applied.  Output is identical to
 * converting mz1500_framebuffer() through pal565. */
void mz1500_render_rgb565(mz1500_t *m, uint32_t *dst,
                          const uint16_t pal565[8]);
/* Dirty-cell variant: dst must persist between calls holding
 * the previous frame; only changed cells are redrawn.
 * Pixel-identical output.  Call mz1500_render_invalidate()
 * after anything else writes into dst (e.g. an overlay) or
 * when dst changes. */
void mz1500_render_rgb565_cached(mz1500_t *m, uint32_t *dst,
                                 const uint16_t pal565[8]);
void mz1500_render_invalidate(mz1500_t *m);
/* Audio: stereo int16, left = PSG chip 0 (F2h), right = chip 1
 * (F3h), E9h writes both, plus the mono 8253 counter-0 speaker
 * (OUT0 gated by SOUNDMSK, 8255 port C bit 0) mixed into both
 * channels.  PSG writes and speaker level changes are queued
 * with their CPU times and rendered at the sample they fall in,
 * so rapid PCM (SOUNDMSK or control-word toggling) is heard;
 * output is DC-blocked.  The frontend paces generation (call
 * once per frame with ~rate/60 frames).  Sample rate is set
 * with mz1500_set_audio_rate (default 44100).  Returns frames
 * generated. */
int mz1500_set_audio_rate(mz1500_t *m, int sample_rate_hz);
int mz1500_audio(mz1500_t *m, int16_t *out, int max_frames);

/* Save state: whole-machine snapshot including QD media.  The format
 * is versioned but only guaranteed for the same build/architecture. */
size_t mz1500_state_size(mz1500_t *m);
int mz1500_state_save(mz1500_t *m, uint8_t *out, size_t len);
int mz1500_state_load(mz1500_t *m, const uint8_t *in, size_t len);

/* Debug / test accessors (headless verification against tests/vectors). */
int64_t mz1500_cpu_t(const mz1500_t *m);   /* T states since power on */
int64_t mz1500_wait_t(const mz1500_t *m);  /* accumulated wait T */
/* PCG-RAM wait threshold: phase (T) within the 228 T line before
 * which PCG window accesses wait.  Default 165; 170 is the
 * reference absolute value; 0 disables the wait. */
void mz1500_set_pcg_wait(mz1500_t *m, int threshold_t);
int mz1500_pcg_wait(const mz1500_t *m);
int64_t mz1500_pcg_access_count(const mz1500_t *m); /* debug */
uint16_t mz1500_pc(const mz1500_t *m);
uint8_t mz1500_ram_peek(const mz1500_t *m, uint16_t a); /* raw RAM */
uint8_t mz1500_pri(const mz1500_t *m);     /* F0h value (bits 0-1) */
const uint8_t *mz1500_palette(const mz1500_t *m); /* 8 entries */
const uint8_t *mz1500_vram(const mz1500_t *m);    /* 4096 bytes */
const uint8_t *mz1500_pcg(const mz1500_t *m, int plane); /* 8192 bytes, plane 0=B 1=R 2=G */

/* PSG debug state (mzplayer psg.js field names; acc in T states). */
typedef struct {
  int tone[3], vol[4], cnt[4], out[3];
  int noise, lfsr, latch, nout, acc;
} mz1500_psg_state_t;
int mz1500_psg_get_state(const mz1500_t *m, int chip, mz1500_psg_state_t *st);
/* Render one chip mono at exactly tps T states/sample, advancing its
 * state (mzplayer render() semantics; verification against vectors). */
int mz1500_psg_render_debug(mz1500_t *m, int chip, int16_t *out, int n, int tps);
/* PSG write log since create/reset: mask 1=F2h 2=F3h 3=E9h. */
int mz1500_psg_write_count(const mz1500_t *m);
int mz1500_psg_write_get(const mz1500_t *m, int i,
                         int64_t *t, int *mask, int *value);

#ifdef __cplusplus
}
#endif
#endif
