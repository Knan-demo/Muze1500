# Sharp MZ-1500 (Muze1500) libretro core

Author: Knan.

Sharp MZ-1500 emulator core for RetroArch / RetroPie / RG40XX H.
MIT-clean (core translated from mzplayer by nezipop, MIT; see ../../LICENSE.mzplayer).
`libretro.h` is the official header fetched from
libretro/libretro-common (license in the file).

## Build

    make                        # mz1500_libretro.so (host Linux)
    make CC=aarch64-linux-gnu-gcc    # 64-bit ARM (not RG40XX H stock)
    make CC=arm-linux-gnueabihf-gcc  # 32-bit ARM (RG40XX H stock, RetroPie)

The test harness is not included in the public tree; `make test`
there only reports that.  (In the internal tree it runs a headless
two-stage QD-swap check.)

Copy `mz1500_libretro.so` to RetroArch's cores directory and
`mz1500_libretro.info` to its info directory.

## RG40XX H (stock firmware) armhf build

The stock firmware's RetroArch and cores are 32-bit ARM (ELF class
01, machine 0x28), so an aarch64 build cannot load there.  The
matching build is armhf: ELF 32-bit ARM EABI5 hard-float
(`-mcpu=cortex-a53 -mfpu=neon-vfpv4 -mfloat-abi=hard`), needing
only `libc.so.6` + `ld-linux-armhf.so.3`.  `tools/build_rg40xx.sh`
(at the repository root) builds it with the Arm GNU
`arm-none-linux-gnueabihf` toolchain, refuses to package anything
that is not ELF 32-bit ARM, and produces the install zip; see
`../../BUILD_WSL2_JA.md` (Japanese) for the full procedure.  On the
device the core goes to `/mnt/vendor/deep/retro/cores/` and the
`.info` to `/mnt/vendor/deep/retro/info/`; the install script in
the zip does this.

## ARM64 build (other aarch64 devices; not RG40XX H stock)

An aarch64 (Cortex-A53) build for other 64-bit ARM devices.
Note the RG40XX H stock firmware's RetroArch is 32-bit ARM, so
this build does not load there; use the armhf build above for
that device. Not verified on real hardware. Build outline
(one way, with Ubuntu 24.04 cross packages extracted under
/tmp/arm64x/root; any aarch64 cross compiler works):

    apt-get download gcc-13-aarch64-linux-gnu cpp-13-aarch64-linux-gnu \
      gcc-13-aarch64-linux-gnu-base binutils-aarch64-linux-gnu \
      libc6-arm64-cross libc6-dev-arm64-cross \
      linux-libc-dev-arm64-cross libgcc-13-dev-arm64-cross \
      gcc-13-cross-base libgcc-s1-arm64-cross libgomp1-arm64-cross \
      libitm1-arm64-cross libatomic1-arm64-cross libasan8-arm64-cross \
      liblsan0-arm64-cross libtsan2-arm64-cross libubsan1-arm64-cross \
      libhwasan0-arm64-cross
    for d in *.deb; do dpkg-deb -x "$d" /tmp/arm64x/root; done
    export PATH=/tmp/arm64x/root/usr/bin:$PATH
    export LD_LIBRARY_PATH=/tmp/arm64x/root/usr/lib/x86_64-linux-gnu
    cd mz1500_emu   # this source tree
    aarch64-linux-gnu-gcc-13 \
      -B/tmp/arm64x/root/usr/lib/gcc-cross/aarch64-linux-gnu/13/ \
      -B/tmp/arm64x/root/usr/aarch64-linux-gnu/bin/ \
      --sysroot=/tmp/arm64x/root \
      -std=c99 -O2 -mcpu=cortex-a53 -fPIC -shared -Wall -Wextra \
      -Ifrontends/libretro -Iinclude \
      frontends/libretro/libretro.c src/mz1500.c src/z80.c \
      src/pit8253.c src/rom_data.c src/basic_data.c \
      -o frontends/libretro/mz1500_libretro_arm64.so
    aarch64-linux-gnu-strip frontends/libretro/mz1500_libretro_arm64.so

PSP note: RetroArch PSP cores are statically linked into the
frontend, so a `.so` cannot simply be dropped in; PSP needs either
building this core into a RetroArch PSP build or a PSPSDK-native
frontend.

## Content

Extensions: `qdf|q20|mzt|mzf|m3u` (uppercase variants also
registered; RetroArch checks .m3u entries against this list, and
titles often ship as `.MZT`). No content boots to the monitor
menu (core option can start the bundled 1500 BASIC instead).

- `.qdf` / `.q20`: inserted as QuickDisk before the monitor boots,
  so it auto-boots (solid blue screen while loading; an OSD message
  says so).  No menu/Q step is needed -- and with the bundled
  monitor, inserting after the menu and pressing Q does not boot.
- `.mzt` / `.mzf`: core option `MZT/MZF load mode` — `qd` (default)
  inserts as QD (needed for two-stage titles), `direct` loads+execs.
- `.m3u`: playlist of QD/MZT images, one per line, paths relative to
  the playlist. Switch disks from RetroArch's disk menu. Entry/file
  name case mismatches are resolved by a case-insensitive directory
  scan; an unreadable entry fails the load with an OSD message
  naming it.

Audio: PSG output is scaled 1/4 in the core so 3 tones + noise at
full volume peak at full scale instead of hard-clipping. PSG
writes and the 8253 counter-0 speaker (OUT0 gated by SOUNDMSK)
are rendered from timestamped events with a DC blocker and a
gentle PSG low-pass, so SOUNDMSK PCM voice is audible and note
onsets do not carry a DC step.

## Starting on RG40XX H / PSP

- **RG40XX H**: in the game room, press the menu button, then
  RetroArch settings, then start RetroArch. In the main menu,
  load the core "Sharp MZ-1500 (Muze1500)", then load content.
- **PSP**: Game, then Memory Stick, then "Muze1500". In
  RetroArch's MAIN MENU, choose "Load Content".

## Manual QD swap (two-stage titles)

The disk control interface never resets the machine. For a title
that asks for a second disk: load the first disk (it may auto-boot
to a solid blue screen), advance to the point where it waits for
the second disk, then open the quick menu (menu key on RG40XX H,
L+R on PSP) and swap in Disk Control:

- `.m3u` (both files listed): eject, change the current disc
  index to 2, insert. On RG40XX H these are the eject / current
  disc index / insert disc entries; on PSP, "Eject Disc",
  "Current Disc Index", "Insert Disc".
- Single `.mzt`: eject, load the second disk file as a new disc,
  insert. On PSP these are "Eject Disc", "Load New Disc",
  "Insert Disc".

Then close the menu and press the key the title asks for.

## Saving per-game settings

Core options (pad layout, button keys) can be saved per game:
quick menu, core options, manage core options, save game
options. The save is written when the content closes or
RetroArch exits, so finish with one of these:

- **RG40XX H** (no close-content menu): main menu, then quit;
  RetroArch closes and the per-game settings are saved.
- **PSP**: Quick Menu, then "Close Content"; the content
  closes and the per-game settings are saved.

## Controls

Keyboard device: full MZ key matrix (letters/digits as labelled;
arrows, RETURN, SPACE, SHIFT, CTRL, ESC=BREAK, F1-F5).

Joypad (for RG40XX H / PSP), layout selectable with the
`mz1500_pad_layout` core option (save it per-content in RetroArch):

| Layout | D-pad | A/B/X/Y buttons | Extra |
|---|---|---|---|
| `none` | — (no stick connected) | Assigned keys | |
| `joystick` | MZ-1X03 analog stick | Stick A/B, X = SPACE, Y = RETURN | |
| `am7j` | AM7J adapter port 1 | AM7J A/B, X = SPACE, Y = RETURN | RUN/SELECT unassigned |
| `wasd` | W/A/S/D keys | Assigned keys | |
| `cursor` (default) | Arrow keys | Assigned keys | |

In the keyboard layouts (`none`/`wasd`/`cursor`) the A/B/X/Y
buttons press MZ keys chosen by the `mz1500_btn_a/b/x/y` core
options (MZ-1500 games are mostly keyboard-operated and shot keys
vary per game; save the options per game in RetroArch).  The
The default value `auto` resolves per layout:

| Layout | A | B | X | Y | START | L / R |
|---|---|---|---|---|---|---|
| `cursor` / `none` | SPACE | CR | Z | X | S | none |
| `wasd` | Right | Left | SPACE | CR | S | none |
| `joystick` / `am7j` | stick | stick | SPACE | CR | S | none |

START/L/R are likewise assignable (`mz1500_btn_start/l/r`);
L/R `auto` is inert except for the virtual-keyboard
top/bottom toggle while the VK is open.  AM7J RUN/SELECT
are unassigned by default.  Switching layouts never
overwrites a custom assignment; only `auto` buttons
follow the new layout's defaults.  Candidates are physical keys only
(SPACE, CR, SHIFT, BREAK, CTRL, EISU, KANA, GRAPH, INST, DEL,
F1-F5, arrows, A-Z, 1-0, - + * @ ( = ; : ) , . / ?); internal
option values stay ASCII (`space`, `return`, ...) and core
options v2 display labels use MZ keyboard notation.  Legacy
saved values `esc`/`quote`/`lbracket`/`rbracket`/`backslash`
are still read but no longer offered.  In stick layouts
A/B are the stick buttons; X/Y/START/L/R follow their
options.

Common to all layouts:
SELECT toggles the virtual keyboard (A is the VK press while open;
X while open switches pages: page 1
is letters, page 2 is numbers/symbols.  Cursor keys are always
visible and SPC never moves; the bottom two rows are identical
on both pages:
`F1 F2 F3 F4 F5 (blank) <- -> ^ v` /
`SFT CTRL GRPH EISU KANA SPC INST DEL BRK CR`
Page 1 above: `Q W E R T Y U I O P` / `A S D F G H J K L (blank)` /
`Z X C V B N M (blank x3)`
Page 2 above: `1 2 3 4 5 6 7 8 9 0` / `- + * (blank x4) @ ( =` /
`, . / ? (blank x3) ; : )`
Latching SFT switches labels to the SHIFT characters
(letters lowercase; F1-F5 -> F6-F10; 1-0 -> ! " # $ % & ' [ ] pi;
INST -> CLR; DEL -> HOME; etc.).

SFT and CTRL latch (A toggles, green while latched) and
stay latched across page switches and key presses until toggled
off; they are sent together with other keys. KANA and GRPH are
momentary press keys with no lock. Shifted symbols
(! " # $ % & ' [ ] pi = SHIFT+1..0, yen = SHIFT+-, pound =
SHIFT++, \ = SHIFT+*, < = SHIFT+comma, > = SHIFT+period,
left = SHIFT+slash, right = SHIFT+question, up = SHIFT+(,
down = SHIFT+)) are the SHIFT faces; HOME is SHIFT+DEL and
CLR is SHIFT+INST. Arrows/pound/yen/pi use custom glyphs. Note: the GRAPH / KANA
matrix positions come from mzplayer's keymap (MAME/ROM derived)
and are unconfirmed on a real Japanese keyboard.

## Core options

- `mz1500_mzt_mode`: `qd` (default) / `direct`
- `mz1500_no_content`: `boot` (default) / `basic`
- `mz1500_pad_layout`: `cursor` (default) / `none` / `joystick` /
  `am7j` / `wasd` — see Controls above.
- `mz1500_btn_a` / `mz1500_btn_b` / `mz1500_btn_x` /
  `mz1500_btn_y` / `mz1500_btn_start` / `mz1500_btn_l` /
  `mz1500_btn_r`: MZ key pressed by that button; `auto`
  (default) / `none` / physical keys — see Controls above.
- `mz1500_dpad_clean`: `off` (default) / `horizontal` — in the
  `wasd`/`cursor` layouts, while left or right is held, up/down
  are suppressed.  For games whose key priority makes down win
  over right, so a diagonal d-pad press does not
  stop horizontal movement.  Save it per game.
- `mz1500_aspect`: `crt` (default, 4:3) / `square` (8:5, the
  320x200 framebuffer ratio).  For square pixels on a 640x480
  panel (RG40XX H) choose `square` and turn integer scaling off
  in RetroArch's video settings: the picture becomes 640x400
  with black bars top/bottom only.  Changes apply live.
- `mz1500_pcg_wait`: `165` (default) / `170` / `off` — PCG-RAM
  wait threshold (phase T within the 228 T line).  Without it
  PCG-heavy titles run fast; `off` is the escape hatch if a
  title's drawing throughput drops too much.
  Save it per game.  Changes apply live.
- `mz1500_qd_write_protect`: `on` (default) / `off` — with `off`,
  QD writes go to the in-core image (export via save-state; writing
  back to the content file is not done yet).
- `mz1500_ramfile`: `on` (default) / `off` — MZ-1R18 RAM FILE
  board (64 KB, ports EAh/EBh). With it fitted, MZ-5Z001 BASIC's
  `RAM:` device works (`INIT"RAM:$FFFF"`); `off`
  emulates a machine without the board
  (`RAM:Not ready error`). BASIC probes for the board only at
  startup, so reset after changing this. Contents survive reset
  and are included in save states, but not across power-off.

## Optional genuine ROMs

Place in RetroArch's system directory:

- `mz1500_ipl_ext.rom` — genuine IPL+EXT ROM, 10240 bytes
- `mz1500_font.rom` — genuine character ROM, 4096 bytes

Either may be omitted; the bundled clean-room compatible monitor /
font (mzplayer, MIT) is used for whichever is missing. No genuine
ROM is bundled with this core.
