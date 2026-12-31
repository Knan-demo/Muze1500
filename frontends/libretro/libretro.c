/* libretro.c -- libretro frontend for the MZ-1500 core (P3).
 *
 * MIT-clean: core translated from mzplayer (MIT, see ../../LICENSE.mzplayer);
 * this frontend is original.  libretro.h is the official header
 * (Copyright (C) 2010-2024 The RetroArch team, license in the file).
 * No code from mz800emu (GPLv3).
 *
 * Manual QD swap while running (hard requirement, DESIGN.md 4.7) is
 * exposed through the disk control interface: eject / replace / insert
 * never resets the machine, so two-stage loads work from
 * RetroArch's disk menu.  An .m3u playlist lists several QD/MZT images
 * as switchable disks.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#ifndef _WIN32
#include <dirent.h>
#endif
#include "libretro.h"
#include "../../include/mz1500.h"
#ifdef MZ1500_PSP_PERFLOG
#include <pspkernel.h>
/* PSP diagnostic (2026-12-19): per-section frame time averages
 * appended to mz1500_perf.log every 300 frames. Sections:
 * poll / run (Z80+machine) / render / video_cb (GE upload+
 * vsync wait inside RetroArch) / audio render / audio_batch
 * (may block pacing to audio) / gap (time between retro_run
 * calls: RA overhead and pacing waits).  Run/render split
 * added 2026-12-19 after the first log showed core+render
 * 9.3-17.7 ms and audio ~4.0 ms in gameplay.
 * Budget at 59.923 fps is 16688 us/frame. */
static uint32_t perf_now(void) { return sceKernelGetSystemTimeLow(); }
static uint32_t perf_acc[7], perf_max[7], perf_last_end;
static int perf_n;
static void perf_add(int idx, uint32_t dt) {
  perf_acc[idx] += dt;
  if (dt > perf_max[idx]) perf_max[idx] = dt;
}
static void perf_flush(void) {
  FILE *f = fopen("ms0:/PSP/GAME/Muze1500/mz1500_perf.log", "a");
  int i;
  if (!f) return;
  fprintf(f, "frames=%d avg_us poll=%u run=%u render=%u "
             "video_cb=%u audio=%u audio_cb=%u gap=%u | max run=%u "
             "render=%u video_cb=%u audio_cb=%u gap=%u\n",
          perf_n, (unsigned)(perf_acc[0] / perf_n),
          (unsigned)(perf_acc[1] / perf_n),
          (unsigned)(perf_acc[2] / perf_n),
          (unsigned)(perf_acc[3] / perf_n),
          (unsigned)(perf_acc[4] / perf_n),
          (unsigned)(perf_acc[5] / perf_n),
          (unsigned)(perf_acc[6] / perf_n),
          (unsigned)perf_max[1], (unsigned)perf_max[2],
          (unsigned)perf_max[3], (unsigned)perf_max[5],
          (unsigned)perf_max[6]);
  fclose(f);
  for (i = 0; i < 7; i++) perf_acc[i] = perf_max[i] = 0;
  perf_n = 0;
}
#define PERF_T0 uint32_t perf_t = perf_now()
#define PERF_MARK(idx) do { uint32_t perf_u = perf_now(); \
  perf_add(idx, perf_u - perf_t); perf_t = perf_u; } while (0)
#else
#define PERF_T0
#define PERF_MARK(idx)
#endif

#define MAX_IMAGES 16
#define FB_W MZ1500_FB_W
#define FB_H MZ1500_FB_H
/* PSP build: 48000 Hz, the PSP audio SRC / RetroArch output
 * rate, so RetroArch does not resample 44100 -> 48000 every
 * frame (a title BGM garble investigation, 2026-12-19).
 * Other frontends keep 44100. */
#ifdef MZ1500_PSP_RGB565
#define SAMPLE_RATE 48000
#else
#define SAMPLE_RATE 44100
#endif
#define FPS_NUM 59736 /* frame T; fps = CPU_HZ/59736 = 59.923... */

typedef struct {
  char path[512];
  char label[96];
  uint8_t *data;
  size_t len;
} image_t;

static mz1500_t *g_mz;
static retro_environment_t g_env;
static retro_video_refresh_t g_video;
static retro_audio_sample_t g_audio_sample;
static retro_audio_sample_batch_t g_audio_batch;
static retro_input_poll_t g_input_poll;
static retro_input_state_t g_input_state;
/* MZ1500_PSP_RGB565 (PSP build only): RGB565 framebuffer halves
 * conversion writes and the GE texture upload vs XRGB8888, which
 * matters on the PSP-1000 (a title slow/choppy, 2026-12-19).
 * Other frontends keep XRGB8888. */
#ifdef MZ1500_PSP_RGB565
typedef uint16_t fb_pixel_t;
#define FB_PIXEL_FORMAT RETRO_PIXEL_FORMAT_RGB565
#define FB_COL(r, g, b) ((fb_pixel_t)(((r) >> 3) << 11 | \
                                      ((g) >> 2) << 5 | ((b) >> 3)))
#else
typedef uint32_t fb_pixel_t;
#define FB_PIXEL_FORMAT RETRO_PIXEL_FORMAT_XRGB8888
#define FB_COL(r, g, b) ((fb_pixel_t)(0xFF000000u | ((r) << 16) | \
                                      ((g) << 8) | (b)))
#endif
static fb_pixel_t g_fb[FB_W * FB_H];
static image_t g_images[MAX_IMAGES];
static unsigned g_num_images;
static unsigned g_image_index;
static bool g_ejected = true;
static uint32_t g_audio_acc;
static unsigned g_frame_count; /* mz1500_frameskip parity */
static char g_system_dir[512];
/* Diagnostic trail for the current .m3u load (m3u path, entries,
 * every path tried).  Written to mz1500_last_error.txt on failure:
 * the OSD alone disappears before it can be photographed on the
 * RG40XX H (a title m3u, 2026-12-18). */
static char g_load_diag[16384];
static size_t g_load_diag_len;
static char g_load_diag_m3u_dir[512];

/* MZ 8 colours (BGR bits: colour = B + 2R + 4G). */
static const fb_pixel_t g_palette[8] = {
  FB_COL(0, 0, 0),       FB_COL(0, 0, 255),
  FB_COL(255, 0, 0),     FB_COL(255, 0, 255),
  FB_COL(0, 255, 0),     FB_COL(0, 255, 255),
  FB_COL(255, 255, 0),   FB_COL(255, 255, 255)
};

/* ---- small helpers ------------------------------------------------- */
static const char *ext_of(const char *path) {
  const char *dot = path ? strrchr(path, '.') : NULL;
  return dot ? dot + 1 : "";
}
static int ext_is(const char *path, const char *ext) {
  const char *e = ext_of(path);
  while (*e && *ext) {
    if (tolower((unsigned char)*e) != tolower((unsigned char)*ext)) return 0;
    e++; ext++;
  }
  return *e == *ext;
}
static uint8_t *read_file(const char *path, size_t *len) {
  FILE *f = fopen(path, "rb");
  long n; uint8_t *b;
  if (!f) return NULL;
  fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
  if (n <= 0) { fclose(f); return NULL; }
  b = (uint8_t *)malloc((size_t)n);
  if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) {
    free(b); fclose(f); return NULL;
  }
  fclose(f); *len = (size_t)n; return b;
}
static void label_from_path(image_t *im) {
  const char *base = strrchr(im->path, '/');
  const char *bs = strrchr(im->path, '\\');
  if (bs && (!base || bs > base)) base = bs;
  snprintf(im->label, sizeof(im->label), "%.95s", base ? base + 1 : im->path);
  if (!im->label[0]) snprintf(im->label, sizeof(im->label), "disk");
}
static void free_images(void) {
  unsigned i;
  for (i = 0; i < g_num_images; i++) { free(g_images[i].data); g_images[i].data = NULL; }
  g_num_images = 0; g_image_index = 0; g_ejected = true;
}
static const char *get_option(const char *key, const char *fallback) {
  struct retro_variable var;
  var.key = key; var.value = NULL;
  if (g_env && g_env(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
    return var.value;
  return fallback;
}
static void diag_reset(void) {
  g_load_diag[0] = 0;
  g_load_diag_len = 0;
  g_load_diag_m3u_dir[0] = 0;
}
static void diag_appendf(const char *fmt, ...) {
  va_list ap;
  int n;
  if (g_load_diag_len >= sizeof(g_load_diag) - 1) return;
  va_start(ap, fmt);
  n = vsnprintf(g_load_diag + g_load_diag_len,
                sizeof(g_load_diag) - g_load_diag_len, fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if ((size_t)n >= sizeof(g_load_diag) - g_load_diag_len)
    g_load_diag_len = sizeof(g_load_diag) - 1;
  else
    g_load_diag_len += (size_t)n;
}
/* mz1500_pcg_wait: PCG-RAM wait threshold (see core pwait()).
 * 165 = default, 170 = reference absolute value, off = no wait
 * (escape hatch for titles whose drawing throughput drops, e.g.
 * a title).  Save per game via core options. */
static void apply_pcg_wait_option(void) {
  const char *v;
  if (!g_mz) return;
  v = get_option("mz1500_pcg_wait", "165");
  mz1500_set_pcg_wait(g_mz, !strcmp(v, "off") ? 0
                          : !strcmp(v, "170") ? 170 : 165);
}
static void apply_protect_option(void) {
  const char *v = get_option("mz1500_qd_write_protect", "on");
  mz1500_qd_set_protect(g_mz, strcmp(v, "off") != 0);
}
/* mz1500_ramfile: MZ-1R18 RAM FILE board, on by default so
 * MZ-5Z001 BASIC's RAM: device (a title's
 * INIT"RAM:$FFFF") works; off emulates a machine without the
 * board.  BASIC probes for it at startup, so apply before the
 * machine boots (load/reset) as well as live in retro_run. */
static void apply_ramfile_option(void) {
  const char *v;
  if (!g_mz) return;
  v = get_option("mz1500_ramfile", "on");
  mz1500_set_ramfile(g_mz, strcmp(v, "off") != 0);
}
/* Insert image i into the QD drive (no reset). */
static bool insert_image(unsigned i) {
  image_t *im;
  int rc;
  if (!g_mz || i >= g_num_images || !g_images[i].data) return false;
  im = &g_images[i];
  if (ext_is(im->path, "mzt") || ext_is(im->path, "mzf") ||
      ext_is(im->path, "q20"))
    rc = mz1500_load_mzt_as_qd(g_mz, im->data, im->len);
  else
    rc = mz1500_load_qd(g_mz, im->data, im->len); /* qdf / bare / auto */
  if (rc != MZ1500_OK) return false;
  apply_protect_option();
  g_image_index = i; g_ejected = false;
  return true;
}
static void osd_message(const char *msg) {
  struct retro_message m;
  if (!g_env) return;
  m.msg = msg; m.frames = 240;
  g_env(RETRO_ENVIRONMENT_SET_MESSAGE, &m);
}
/* Content QD is inserted before the monitor boots, so it auto-boots
 * (solid blue while loading / at a stage key-wait, no menu prompt;
 * verified 2026-12-18: inserting after the menu and pressing Q does
 * not boot with the bundled monitor).  Tell the user via OSD so the
 * blue screen does not look stuck, especially for two-stage .m3u. */
static bool boot_insert(unsigned i, int playlist) {
  if (!insert_image(i)) return false;
  osd_message(playlist && g_num_images > 1
    ? "MZ-1500: QD booting (blue screen). When the title asks "
      "for the next disk, swap it in the disk menu"
    : "MZ-1500: QD booting (blue screen)");
  return true;
}
static bool add_image(const char *path, const uint8_t *data, size_t len) {
  image_t *im;
  if (g_num_images >= MAX_IMAGES) return false;
  im = &g_images[g_num_images];
  memset(im, 0, sizeof(*im));
  snprintf(im->path, sizeof(im->path), "%s", path ? path : "");
  if (data && len) {
    im->data = (uint8_t *)malloc(len);
    if (!im->data) return false;
    memcpy(im->data, data, len); im->len = len;
  } else if (path) {
    im->data = read_file(path, &im->len);
    if (!im->data) return false;
  } else return false;
  label_from_path(im);
  g_num_images++;
  return true;
}
/* Playlist entry whose case differs from the real file name
 * (e.g. entry "...Side_A.MZT" vs file "...Side_A.mzt", or the
 * reverse after copying through a case-insensitive filesystem):
 * scan the directory for a case-insensitive basename match.
 * Needed because a failed entry otherwise aborts the whole .m3u
 * load with no visible reason (a title, 2026-12-18). */
static int ci_equal(const char *a, const char *b) {
  while (*a && *b) {
    if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    a++; b++;
  }
  return *a == *b;
}
/* Dummy content that starts the bundled 1500 BASIC directly.
 * On the PSP single-core build the main menu has no reachable
 * Start Core / contentless entry after Close Content (the dummy
 * core clears load_no_content, and the contentless tab needs
 * HAVE_DYNAMIC), so BASIC must be loadable as ordinary content:
 * any file named BASIC.mzt (case-insensitive) boots BASIC,
 * whatever its bytes and whatever mz1500_no_content says. */
static int is_basic_dummy(const char *path) {
  const char *base;
  if (!path) return 0;
  base = strrchr(path, '/');
  base = base ? base + 1 : path;
  if (strrchr(base, '\\')) base = strrchr(base, '\\') + 1;
  return ci_equal(base, "BASIC.mzt");
}
static bool add_image_ci(const char *path) {
#ifndef _WIN32
  char dir[512], full[1024];
  const char *slash = strrchr(path, '/');
  const char *base = slash ? slash + 1 : path;
  DIR *d;
  struct dirent *e;
  if (slash) snprintf(dir, sizeof(dir), "%.*s", (int)(slash - path), path);
  else snprintf(dir, sizeof(dir), ".");
  d = opendir(dir[0] ? dir : "/");
  if (!d) return false;
  while ((e = readdir(d)) != NULL) {
    if (ci_equal(e->d_name, base)) {
      snprintf(full, sizeof(full), "%s/%s", dir, e->d_name);
      closedir(d);
      return add_image(full, NULL, 0);
    }
  }
  closedir(d);
#else
  (void)path;
#endif
  return false;
}
/* Write the load-error report to mz1500_last_error.txt so it can
 * be retrieved from the SD card after the OSD is gone.  Directory
 * order: content directory, system directory, then (last resort)
 * the .m3u file's own directory. */
static bool write_last_error_file(const char *report, char *out,
                                  size_t out_size) {
  const char *content_dir = NULL;
  const char *system_dir = NULL;
  const char *candidates[3];
  int i, j;
  if (g_env) {
    g_env(RETRO_ENVIRONMENT_GET_CONTENT_DIRECTORY, &content_dir);
    if (!g_system_dir[0])
      g_env(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_dir);
  }
  if (g_system_dir[0]) system_dir = g_system_dir;
  candidates[0] = content_dir;
  candidates[1] = system_dir;
  candidates[2] = g_load_diag_m3u_dir[0] ? g_load_diag_m3u_dir : NULL;
  for (i = 0; i < 3; i++) {
    const char *dir = candidates[i];
    size_t dl;
    FILE *f;
    if (!dir || !dir[0]) continue;
    for (j = 0; j < i; j++)
      if (candidates[j] && !strcmp(candidates[j], dir)) break;
    if (j < i) continue; /* duplicate */
    dl = strlen(dir);
    snprintf(out, out_size, "%s%smz1500_last_error.txt", dir,
             (dl && dir[dl - 1] != '/' && dir[dl - 1] != '\\')
               ? "/" : "");
    f = fopen(out, "wb");
    if (!f) continue;
    fputs(report, f);
    if (fclose(f) == 0) return true;
  }
  out[0] = 0;
  return false;
}
/* Load errors stay on screen for 10 s (SET_MESSAGE_EXT) and are
 * also saved to mz1500_last_error.txt: a normal 240-frame OSD
 * disappears before it can be read/photographed on device.
 * Normal OSD messages (osd_message) are unchanged. */
static void load_fail_message(const char *what) {
  char msg[512];
  char report[sizeof(g_load_diag) + 1024];
  char err_path[1024];
  struct retro_log_callback log_cb;
  struct retro_message_ext ext;
  memset(&log_cb, 0, sizeof(log_cb));
  snprintf(report, sizeof(report),
           "MZ-1500 load error\ncannot load: %s\n\n%s",
           what ? what : "(unknown)",
           g_load_diag[0] ? g_load_diag : "(no diagnostic trail)\n");
  write_last_error_file(report, err_path, sizeof(err_path));
  snprintf(msg, sizeof(msg),
           "MZ-1500: cannot load %.200s\n"
           "Details saved to mz1500_last_error.txt",
           what ? what : "(unknown)");
  memset(&ext, 0, sizeof(ext));
  ext.msg = msg;
  ext.duration = 10000; /* ms */
  ext.priority = 3;
  ext.level = RETRO_LOG_ERROR;
  ext.target = RETRO_MESSAGE_TARGET_OSD;
  ext.type = RETRO_MESSAGE_TYPE_NOTIFICATION;
  ext.progress = -1;
  if (!g_env || !g_env(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &ext)) {
    struct retro_message m;
    m.msg = msg;
    m.frames = 600; /* ~10 s at 60 fps */
    if (g_env) g_env(RETRO_ENVIRONMENT_SET_MESSAGE, &m);
  }
  if (g_env && g_env(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log_cb) &&
      log_cb.log)
    log_cb.log(RETRO_LOG_ERROR, "%s\n%s", msg, report);
}

/* Optional genuine ROMs from the system directory (user-supplied). */
static void try_load_user_rom(void) {
  char p1[640], p2[640];
  size_t n1 = 0, n2 = 0;
  uint8_t *mon = NULL, *cg = NULL;
  const char *dir = NULL;
  if (g_env && g_env(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir)
    snprintf(g_system_dir, sizeof(g_system_dir), "%s", dir);
  if (!g_system_dir[0]) return;
  snprintf(p1, sizeof(p1), "%s/mz1500_ipl_ext.rom", g_system_dir);
  snprintf(p2, sizeof(p2), "%s/mz1500_font.rom", g_system_dir);
  mon = read_file(p1, &n1);
  cg = read_file(p2, &n2);
  if ((mon && n1 == 10240) || (cg && n2 == 4096))
    mz1500_set_rom(g_mz, (mon && n1 == 10240) ? mon : NULL,
                   (cg && n2 == 4096) ? cg : NULL);
  free(mon); free(cg);
}

/* ---- disk control -------------------------------------------------- */
static bool disk_set_eject(bool eject) {
  if (!g_mz) return false;
  if (eject) { mz1500_qd_eject(g_mz); g_ejected = true; }
  else if (g_num_images) {
    if (!insert_image(g_image_index)) return false;
    osd_message("MZ-1500: QD inserted");
    return true;
  }
  else g_ejected = false;
  return true;
}
static bool disk_get_eject(void) { return g_ejected; }
static unsigned disk_get_index(void) { return g_image_index; }
static bool disk_set_index(unsigned i) {
  if (i >= g_num_images) return false;
  if (g_ejected) { g_image_index = i; return true; }
  return insert_image(i);
}
static unsigned disk_get_num(void) { return g_num_images; }
static bool disk_replace(unsigned i, const struct retro_game_info *info) {
  image_t *im;
  if (i >= MAX_IMAGES) return false;
  if (i >= g_num_images) { /* append slot */
    if (!info) return false;
    return add_image(info->path, (const uint8_t *)info->data, info->size);
  }
  im = &g_images[i];
  free(im->data); im->data = NULL; im->len = 0;
  if (!info) { /* remove */
    unsigned j;
    for (j = i + 1; j < g_num_images; j++) g_images[j - 1] = g_images[j];
    g_num_images--;
    if (g_image_index >= g_num_images && g_num_images)
      g_image_index = g_num_images - 1;
    return true;
  }
  snprintf(im->path, sizeof(im->path), "%s", info->path ? info->path : "");
  if (info->data && info->size) {
    im->data = (uint8_t *)malloc(info->size);
    if (!im->data) return false;
    memcpy(im->data, info->data, info->size); im->len = info->size;
  } else if (info->path) {
    im->data = read_file(info->path, &im->len);
    if (!im->data) return false;
  } else return false;
  label_from_path(im);
  if (!g_ejected && i == g_image_index) return insert_image(i);
  return true;
}
static bool disk_add(void) {
  if (g_num_images >= MAX_IMAGES) return false;
  memset(&g_images[g_num_images], 0, sizeof(image_t));
  snprintf(g_images[g_num_images].label,
           sizeof(g_images[g_num_images].label), "(empty)");
  g_num_images++;
  return true;
}
static bool disk_set_initial(unsigned i, const char *path) {
  (void)path;
  if (i < g_num_images) { g_image_index = i; return true; }
  return false;
}
static bool disk_get_path(unsigned i, char *buf, size_t len) {
  if (i >= g_num_images || !buf || !len) return false;
  snprintf(buf, len, "%s", g_images[i].path);
  return g_images[i].path[0] != 0;
}
static bool disk_get_label(unsigned i, char *buf, size_t len) {
  if (i >= g_num_images || !buf || !len) return false;
  snprintf(buf, len, "%s", g_images[i].label);
  return true;
}

/* ---- keyboard mapping (mzplayer keymap.js K700) -------------------- */
typedef struct { unsigned retrok; int row; int bit; } keymap_t;
static const keymap_t g_keymap[] = {
  {RETROK_RETURN,0,0},{RETROK_QUOTE,0,1},{RETROK_SEMICOLON,0,2},
  {RETROK_CAPSLOCK,0,4},{RETROK_EQUALS,0,5},{RETROK_LALT,0,6},
  {RETROK_RALT,0,6},
  {RETROK_BACKSLASH,1,3},{RETROK_RIGHTBRACKET,1,4},{RETROK_LEFTBRACKET,1,5},
  {RETROK_z,1,6},{RETROK_y,1,7},
  {RETROK_x,2,0},{RETROK_w,2,1},{RETROK_v,2,2},{RETROK_u,2,3},
  {RETROK_t,2,4},{RETROK_s,2,5},{RETROK_r,2,6},{RETROK_q,2,7},
  {RETROK_p,3,0},{RETROK_o,3,1},{RETROK_n,3,2},{RETROK_m,3,3},
  {RETROK_l,3,4},{RETROK_k,3,5},{RETROK_j,3,6},{RETROK_i,3,7},
  {RETROK_h,4,0},{RETROK_g,4,1},{RETROK_f,4,2},{RETROK_e,4,3},
  {RETROK_d,4,4},{RETROK_c,4,5},{RETROK_b,4,6},{RETROK_a,4,7},
  {RETROK_8,5,0},{RETROK_7,5,1},{RETROK_6,5,2},{RETROK_5,5,3},
  {RETROK_4,5,4},{RETROK_3,5,5},{RETROK_2,5,6},{RETROK_1,5,7},
  {RETROK_PERIOD,6,0},{RETROK_COMMA,6,1},{RETROK_9,6,2},{RETROK_0,6,3},
  {RETROK_SPACE,6,4},{RETROK_MINUS,6,5},
  {RETROK_SLASH,7,0},{RETROK_LEFT,7,2},{RETROK_RIGHT,7,3},
  {RETROK_DOWN,7,4},{RETROK_UP,7,5},{RETROK_BACKSPACE,7,6},
  {RETROK_DELETE,7,6},{RETROK_INSERT,7,7},
  {RETROK_LSHIFT,8,0},{RETROK_RSHIFT,8,0},{RETROK_LCTRL,8,6},
  {RETROK_RCTRL,8,6},{RETROK_ESCAPE,8,7},
  {RETROK_F1,9,7},{RETROK_F2,9,6},{RETROK_F3,9,5},{RETROK_F4,9,4},
  {RETROK_F5,9,3}
};
#define KEYMAP_N (sizeof(g_keymap) / sizeof(g_keymap[0]))

/* ---- virtual keyboard ---------------------------------------------- */
/* Final layout 2026-12-19 (table spec, exactly):
 * Page 1:        Q-P / A-L (blank) / Z-M (blank x3) /
 *                F1-F5 (blank) L R U D arrows /
 *                SFT CTRL GRPH EISU KANA SPC INST DEL BRK CR
 * Page 2:        1-0 / - + * (blank x4) @ ( = /
 *                , . / ? (blank x3) ; : ) / same bottom two rows
 * Bottom two rows identical on all faces; cursor keys and SPC
 * positions invariant.  X button (PSP triangle) toggles page;
 * L/R docks top/bottom.  SFT latch switches labels to SHIFT
 * characters: letters lowercase, F1-F5 -> F6-F10 (SHIFT+F1..F5,
 * same row9 bits with latched SHIFT asserted), 1-0 ->
 * ! " # $ % & ' [ ] pi, - -> yen, + -> pound, * -> \,
 * @ unchanged, ( -> up, = unchanged, , -> <, . -> >,
 * / -> left, ? -> right, ; : unchanged, ) -> down,
 * INST -> CLR, DEL -> HOME.  Pressing sends the physical
 * matrix position; latched SHIFT (asserted continuously while
 * VK open) does the rest.  SFT/CTRL latch; KANA and GRPH are
 * momentary press keys, no lock (2026-12-19).
 * EISU row0 bit4, CTRL row8 bit6 (latch), KANA row0 bit7,
 * GRPH row0 bit6, INST row7 bit7.
 * Custom glyph codes in labels: \001 left \002 right \003 up
 * \004 down \005 pound \006 yen \007 pi (mini-font bitmaps). */
#define VK_ROWS 5
#define VK2_ROWS 5
#define VK_LEFT  "\001"
#define VK_RIGHT "\002"
#define VK_UP    "\003"
#define VK_DOWN  "\004"
#define VK_POUND "\005"
#define VK_YEN   "\006"
#define VK_PI    "\007"
static const char *g_vk_rows[VK_ROWS][10] = {
  {"Q","W","E","R","T","Y","U","I","O","P"},
  {"A","S","D","F","G","H","J","K","L",""},
  {"Z","X","C","V","B","N","M","","",""},
  {"F1","F2","F3","F4","F5","",VK_LEFT,VK_RIGHT,VK_UP,VK_DOWN},
  {"SFT","CTRL","GRPH","EISU","KANA","SPC","INST","DEL","BRK","CR"}
};
static const char *g_vk_rows_shift[VK_ROWS][10] = {
  {"q","w","e","r","t","y","u","i","o","p"},
  {"a","s","d","f","g","h","j","k","l",""},
  {"z","x","c","v","b","n","m","","",""},
  {"F6","F7","F8","F9","F10","",VK_LEFT,VK_RIGHT,VK_UP,VK_DOWN},
  {"SFT","CTRL","GRPH","EISU","KANA","SPC","CLR","HOME","BRK","CR"}
};
static const char *g_vk_rows2[VK2_ROWS][10] = {
  {"1","2","3","4","5","6","7","8","9","0"},
  {"-","+","*","","","","","@","(", "="},
  {",",".","/","?","","","",";",":",")"},
  {"F1","F2","F3","F4","F5","",VK_LEFT,VK_RIGHT,VK_UP,VK_DOWN},
  {"SFT","CTRL","GRPH","EISU","KANA","SPC","INST","DEL","BRK","CR"}
};
static const char *g_vk_rows2_shift[VK2_ROWS][10] = {
  {"!","\"","#","$","%","&","'","[","]",VK_PI},
  {VK_YEN,VK_POUND,"\\","","","","","@",VK_UP,"="},
  {"<",">",VK_LEFT,VK_RIGHT,"","","",";",":",VK_DOWN},
  {"F6","F7","F8","F9","F10","",VK_LEFT,VK_RIGHT,VK_UP,VK_DOWN},
  {"SFT","CTRL","GRPH","EISU","KANA","SPC","CLR","HOME","BRK","CR"}
};
static int g_vk_on, g_vk_x, g_vk_y, g_vk_shift;
static int g_vk_page; /* 0 = page 1, 1 = page 2 */
static int g_vk_ctrl; /* latched modifier, like SFT (KANA/GRPH momentary) */
static int vk_row_count(void) { return g_vk_page ? VK2_ROWS : VK_ROWS; }
static const char *vk_key(int x, int y) {
  return g_vk_page ? g_vk_rows2[y][x] : g_vk_rows[y][x];
}
static const char *vk_label(int x, int y) {
  if (!g_vk_shift) return vk_key(x, y);
  return g_vk_page ? g_vk_rows2_shift[y][x] : g_vk_rows_shift[y][x];
}
static int vk_row_blank(int y) {
  int x;
  for (x = 0; x < 10; x++) if (vk_key(x, y)[0]) return 0;
  return 1;
}
static int vk_cell_blank(int x, int y) { return !vk_key(x, y)[0]; }
/* VK dock position: 0 = bottom (default), 1 = top.  L/R while the
 * VK is open toggles it (Ropoco's message window sits at the
 * bottom, 2026-12-19).  L/R are otherwise unused while VK is up
 * (joy is zeroed), so this cannot conflict with am7j RUN/SELECT. */
static int g_vk_top;
static unsigned g_prev_pad;

/* 3x5 mini font, rows of 3 bits.  Only glyphs the VK labels need. */
typedef struct { char c; uint8_t r[5]; } glyph_t;
static const glyph_t g_font[] = {
  {'0',{7,5,5,5,7}},{'1',{2,6,2,2,7}},{'2',{7,1,7,4,7}},
  {'3',{7,1,3,1,7}},{'4',{5,5,7,1,1}},{'5',{7,4,7,1,7}},
  {'6',{7,4,7,5,7}},{'7',{7,1,2,2,2}},{'8',{7,5,7,5,7}},
  {'9',{7,5,7,1,7}},
  {'A',{2,5,7,5,5}},{'B',{6,5,6,5,6}},{'C',{3,4,4,4,3}},
  {'D',{6,5,5,5,6}},{'E',{7,4,6,4,7}},{'F',{7,4,6,4,4}},
  {'G',{3,4,5,5,3}},{'H',{5,5,7,5,5}},{'I',{7,2,2,2,7}},
  {'J',{1,1,1,5,2}},{'K',{5,5,6,5,5}},{'L',{4,4,4,4,7}},
  {'M',{5,7,7,5,5}},{'N',{5,7,7,7,5}},{'O',{2,5,5,5,2}},
  {'P',{6,5,6,4,4}},{'Q',{2,5,5,6,3}},{'R',{6,5,6,5,5}},
  {'S',{3,4,2,1,6}},{'T',{7,2,2,2,2}},{'U',{5,5,5,5,7}},
  {'V',{5,5,5,5,2}},{'W',{5,5,7,7,5}},{'X',{5,5,2,5,5}},
  {'Y',{5,5,2,2,2}},{'Z',{7,1,2,4,7}},
  {';',{0,2,0,2,4}},{',',{0,0,0,2,4}},{'.',{0,0,0,0,2}},
  {'/',{1,1,2,4,4}},{'-',{0,0,7,0,0}},{'=',{0,7,0,7,0}},
  {'[',{3,2,2,2,3}},{']',{6,2,2,2,6}},
  {'\\',{4,4,2,1,1}},{'\'',{2,2,4,0,0}},
  {'<',{1,2,4,2,1}},{'>',{4,2,1,2,4}},
  {'+',{0,2,7,2,0}},{'*',{5,2,7,2,5}},{'?',{7,1,3,0,2}},
  {'^',{2,5,0,0,0}},{'v',{0,0,5,5,2}},
  {'!',{2,2,2,0,2}},{'"',{5,5,0,0,0}},{'#',{5,7,5,7,5}},
  {'$',{3,6,2,3,6}},{'%',{5,1,2,4,5}},{'&',{2,5,2,5,3}},
  {'(',{1,2,2,2,1}},{')',{4,2,2,2,4}},{'@',{3,5,5,4,3}},
  {':',{0,2,0,2,0}},{'_',{0,0,0,0,7}},
  {'a',{0,3,5,5,3}},{'b',{4,4,6,5,6}},{'c',{0,3,4,4,3}},
  {'d',{1,1,3,5,3}},{'e',{0,2,7,4,3}},{'f',{3,2,7,2,2}},
  {'g',{0,3,5,3,6}},{'h',{4,4,6,5,5}},{'i',{2,0,6,2,7}},
  {'j',{1,0,1,1,6}},{'k',{4,4,5,6,5}},{'l',{6,2,2,2,7}},
  {'m',{0,6,7,5,5}},{'n',{0,6,5,5,5}},{'o',{0,2,5,5,2}},
  {'p',{0,6,5,6,4}},{'q',{0,3,5,3,1}},{'r',{0,6,5,4,4}},
  {'s',{0,3,4,1,6}},{'t',{2,2,7,2,3}},{'u',{0,5,5,5,3}},
  {'w',{0,5,5,7,5}},{'x',{0,5,2,5,5}},{'y',{0,5,5,3,6}},
  {'z',{0,7,1,2,7}},
  /* custom glyphs: arrows, pound, yen, pi (VK labels).
   * Arrows are exact mirror pairs: right = mirror(left),
   * down = vertical flip(up). */
  {1,{2,4,7,4,2}},{2,{2,1,7,1,2}},{3,{2,7,2,2,2}},
  {4,{2,2,2,7,2}},{5,{3,2,6,2,7}},{6,{5,5,2,7,2}},
  {7,{7,5,5,5,5}}
};
static void draw_glyph(int x, int y, char c, fb_pixel_t col, int scale) {
  size_t i; int r, b, sx, sy;
  for (i = 0; i < sizeof(g_font) / sizeof(g_font[0]); i++)
    if (g_font[i].c == c) break;
  if (i >= sizeof(g_font) / sizeof(g_font[0])) return;
  for (r = 0; r < 5; r++)
    for (b = 0; b < 3; b++)
      if (g_font[i].r[r] & (4 >> b))
        for (sy = 0; sy < scale; sy++)
          for (sx = 0; sx < scale; sx++) {
            int px = x + b * scale + sx, py = y + r * scale + sy;
            if (px >= 0 && px < FB_W && py >= 0 && py < FB_H)
              g_fb[py * FB_W + px] = col;
          }
}
/* label -> MZ matrix; returns 1 if mapped.  *shift = 1 when the
 * symbol needs SHIFT held with it (auto-shift symbols, page 2).
 * Page-1 < > are cursor keys, page-2 < > are shifted symbols. */
static int char_matrix(const char *label, int *row, int *bit, int *shift) {
  static const struct { const char *s; int row, bit, shift; } tab[] = {
    {"SPC",6,4,0},{"CR",0,0,0},{"DEL",7,6,0},{"BRK",8,7,0},
    {"EISU",0,4,0},{"KANA",0,7,0},{"GRPH",0,6,0},{"INST",7,7,0},
    {"F1",9,7,0},{"F2",9,6,0},{"F3",9,5,0},{"F4",9,4,0},{"F5",9,3,0},
    {"\003",7,5,0},{"\004",7,4,0},{"\001",7,2,0},{"\002",7,3,0},
    {";",0,2,0},{":",0,1,0},{"=",0,5,0},{"@",1,5,0},
    {"(",1,4,0},{")",1,3,0},
    {"-",6,5,0},{"+",6,6,0},{"*",6,7,0},
    {"/",7,0,0},{"?",7,1,0},{".",6,0,0},{",",6,1,0}
  };
  size_t i;
  *shift = 0;
  for (i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
    if (!strcmp(label, tab[i].s)) {
      *row = tab[i].row; *bit = tab[i].bit; *shift = tab[i].shift;
      return 1;
    }
  if (label[0] && !label[1]) {
    char c = label[0];
    for (i = 0; i < KEYMAP_N; i++) {
      unsigned k = g_keymap[i].retrok;
      if ((c >= 'A' && c <= 'Z' && k == (unsigned)(RETROK_a + (c - 'A'))) ||
          (c >= '0' && c <= '9' && k == (unsigned)(RETROK_0 + (c - '0')))) {
        *row = g_keymap[i].row; *bit = g_keymap[i].bit; return 1;
      }
    }
  }
  return 0;
}
static void draw_vk(void) {
  int cx, cy, x, y;
  const int cell_w = FB_W / 10, cell_h = 14;
  const int rows = vk_row_count();
  const int top = g_vk_top ? 0 : FB_H - rows * cell_h;
  for (y = top; y < top + rows * cell_h; y++)
    for (x = 0; x < FB_W; x++) g_fb[y * FB_W + x] = FB_COL(0x10, 0x10, 0x18);
  for (cy = 0; cy < rows; cy++)
    for (cx = 0; cx < 10; cx++) {
      const char *label = vk_label(cx, cy);
      int sel = (cx == g_vk_x && cy == g_vk_y);
      int ox = cx * cell_w, oy = top + cy * cell_h;
      int latched = (g_vk_shift && !strcmp(label, "SFT")) ||
                    (g_vk_ctrl && !strcmp(label, "CTRL"));
      /* Cursor-movement keys (F row, cols 7-10) are always inverted
       * (black arrow on white) so they cannot be confused with the
       * symbol arrows on the page-2 SHIFT face, which keep the
       * normal light-on-dark rendering.  The selection indication is
       * different: dark-blue ground + yellow text; on a cursor key
       * it becomes a thick yellow frame so the inversion stays. */
      int cursor_key = (cy == 3 && cx >= 6);
      fb_pixel_t col = cursor_key ? FB_COL(0, 0, 0)
                       : sel ? FB_COL(255, 255, 0)
                             : FB_COL(0xC0, 0xC0, 0xC0);
      size_t li, llen = strlen(label);
      if (cursor_key || sel)
        for (y = oy; y < oy + cell_h; y++)
          for (x = ox; x < ox + cell_w; x++)
            g_fb[y * FB_W + x] = cursor_key ? FB_COL(255, 255, 255)
                                            : FB_COL(0x20, 0x20, 0x80);
      /* cell frame so 4-char labels (EISU/CTRL/...) read apart */
      for (x = ox; x < ox + cell_w; x++) {
        g_fb[oy * FB_W + x] = FB_COL(0x30, 0x30, 0x40);
        g_fb[(oy + cell_h - 1) * FB_W + x] = FB_COL(0x30, 0x30, 0x40);
      }
      for (y = oy; y < oy + cell_h; y++) {
        g_fb[y * FB_W + ox] = FB_COL(0x30, 0x30, 0x40);
        g_fb[y * FB_W + ox + cell_w - 1] = FB_COL(0x30, 0x30, 0x40);
      }
      if (sel && cursor_key) {
        /* thick yellow frame = selection, inversion preserved */
        int t;
        for (t = 0; t < 2; t++) {
          for (x = ox + t; x < ox + cell_w - t; x++) {
            g_fb[(oy + t) * FB_W + x] = FB_COL(255, 255, 0);
            g_fb[(oy + cell_h - 1 - t) * FB_W + x] = FB_COL(255, 255, 0);
          }
          for (y = oy + t; y < oy + cell_h - t; y++) {
            g_fb[y * FB_W + ox + t] = FB_COL(255, 255, 0);
            g_fb[y * FB_W + ox + cell_w - 1 - t] = FB_COL(255, 255, 0);
          }
        }
      }
      if (latched)
        col = FB_COL(0, 255, 0);
      { int step = llen >= 4 ? 7 : 8;
        int tw = llen ? (int)(llen - 1) * step + 6 : 0;
        for (li = 0; li < llen; li++)
          draw_glyph(ox + (cell_w - tw) / 2 + (int)li * step,
                     oy + 2, label[li], col, 2); }
    }
}

/* ---- input ---------------------------------------------------------- */
static int16_t pad_state(unsigned id) {
  return g_input_state ? g_input_state(0, RETRO_DEVICE_JOYPAD, 0, id) : 0;
}

/* ---- per-button key assignment (mz1500_btn_a/b/x/y/start/l/r) -------
 * Value "auto" (default) = layout-dependent default; "none" = inert;
 * otherwise the named MZ key.  Row/bit verified against g_keymap. */
static const struct { const char *name; int row, bit, shift; } g_btn_keys[] = {
  {"space",6,4,0},{"return",0,0,0},{"shift",8,0,0},{"esc",8,7,0},
  {"left",7,2,0},{"right",7,3,0},{"up",7,5,0},{"down",7,4,0},
  {"a",4,7,0},{"b",4,6,0},{"c",4,5,0},{"d",4,4,0},{"e",4,3,0},{"f",4,2,0},
  {"g",4,1,0},{"h",4,0,0},{"i",3,7,0},{"j",3,6,0},{"k",3,5,0},{"l",3,4,0},
  {"m",3,3,0},{"n",3,2,0},{"o",3,1,0},{"p",3,0,0},{"q",2,7,0},{"r",2,6,0},
  {"s",2,5,0},{"t",2,4,0},{"u",2,3,0},{"v",2,2,0},{"w",2,1,0},{"x",2,0,0},
  {"y",1,7,0},{"z",1,6,0},
  {"1",5,7,0},{"2",5,6,0},{"3",5,5,0},{"4",5,4,0},{"5",5,3,0},{"6",5,2,0},
  {"7",5,1,0},{"8",5,0,0},{"9",6,2,0},{"0",6,3,0},
  /* punctuation, row/bit from g_keymap (RETROK_PERIOD etc.) */
  {"period",6,0,0},{"comma",6,1,0},{"minus",6,5,0},{"slash",7,0,0},
  {"semicolon",0,2,0},{"quote",5,6,1},{"equals",0,5,0},
  {"lbracket",5,0,1},{"rbracket",6,2,1},{"backslash",6,7,1},
  /* appended 2026-12-19; "esc" above stays for saved options */
  {"break",8,7,0},{"ctrl",8,6,0},{"eisu",0,4,0},{"kana",0,7,0},{"graph",0,6,0},
  {"colon",0,1,0},{"at",1,5,0},{"lparen",1,4,0},{"rparen",1,3,0},
  {"plus",6,6,0},{"asterisk",6,7,0},{"question",7,1,0},
  /* physical keys added 2026-12-20.  F6-F10 are SHIFT+F1..F5,
   * not physical keys, so they are not offered as candidates;
   * their table entries stay readable for saved options.
   * Legacy esc/quote/lbracket/rbracket/backslash entries above stay
   * readable for old saved options but are no longer offered. */
  {"inst",7,7,0},{"del",7,6,0},
  {"f1",9,7,0},{"f2",9,6,0},{"f3",9,5,0},{"f4",9,4,0},{"f5",9,3,0},
  {"f6",9,7,1},{"f7",9,6,1},{"f8",9,5,1},{"f9",9,4,1},{"f10",9,3,1}
};
/* Physical keys only; internal values stay ASCII for config files,
 * display labels (core options v2) use MZ-1500 keyboard notation,
 * ASCII only: RGUI on PSP renders non-ASCII labels blank. */
#define BTN_KEY_VALUES \
  "auto|none|space|return|shift|break|ctrl|eisu|kana|graph|inst|del|" \
  "f1|f2|f3|f4|f5|left|right|up|down|" \
  "a|b|c|d|e|f|g|h|i|j|k|l|m|n|o|p|q|r|s|t|u|v|w|x|y|z|" \
  "1|2|3|4|5|6|7|8|9|0|" \
  "minus|plus|asterisk|at|lparen|equals|semicolon|colon|rparen|" \
  "comma|period|slash|question"
#define BTN_KEY_VALUES_V2 \
  {{"auto","auto"},{"none","none"},{"space","SPACE"},{"return","CR"}, \
   {"shift","SHIFT"},{"break","BREAK"},{"ctrl","CTRL"}, \
   {"eisu","EISU"},{"kana","KANA"}, \
   {"graph","GRAPH"},{"inst","INST"},{"del","DEL"}, \
   {"f1","F1"},{"f2","F2"},{"f3","F3"},{"f4","F4"},{"f5","F5"}, \
   {"left","LEFT"},{"right","RIGHT"}, \
   {"up","UP"},{"down","DOWN"}, \
   {"a","A"},{"b","B"},{"c","C"},{"d","D"},{"e","E"},{"f","F"},{"g","G"}, \
   {"h","H"},{"i","I"},{"j","J"},{"k","K"},{"l","L"},{"m","M"},{"n","N"}, \
   {"o","O"},{"p","P"},{"q","Q"},{"r","R"},{"s","S"},{"t","T"},{"u","U"}, \
   {"v","V"},{"w","W"},{"x","X"},{"y","Y"},{"z","Z"}, \
   {"1","1"},{"2","2"},{"3","3"},{"4","4"},{"5","5"}, \
   {"6","6"},{"7","7"},{"8","8"},{"9","9"},{"0","0"}, \
   {"minus","-"},{"plus","+"},{"asterisk","*"},{"at","@"}, \
   {"lparen","("},{"equals","="},{"semicolon",";"},{"colon",":"}, \
   {"rparen",")"},{"comma",","},{"period","."},{"slash","/"}, \
   {"question","?"},{NULL,NULL}}
static void btn_press(uint8_t *rows, const char *opt, const char *auto_key) {
  const char *v = get_option(opt, "auto");
  size_t i;
  if (!strcmp(v, "auto")) v = auto_key;
  if (!strcmp(v, "none")) return;
  for (i = 0; i < sizeof(g_btn_keys) / sizeof(g_btn_keys[0]); i++)
    if (!strcmp(v, g_btn_keys[i].name)) {
      { /* shifted btn keys: SHIFT alone for first 3 frames, as VK */
        static const char *last; static int cnt;
        if (v != last) { last = v; cnt = 0; }
        if (g_btn_keys[i].shift) rows[8] |= 1;
        if (!g_btn_keys[i].shift || cnt >= 3)
          rows[g_btn_keys[i].row] |= (uint8_t)(1 << g_btn_keys[i].bit);
        cnt++;
      }
      return;
    }
}

static int btn_is_auto(const char *opt) {
  return !strcmp(get_option(opt, "auto"), "auto");
}
static int btn_unassigned(const char *opt) {
  const char *v = get_option(opt, "none");
  return !strcmp(v, "none") || !strcmp(v, "auto");
}
static void poll_input(void) {
  uint8_t rows[10];
  unsigned i, pad = 0;
  static const unsigned pad_ids[16] = {
    RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_Y,
    RETRO_DEVICE_ID_JOYPAD_SELECT, RETRO_DEVICE_ID_JOYPAD_START,
    RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN,
    RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT,
    RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_X,
    RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R,
    RETRO_DEVICE_ID_JOYPAD_L2, RETRO_DEVICE_ID_JOYPAD_R2,
    RETRO_DEVICE_ID_JOYPAD_L3, RETRO_DEVICE_ID_JOYPAD_R3
  };
  memset(rows, 0, sizeof(rows));
  if (g_input_poll) g_input_poll();
  for (i = 0; i < 16; i++) if (pad_state(pad_ids[i])) pad |= 1u << i;
  /* keyboard device */
  if (g_input_state)
    for (i = 0; i < KEYMAP_N; i++)
      if (g_input_state(0, RETRO_DEVICE_KEYBOARD, 0, g_keymap[i].retrok))
        rows[g_keymap[i].row] |= (uint8_t)(1 << g_keymap[i].bit);
  /* SELECT toggles virtual keyboard (edge) */
  if ((pad & (1u << 2)) && !(g_prev_pad & (1u << 2))) {
    g_vk_on = !g_vk_on;
    /* Overlay writes into g_fb; dirty-cell render must repaint
     * underneath it when it goes away (and vice versa). */
    if (g_mz) mz1500_render_invalidate(g_mz);
  }
  if (g_vk_on) {
    unsigned edge = pad & ~g_prev_pad;
    /* L (bit10) or R (bit11): dock VK at top/bottom.  Invalidate
     * so the dirty-cell render repaints where the VK was. */
    if (((edge & (1u << 10)) && btn_unassigned("mz1500_btn_l")) ||
        ((edge & (1u << 11)) && btn_unassigned("mz1500_btn_r"))) {
      g_vk_top = !g_vk_top;
      if (g_mz) mz1500_render_invalidate(g_mz);
    }
    if ((pad & (1u << 10)) && !btn_unassigned("mz1500_btn_l"))
      btn_press(rows, "mz1500_btn_l", "none");
    if ((pad & (1u << 11)) && !btn_unassigned("mz1500_btn_r"))
      btn_press(rows, "mz1500_btn_r", "none");
    if (pad & (1u << 3)) btn_press(rows, "mz1500_btn_start", "s");
    /* X (bit9; PSP triangle) toggles page 1 / page 2.  X is
     * otherwise unused while the VK is open.  Invalidate like
     * the top/bottom toggle: the labels change, so the covered
     * rows must be repainted. */
    if (edge & (1u << 9)) {
      g_vk_page = !g_vk_page;
      if (g_vk_y >= vk_row_count()) g_vk_y = vk_row_count() - 1;
      while (vk_row_blank(g_vk_y) || vk_cell_blank(g_vk_x, g_vk_y))
        g_vk_y = (g_vk_y + 1) % vk_row_count();
      if (g_mz) mz1500_render_invalidate(g_mz);
    }
    { /* dpad navigation with auto-repeat: move on press, then
       * after 18 frames held repeat every 4 frames (holding a
       * direction used to move one cell, so A pressed the wrong
       * key; audit 2026-12-19). */
      static int hold[4];
      int d;
      for (d = 0; d < 4; d++) {
        if (pad & (1u << (4 + d))) {
          if (hold[d] == 0 || (hold[d] >= 18 && (hold[d] - 18) % 4 == 0)) {
            if (d == 0) {
              do g_vk_y = (g_vk_y + vk_row_count() - 1) % vk_row_count();
              while (vk_row_blank(g_vk_y) || vk_cell_blank(g_vk_x, g_vk_y));
            }
            if (d == 1) {
              do g_vk_y = (g_vk_y + 1) % vk_row_count();
              while (vk_row_blank(g_vk_y) || vk_cell_blank(g_vk_x, g_vk_y));
            }
            if (d == 2) {
              do g_vk_x = (g_vk_x + 9) % 10;
              while (vk_cell_blank(g_vk_x, g_vk_y));
            }
            if (d == 3) {
              do g_vk_x = (g_vk_x + 1) % 10;
              while (vk_cell_blank(g_vk_x, g_vk_y));
            }
          }
          hold[d]++;
        } else hold[d] = 0;
      }
    }
    /* Latched modifiers are asserted continuously while the VK is
     * open, not only on the key-press frame: the MZ key scan reads
     * SHIFT (row 8) after the digit/letter rows, so SHIFT arriving
     * in the same frame as the key registers the unshifted char
     * on device (2026-12-19: ! -> 1). */
    if (g_vk_shift) rows[8] |= 1;
    if (g_vk_ctrl) rows[8] |= (uint8_t)(1 << 6);
    if (pad & (1u << 8)) { /* A held: press selected key */
      const char *label = vk_key(g_vk_x, g_vk_y);
      int row, bit, need_shift = 0;
      static const char *press_label;
      static int press_frames;
      if (label != press_label || (edge & (1u << 8))) {
        press_label = label; press_frames = 0;
      } else press_frames++;
      /* Auto-shift symbols (and HOME/CLR): assert SHIFT alone for
       * the first 3 frames, then SHIFT+key, for the scan-order
       * reason above. */
      int pre_shift = press_frames < 3;
      if (!strcmp(label, "SFT")) {
        if (edge & (1u << 8)) g_vk_shift = !g_vk_shift;
      } else if (!strcmp(label, "CTRL")) {
        if (edge & (1u << 8)) g_vk_ctrl = !g_vk_ctrl;
      } else {
        if (!strcmp(label, "HOME")) { /* SHIFT+DEL */
          rows[8] |= 1; if (!pre_shift) rows[7] |= (uint8_t)(1 << 6);
        } else if (!strcmp(label, "CLR")) { /* SHIFT+INS */
          rows[8] |= 1; if (!pre_shift) rows[7] |= (uint8_t)(1 << 7);
        } else if (char_matrix(label, &row, &bit, &need_shift)) {
          if (need_shift) rows[8] |= 1; /* auto-shift symbol */
          if (!need_shift || !pre_shift)
            rows[row] |= (uint8_t)(1 << bit);
        }
      }
    }
    { const char *layout = get_option("mz1500_pad_layout", "cursor");
      if (!strcmp(layout, "am7j"))
        mz1500_set_joy_type(g_mz, 0, MZ1500_JOY_AM7J);
      else if (!strcmp(layout, "joystick"))
        mz1500_set_joy_type(g_mz, 0, MZ1500_JOY_MZ1X03);
      else
        mz1500_set_joy_type(g_mz, 0, MZ1500_JOY_NONE);
      mz1500_set_joy(g_mz, 0, 0); }
  } else {
    /* Pad layouts (core option mz1500_pad_layout):
     * none:     no stick connected (dpad inert)
     * joystick: dpad+A/B = MZ-1X03 analog stick
     * am7j:     dpad+A/B = AM7J port 1 (RUN/SELECT unassigned)
     * wasd:     dpad = W/A/S/D keys
     * cursor:   dpad = arrow keys (default; no stick connected)
     * Keyboard layouts (none/wasd/cursor): A/B/X/Y press the MZ keys
     * chosen by mz1500_btn_a/b/x/y ("auto" defaults: wasd A=right
     * B=left X=space Y=return; none/cursor A=space B=return X=z
     * Y=x; stick layouts X=space Y=return, A/B are stick buttons).
     * START auto = S, L/R auto = none (VK dock while the VK is
     * open; AM7J RUN/SELECT unassigned by default);
     * mz1500_btn_start/l/r override.  SELECT is
     * fixed as the virtual-keyboard toggle.
     * mz1500_dpad_clean=horizontal (wasd/cursor only): while left or
     * right is held, up/down are suppressed -- for games whose key
     * priority makes down win over right so a
     * diagonal dpad press does not stop horizontal movement. */
    const char *layout = get_option("mz1500_pad_layout", "cursor");
    int up = !!(pad & (1u << 4)), down = !!(pad & (1u << 5));
    int left = !!(pad & (1u << 6)), right = !!(pad & (1u << 7));
    int ba = !!(pad & (1u << 8)), bb = !!(pad & (1u << 0));
    if (!strcmp(layout, "wasd") || !strcmp(layout, "cursor") ||
        (strcmp(layout, "joystick") && strcmp(layout, "am7j"))) {
      /* keyboard layouts: cursor (default) / none / wasd */
      mz1500_set_joy_type(g_mz, 0, MZ1500_JOY_NONE);
      if ((!strcmp(layout, "wasd") || !strcmp(layout, "cursor")) &&
          (left || right) &&
          !strcmp(get_option("mz1500_dpad_clean", "off"), "horizontal"))
        up = down = 0;
      if (!strcmp(layout, "wasd")) {
        if (up) rows[2] |= (uint8_t)(1 << 1);    /* W */
        if (left) rows[4] |= (uint8_t)(1 << 7);  /* A */
        if (down) rows[2] |= (uint8_t)(1 << 5);  /* S */
        if (right) rows[4] |= (uint8_t)(1 << 4); /* D */
        if (ba) btn_press(rows, "mz1500_btn_a", "right");
        if (bb) btn_press(rows, "mz1500_btn_b", "left");
        if (pad & (1u << 9)) btn_press(rows, "mz1500_btn_x", "space");
        if (pad & (1u << 1)) btn_press(rows, "mz1500_btn_y", "return");
      } else {
        if (!strcmp(layout, "cursor")) {
          if (up) rows[7] |= (uint8_t)(1 << 5);
          if (down) rows[7] |= (uint8_t)(1 << 4);
          if (left) rows[7] |= (uint8_t)(1 << 2);
          if (right) rows[7] |= (uint8_t)(1 << 3);
        }
        if (ba) btn_press(rows, "mz1500_btn_a", "space");
        if (bb) btn_press(rows, "mz1500_btn_b", "return");
        if (pad & (1u << 9)) btn_press(rows, "mz1500_btn_x", "z");
        if (pad & (1u << 1)) btn_press(rows, "mz1500_btn_y", "x");
      }
    } else {
      uint8_t joy = 0;
      if (up) joy |= 1;
      if (down) joy |= 2;
      if (left) joy |= 4;
      if (right) joy |= 8;
      if (ba) joy |= 16;
      if (bb) joy |= 32;
      if (!strcmp(layout, "am7j")) {
        mz1500_set_joy_type(g_mz, 0, MZ1500_JOY_AM7J);
        mz1500_set_joy(g_mz, 0, joy);
      } else if (!strcmp(layout, "joystick")) {
        mz1500_set_joy_type(g_mz, 0, MZ1500_JOY_MZ1X03);
        mz1500_set_joy(g_mz, 0, joy);
      }
      if (pad & (1u << 9)) btn_press(rows, "mz1500_btn_x", "space");
      if (pad & (1u << 1)) btn_press(rows, "mz1500_btn_y", "return");
    }
    if ((pad & (1u << 10)) && !btn_unassigned("mz1500_btn_l"))
      btn_press(rows, "mz1500_btn_l", "none");
    if ((pad & (1u << 11)) && !btn_unassigned("mz1500_btn_r"))
      btn_press(rows, "mz1500_btn_r", "none");
    if (pad & (1u << 3)) btn_press(rows, "mz1500_btn_start", "s");
  }
  for (i = 0; i < 10; i++) mz1500_set_key(g_mz, (int)i, rows[i]);
  g_prev_pad = pad;
}

/* Test/debug: is a stick currently plugged into port 0? */
int mz1500_frontend_joy_present(void) {
  return g_mz ? mz1500_joy_present(g_mz, 0) : 0;
}
int mz1500_frontend_key_row(int row) {
  return g_mz ? mz1500_key_row(g_mz, row) : 0;
}
/* Test/debug: virtual keyboard docked at top (1) or bottom (0)? */
int mz1500_frontend_vk_top(void) { return g_vk_top; }
/* Test/debug: virtual keyboard page (0 = page 1, 1 = page 2). */
int mz1500_frontend_vk_page(void) { return g_vk_page; }
/* Test/debug: is the MZ-1R18 RAM FILE board present? */
int mz1500_frontend_ramfile_present(void) {
  return g_mz ? mz1500_ramfile_present(g_mz) : 0;
}

/* ---- libretro API --------------------------------------------------- */
unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_set_environment(retro_environment_t cb) {
  static const struct retro_variable options[] = {
    {"mz1500_mzt_mode",
     "MZT/MZF load mode; qd|direct"},
    {"mz1500_no_content",
     "No-content start; boot|basic"},
    {"mz1500_qd_write_protect",
     "QD write protect; on|off"},
    {"mz1500_pad_layout",
     "Pad layout; cursor|none|joystick|am7j|wasd"},
    {"mz1500_btn_a", "Button A key; " BTN_KEY_VALUES},
    {"mz1500_btn_b", "Button B key; " BTN_KEY_VALUES},
    {"mz1500_btn_x", "Button X key; " BTN_KEY_VALUES},
    {"mz1500_btn_y", "Button Y key; " BTN_KEY_VALUES},
    {"mz1500_btn_start", "Button START key; " BTN_KEY_VALUES},
    {"mz1500_btn_l", "Button L key; " BTN_KEY_VALUES},
    {"mz1500_btn_r", "Button R key; " BTN_KEY_VALUES},
    {"mz1500_dpad_clean",
     "D-pad diagonal clean (wasd/cursor); off|horizontal"},
    {"mz1500_aspect",
     "Aspect ratio; crt|square"},
    {"mz1500_pcg_wait",
     "PCG-RAM wait; 165|170|off"},
    {"mz1500_frameskip",
     "Frameskip (render every 2nd frame); off|1"},
    {"mz1500_ramfile",
     "RAM FILE board (MZ-1R18); on|off"},
    {NULL, NULL}
  };
  static const struct retro_input_descriptor desc[] = {
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Joystick Up"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Joystick Down"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Joystick Left"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Joystick Right"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Assigned key (Button A key) / VK press"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Assigned key (Button B key)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "Assigned key (Button X key) / VK page toggle (VK open)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Assigned key (Button Y key)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Assigned key (Button START key)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Virtual keyboard"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "Assigned key (Button L key)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "Assigned key (Button R key)"},
    {0, RETRO_DEVICE_KEYBOARD, 0, RETROK_q, "Q key"},
    {0, RETRO_DEVICE_KEYBOARD, 0, RETROK_y, "Y key"},
    {0, RETRO_DEVICE_KEYBOARD, 0, RETROK_s, "S key"},
    {0, 0, 0, 0, NULL}
  };
  static const struct retro_controller_description controllers[] = {
    {"MZ Joystick + Keyboard", RETRO_DEVICE_JOYPAD},
    {"MZ Keyboard", RETRO_DEVICE_KEYBOARD}
  };
  static const struct retro_controller_info controller_info[] = {
    {controllers, 2}, {NULL, 0}
  };
  static const struct retro_disk_control_ext_callback disk_ext = {
    disk_set_eject, disk_get_eject, disk_get_index, disk_set_index,
    disk_get_num, disk_replace, disk_add, disk_set_initial,
    disk_get_path, disk_get_label
  };
  static const struct retro_disk_control_callback disk_basic = {
    disk_set_eject, disk_get_eject, disk_get_index, disk_set_index,
    disk_get_num, disk_replace, disk_add
  };
  enum retro_pixel_format fmt = FB_PIXEL_FORMAT;
  bool no_game = true;
  g_env = cb;
  cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
  { /* Core options v2: display labels in MZ notation, ASCII values.
     * Falls back to SET_VARIABLES (values shown as-is) on old
     * frontends. */
    unsigned opt_ver = 0;
    static const struct retro_core_option_v2_definition defs[] = {
      {"mz1500_mzt_mode","MZT/MZF load mode",NULL,NULL,NULL,NULL,
       {{"qd","QD"},{"direct","Direct"},{NULL,NULL}},"qd"},
      {"mz1500_no_content","No-content start",NULL,NULL,NULL,NULL,
       {{"boot","Monitor boot"},{"basic","Bundled BASIC"},{NULL,NULL}},"boot"},
      {"mz1500_qd_write_protect","QD write protect",NULL,NULL,NULL,NULL,
       {{"on","On"},{"off","Off"},{NULL,NULL}},"on"},
      {"mz1500_pad_layout","Pad layout",NULL,NULL,NULL,NULL,
       {{"cursor","Cursor keys"},{"none","None"},
        {"joystick","MZ-1X03 joystick"},{"am7j","AM7J"},
        {"wasd","WASD"},{NULL,NULL}},"cursor"},
      {"mz1500_btn_a","Button A key",NULL,NULL,NULL,NULL,
       BTN_KEY_VALUES_V2,"auto"},
      {"mz1500_btn_b","Button B key",NULL,NULL,NULL,NULL,
       BTN_KEY_VALUES_V2,"auto"},
      {"mz1500_btn_x","Button X key",NULL,NULL,NULL,NULL,
       BTN_KEY_VALUES_V2,"auto"},
      {"mz1500_btn_y","Button Y key",NULL,NULL,NULL,NULL,
       BTN_KEY_VALUES_V2,"auto"},
      {"mz1500_btn_start","Button START key",NULL,NULL,
       "auto = S key",NULL,BTN_KEY_VALUES_V2,"auto"},
      {"mz1500_btn_l","Button L key",NULL,NULL,
       "auto = none (VK top/bottom while the virtual keyboard "
       "is open)",NULL,BTN_KEY_VALUES_V2,"auto"},
      {"mz1500_btn_r","Button R key",NULL,NULL,
       "auto = none (VK top/bottom while the virtual keyboard "
       "is open)",NULL,BTN_KEY_VALUES_V2,"auto"},
      {"mz1500_dpad_clean","D-pad diagonal clean (wasd/cursor)",
       NULL,NULL,NULL,NULL,
       {{"off","Off"},{"horizontal","Horizontal priority"},{NULL,NULL}},"off"},
      {"mz1500_aspect","Aspect ratio",NULL,NULL,NULL,NULL,
       {{"crt","CRT 4:3"},{"square","Square pixels 8:5"},{NULL,NULL}},"crt"},
      {"mz1500_pcg_wait","PCG-RAM wait",NULL,NULL,NULL,NULL,
       {{"165","165"},{"170","170"},{"off","Off"},{NULL,NULL}},"165"},
      {"mz1500_frameskip","Frameskip (render every 2nd frame)",
       NULL,NULL,NULL,NULL,
       {{"off","Off"},{"1","1"},{NULL,NULL}},"off"},
      {"mz1500_ramfile","RAM FILE board (MZ-1R18)",NULL,NULL,
       "64 KB RAM FILE for BASIC RAM: device; BASIC probes for "
       "it at startup, so reset after changing",NULL,
       {{"on","On"},{"off","Off"},{NULL,NULL}},"on"},
      {NULL,NULL,NULL,NULL,NULL,NULL,{{NULL,NULL}},NULL}
    };
    static struct retro_core_options_v2 opts_v2 = {NULL, NULL};
    opts_v2.definitions =
      (struct retro_core_option_v2_definition *)defs;
    if (!cb(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &opt_ver) ||
        opt_ver < 2 ||
        !cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, &opts_v2))
      cb(RETRO_ENVIRONMENT_SET_VARIABLES, (void *)options);
  }
  cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void *)desc);
  cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void *)controller_info);
  cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_game);
  if (!cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, (void *)&disk_ext))
    cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, (void *)&disk_basic);
}
void retro_set_video_refresh(retro_video_refresh_t cb) { g_video = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { g_audio_sample = cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { g_audio_batch = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { g_input_poll = cb; }
void retro_set_input_state(retro_input_state_t cb) { g_input_state = cb; }

void retro_init(void) {
  if (!g_mz) g_mz = mz1500_create();
  mz1500_set_audio_rate(g_mz, SAMPLE_RATE);
}
void retro_deinit(void) {
  free_images();
  mz1500_destroy(g_mz); g_mz = NULL;
}
void retro_get_system_info(struct retro_system_info *info) {
  memset(info, 0, sizeof(*info));
  info->library_name = "Sharp MZ-1500 (Muze1500)";
  info->library_version = "0.1.0";
  /* Uppercase variants included: RetroArch's own .m3u handling
   * checks playlist entries against this list, and titles often
   * ship as .MZT (an uppercase-entry .m3u failed on device,
   * 2026-12-18, while lowercase entries worked). */
  info->valid_extensions = "qdf|q20|mzt|mzf|m3u|QDF|Q20|MZT|MZF|M3U";
  info->need_fullpath = false;
  info->block_extract = true;
}
/* mz1500_aspect: crt = 4:3 (default, as on a TV); square = 8:5,
 * the 320x200 framebuffer's own ratio, so square-pixel scaling
 * (e.g. 640x400 centred on a 640x480 panel) is possible. */
static float aspect_ratio(void) {
  return !strcmp(get_option("mz1500_aspect", "crt"), "square")
           ? (float)FB_W / (float)FB_H : 4.0f / 3.0f;
}
static float g_aspect_sent;
void retro_get_system_av_info(struct retro_system_av_info *info) {
  memset(info, 0, sizeof(*info));
  info->geometry.base_width = FB_W;
  info->geometry.base_height = FB_H;
  info->geometry.max_width = FB_W;
  info->geometry.max_height = FB_H;
  info->geometry.aspect_ratio = aspect_ratio();
  g_aspect_sent = info->geometry.aspect_ratio;
  info->timing.fps = (double)MZ1500_CPU_HZ / FPS_NUM;
  info->timing.sample_rate = SAMPLE_RATE;
}
void retro_set_controller_port_device(unsigned port, unsigned device) {
  (void)port; (void)device; /* both joypad and keyboard always polled */
}
void retro_reset(void) {
  if (g_mz) {
    apply_ramfile_option(); /* BASIC re-probes on the way up */
    mz1500_reset(g_mz);
    mz1500_render_invalidate(g_mz);
  }
}
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }

static int data_looks_like_m3u(const uint8_t *data, size_t len);
static bool load_m3u(const struct retro_game_info *info) {
  /* Lines are paths relative to the .m3u file (or absolute).
   * Robust to data+path, path-only, CRLF, BOM, blank/# lines,
   * surrounding whitespace/quotes, and backslash separators.
   * Any unreadable entry fails the load instead of silently
   * shifting disk indices. */
  char dir[512], line[512];
  const char *slash, *bslash;
  size_t pos = 0;
  const char *data = (const char *)info->data;
  size_t len = info->size;
  char *text = NULL;
  const char *content_dir = NULL;
  diag_reset();
  if (g_env)
    g_env(RETRO_ENVIRONMENT_GET_CONTENT_DIRECTORY, &content_dir);
  diag_appendf("m3u path: %s\n", info->path ? info->path : "(none)");
  diag_appendf("m3u data: %s (%lu bytes)\n",
               data ? "present" : "absent", (unsigned long)len);
  diag_appendf("content directory: %s\n",
               content_dir && content_dir[0] ? content_dir : "(unknown)");
  diag_appendf("system directory: %s\n",
               g_system_dir[0] ? g_system_dir : "(unknown)");
  if (info->path && (!data || !data_looks_like_m3u(
                        (const uint8_t *)data, len))) {
    /* Path-only, or data that is not playlist text (a frontend
     * handing over something else): read the .m3u file itself. */
    size_t n = 0; text = (char *)read_file(info->path, &n);
    diag_appendf("tried: %s (m3u file itself)\n", info->path);
    if (!text) {
      diag_appendf("m3u file could not be read\n");
      if (!data) {
        load_fail_message(info->path);
        return false;
      }
    } else { data = text; len = n; }
  }
  if (!data) {
    load_fail_message(info->path ? info->path : "(m3u data missing)");
    return false;
  }
  if (len >= 3 && (uint8_t)data[0] == 0xEF && (uint8_t)data[1] == 0xBB &&
      (uint8_t)data[2] == 0xBF) { data += 3; len -= 3; } /* UTF-8 BOM */
  snprintf(dir, sizeof(dir), "%s", info->path ? info->path : "");
  slash = strrchr(dir, '/'); bslash = strrchr(dir, '\\');
  if (bslash && (!slash || bslash > slash)) slash = bslash;
  if (slash) dir[slash - dir + 1] = 0; else dir[0] = 0;
  snprintf(g_load_diag_m3u_dir, sizeof(g_load_diag_m3u_dir), "%s", dir);
  diag_appendf("m3u directory: %s\n", dir[0] ? dir : "(none)");
  while (pos < len) {
    size_t start = pos, linelen, k;
    int ok;
    while (pos < len && data[pos] != '\n') pos++;
    linelen = pos - start; pos++;
    while (linelen && (data[start] == ' ' || data[start] == '\t')) {
      start++; linelen--;
    }
    while (linelen && (data[start + linelen - 1] == '\r' ||
                       data[start + linelen - 1] == ' ' ||
                       data[start + linelen - 1] == '\t')) linelen--;
    if (linelen >= 2 && data[start] == '"' &&
        data[start + linelen - 1] == '"') { start++; linelen -= 2; }
    if (!linelen || data[start] == '#') continue;
    if (linelen >= sizeof(line)) {
      diag_appendf("entry too long (%lu bytes)\n",
                   (unsigned long)linelen);
      load_fail_message("(m3u entry too long)");
      free(text); return false;
    }
    memcpy(line, data + start, linelen); line[linelen] = 0;
    for (k = 0; line[k]; k++) if (line[k] == '\\') line[k] = '/';
    diag_appendf("entry: %s\n", line);
    if (line[0] == '/' || (line[1] == ':' && line[2] == '/')) {
      diag_appendf("tried: %s\n", line);
      ok = add_image(line, NULL, 0);
      if (!ok) {
        diag_appendf("tried: %s (case-insensitive scan)\n", line);
        ok = add_image_ci(line);
      }
      if (!ok) load_fail_message(line);
    } else {
      /* Relative entry: try, in order, the .m3u file's directory,
       * the frontend content directory, and the cwd; in each,
       * the entry as written, a case-insensitive match, and the
       * entry's basename (playlists written for another folder
       * layout).  RetroArch may hand the playlist over as data
       * with a path that does not sit next to the disks, and a
       * bare "cannot load <entry>" OSD gave no clue which path
       * was tried (a title, 2026-12-18), so the failure
       * message shows the full first-tried path. */
      const char *bases[3];
      const char *base_name = strrchr(line, '/');
      char tried[1024];
      int bi;
      base_name = base_name ? base_name + 1 : line;
      bases[0] = dir;
      bases[1] = content_dir ? content_dir : "";
      bases[2] = "";
      tried[0] = 0;
      ok = 0;
      for (bi = 0; bi < 3 && !ok; bi++) {
        char full[1024];
        const char *b = bases[bi];
        size_t bl = strlen(b);
        if (bi == 1 && !b[0]) continue; /* no content dir; bi 2 = cwd */
        snprintf(full, sizeof(full), "%s%s%s", b,
                 (bl && b[bl - 1] != '/') ? "/" : "", line);
        if (!tried[0]) snprintf(tried, sizeof(tried), "%s", full);
        diag_appendf("tried: %s\n", full);
        ok = add_image(full, NULL, 0);
        if (!ok) {
          diag_appendf("tried: %s (case-insensitive scan)\n", full);
          ok = add_image_ci(full);
        }
        if (!ok && strcmp(base_name, line)) {
          snprintf(full, sizeof(full), "%s%s%s", b,
                   (bl && b[bl - 1] != '/') ? "/" : "", base_name);
          diag_appendf("tried: %s (basename)\n", full);
          ok = add_image(full, NULL, 0);
          if (!ok) {
            diag_appendf("tried: %s (basename, case-insensitive scan)\n",
                         full);
            ok = add_image_ci(full);
          }
        }
      }
      if (!ok) load_fail_message(tried[0] ? tried : line);
    }
    if (!ok) { free(text); return false; }
    diag_appendf("loaded: %s\n",
                 g_images[g_num_images - 1].path);
  }
  free(text);
  if (g_num_images == 0) {
    diag_appendf("no entries in m3u\n");
    load_fail_message(info->path ? info->path : "(empty m3u)");
    return false;
  }
  return true;
}
/* Some frontends hand over playlist text without an .m3u path.
 * Sniff: printable text with at least one known image extension. */
static int data_looks_like_m3u(const uint8_t *data, size_t len) {
  size_t i; int found = 0;
  if (!data || len < 5 || len > 65536) return 0;
  for (i = 0; i < len; i++) {
    uint8_t c = data[i];
    if (c == 0) return 0;
    if (c < 0x20 && c != '\n' && c != '\r' && c != '\t') return 0;
  }
  for (i = 0; i + 4 <= len; i++) {
    char e[5];
    int k;
    if (data[i] != '.') continue;
    for (k = 0; k < 4; k++) e[k] = (char)tolower(data[i + k]);
    e[4] = 0;
    if (!strcmp(e, ".mzt") || !strcmp(e, ".mzf") ||
        !strcmp(e, ".qdf") || !strcmp(e, ".q20"))
      found = 1;
  }
  return found;
}

/* BASIC must start after the monitor has initialised (the core
 * test loads it at frame 60; jumping to 1200h straight after
 * reset leaves a solid screen). Run the boot first. */
static void start_basic(void) {
  int i;
  for (i = 0; i < 60; i++) mz1500_run_frame_no_render(g_mz);
  mz1500_load_basic(g_mz);
}
bool retro_load_game(const struct retro_game_info *info) {
  const char *mode;
  if (!g_mz) retro_init();
  /* RetroArch may register playlist disks through disk control
   * before load_game(NULL); keep those instead of wiping them. */
  if (info && (info->data || info->path)) free_images();
  g_vk_on = 0; g_vk_shift = 0; g_vk_top = 0; g_vk_page = 0;
  g_vk_ctrl = 0; g_vk_x = 0; g_vk_y = 0;
  g_prev_pad = 0; g_audio_acc = 0;
  if (g_mz) mz1500_render_invalidate(g_mz);
  g_frame_count = 0;
  try_load_user_rom();
  apply_ramfile_option();
  mz1500_reset(g_mz);
  if (!info || (!info->data && !info->path)) {
    if (g_num_images > 0) return boot_insert(g_image_index, 1);
    const char *nc = get_option("mz1500_no_content", "boot");
    if (!strcmp(nc, "basic")) start_basic();
    g_ejected = true;
    return true;
  }
  if (is_basic_dummy(info->path)) {
    start_basic();
    g_ejected = true;
    return true;
  }
  if ((info->path && ext_is(info->path, "m3u")) ||
      data_looks_like_m3u((const uint8_t *)info->data, info->size)) {
    if (!load_m3u(info)) return false;
    return boot_insert(0, 1);
  }
  if (!add_image(info->path, (const uint8_t *)info->data, info->size))
    return false;
  mode = get_option("mz1500_mzt_mode", "qd");
  if ((ext_is(info->path, "mzt") || ext_is(info->path, "mzf")) &&
      !strcmp(mode, "direct")) {
    /* Direct load+exec; image stays registered for later QD swap. */
    g_ejected = true;
    return mz1500_load_tape(g_mz, g_images[0].data, g_images[0].len) == MZ1500_OK;
  }
  return boot_insert(0, 0);
}
bool retro_load_game_special(unsigned type, const struct retro_game_info *info,
                             size_t num) {
  (void)type; (void)info; (void)num;
  return false;
}
void retro_unload_game(void) {
  if (g_mz) mz1500_qd_eject(g_mz);
  free_images();
}
void retro_run(void) {
  const uint8_t *fb;
  int i, frames;
  int16_t audio[2048 * 2];
  PERF_T0;
#ifdef MZ1500_PSP_PERFLOG
  if (perf_last_end) perf_add(6, perf_t - perf_last_end);
#endif
  if (!g_mz) return;
  /* Live-apply mz1500_aspect / mz1500_pcg_wait / mz1500_ramfile
   * changes (the last still needs a reset for BASIC, which
   * probes for the board only at startup). */
  apply_pcg_wait_option();
  apply_ramfile_option();
  { bool updated = false;
    if (g_env && g_env(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated)
        && updated) {
      float ar = aspect_ratio();
      if (ar != g_aspect_sent) {
        struct retro_system_av_info info;
        retro_get_system_av_info(&info);
        g_env(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
      }
    } }
  poll_input();
  PERF_MARK(0);
  { /* mz1500_frameskip=1: render every second frame (dupe frame
     * to the frontend), for frontends whose frame budget cannot
     * hold render+upload at 59.923 fps (PSP-1000 escape hatch,
     * 2026-12-19).  Machine and audio still run every frame.
     * Default off; never skip while the virtual keyboard is up. */
    int skip = !g_vk_on && (g_frame_count++ & 1) &&
               !strcmp(get_option("mz1500_frameskip", "off"), "1");
    if (skip) {
      mz1500_run_frame_no_render(g_mz);
      PERF_MARK(1);
      PERF_MARK(2);
      if (g_video) g_video(NULL, FB_W, FB_H, FB_W * sizeof(fb_pixel_t));
      PERF_MARK(3);
    } else {
#ifdef MZ1500_PSP_RGB565
      /* Render straight to RGB565: no indexed framebuffer write,
       * read-back, or conversion pass (PSP-1000 frame budget,
       * 2026-12-19).  g_palette is uint16_t[8] in this build. */
      mz1500_run_frame_no_render(g_mz);
      PERF_MARK(1);
      /* Dirty-cell render into the persistent g_fb: full-screen
       * render measured 7.5 ms/frame in gameplay on
       * PSP-1000 (2026-12-19 perf log round 2). */
      mz1500_render_rgb565_cached(g_mz, (uint32_t *)g_fb, g_palette);
      (void)fb;
#else
      mz1500_run_frame_no_render(g_mz);
      PERF_MARK(1);
      mz1500_render_indexed(g_mz);
      fb = mz1500_framebuffer(g_mz);
      for (i = 0; i < FB_W * FB_H; i++) g_fb[i] = g_palette[fb[i] & 7];
#endif
      if (g_vk_on) draw_vk();
      PERF_MARK(2);
      if (g_video) g_video(g_fb, FB_W, FB_H, FB_W * sizeof(fb_pixel_t));
      PERF_MARK(3);
    }
  }
  /* SAMPLE_RATE / 59.923 frames per video frame, accumulated.
   * 32-bit accumulator: the sum stays below SAMPLE_RATE*FPS_NUM
   * + MZ1500_CPU_HZ < 2^32, so no 64-bit divide (PSP Allegrex). */
  g_audio_acc += (uint32_t)SAMPLE_RATE * FPS_NUM;
  frames = (int)(g_audio_acc / MZ1500_CPU_HZ);
  g_audio_acc -= (uint32_t)frames * MZ1500_CPU_HZ;
  if (frames > 2048) frames = 2048;
  mz1500_audio(g_mz, audio, frames);
  PERF_MARK(4);
  if (g_audio_batch) g_audio_batch(audio, (size_t)frames);
  else if (g_audio_sample)
    for (i = 0; i < frames; i++) g_audio_sample(audio[2 * i], audio[2 * i + 1]);
  PERF_MARK(5);
#ifdef MZ1500_PSP_PERFLOG
  perf_last_end = perf_t;
  if (++perf_n >= 300) perf_flush();
#endif
}
size_t retro_serialize_size(void) {
  return g_mz ? mz1500_state_size(g_mz) : 0;
}
bool retro_serialize(void *data, size_t size) {
  return g_mz && mz1500_state_save(g_mz, (uint8_t *)data, size) == MZ1500_OK;
}
bool retro_unserialize(const void *data, size_t size) {
  if (!g_mz) return false;
  if (mz1500_state_load(g_mz, (const uint8_t *)data, size) != MZ1500_OK)
    return false;
  g_ejected = !mz1500_qd_inserted(g_mz);
  return true;
}
void retro_cheat_reset(void) {}
void retro_cheat_set(unsigned index, bool enabled, const char *code) {
  (void)index; (void)enabled; (void)code;
}
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
