English | [日本語](README_JA.md)

# Sharp MZ-1500 (Muze1500)

Author: Knan.

A Sharp MZ-1500 emulator core written in C99 for small and embedded
devices, with a libretro frontend. The core has no OS dependencies,
keeps all state in a single struct, uses integer arithmetic only, and
renders 320x200 indexed colour.

Confirmed on real hardware as of 2026-12-19:

- ANBERNIC RG40XX H (stock firmware, RetroArch, 32-bit ARM core)
- PSP-1000 (CFW, single-core RetroArch build; see Licensing below)

## Features

- QuickDisk (QD) images (`.qdf` / `.q20`) and `.mzt` / `.mzf` files,
  including `.m3u` playlists. Manual QD swapping while running,
  without resetting the machine, so two-stage titles that ask for a
  second disk work.
- Bundled clean-room compatible monitor, character font, and 1500
  BASIC (from mzplayer, MIT). No genuine Sharp ROM is included;
  genuine ROMs supplied by the user take priority when present.
  No-content start to the monitor menu, or to the bundled BASIC via
  a core option.
- PCG graphics with the hardware F0 priority rule, palette, dual
  SN76489 PSG plus 8253 speaker, save states.
- MZ-1R18 RAM FILE board (64 KB) fitted by default, so MZ-5Z001
  BASIC's `RAM:` device works; a core option removes it (reset
  after changing the option).
- Keyboard-operated input model matching the MZ-1500: pad layouts
  (`cursor` by default; joystick / AM7J only when explicitly
  selected), per-game key assignment, and a two-page virtual
  keyboard.

## Bundled samples

- `samples/BASIC1500.MZT`: the bundled BASIC with all compatibility
  patches applied, standalone for other emulators or real hardware
  (also in the RG40XX H and PSP release zips). Load it through the
  QD path, not direct loading, which drops the patch stubs at
  D000h and above. Regenerate with `tools/make_basic1500_mzt.py`.
- `samples/MONITOR1500.ROM` / `samples/CGROM1500.ROM`: the
  bundled monitor ROM with all compatibility patches applied
  (IPL + extension ROM, 10,240 bytes) and the bundled character
  ROM (4,096 bytes), standalone for other emulators (also in
  the release zips). Regenerate with `tools/make_rom_images.c`.
- `samples/scroll_map.mzt`: a background scrolling demo (also in
  the release zips; keys 1/2/3 switch the scroll mode, SPACE
  pauses, R reverses).

## QDC conversion tools

`tools/qdc_raw_to_qdf.py` converts a QDC QuickDisk `.raw` flux
capture to `.qdf`, and `tools/qdf_to_qdc_raw.py` converts back.
Blocks are recovered by MFM sync run and CRC-16 rather than by
assuming the standard A5h block layout, so disks with
non-standard block placement convert without losing chunks (these
tools were written to convert a Lode Runner QD, where the standard
QDC conversion dropped some chunks). The inverse conversion
re-emits the blocks as an MFM flux stream with their relative
spacing preserved (writing the result to a real QD with QDC is
not yet verified on hardware). See `QDC_CONVERSION_JA.md`
(Japanese).

## Install and use

Download the zip for your device from the Release:

- RG40XX H: `mz1500_rg40xx_install.zip`
- PSP (CFW required): `muze1500_psp.zip`

Install and usage instructions (loading content, QD swapping,
key assignment, virtual keyboard, etc.) are in
[PROCEDURE_JA.md](PROCEDURE_JA.md) (Japanese).

## Build

Core library:

    make

libretro frontend:

    make -C frontends/libretro

The test suite is not included in this tree; `make test` only
reports that.  Release history is in `CHANGELOG.md`
([日本語](CHANGELOG_JA.md)).

See `frontends/libretro/README.md` for core options, controls, and
device notes, and `PROCEDURE_JA.md` for the
RG40XX H install procedure (Japanese).

## Optional genuine ROMs

Place in RetroArch's system directory:

- `mz1500_ipl_ext.rom` — genuine IPL+EXT ROM, 10240 bytes
- `mz1500_font.rom` — genuine character ROM, 4096 bytes

Either may be omitted; the bundled compatible monitor / font is used
for whichever is missing.

## Known limitations

- QD write-back to the content file is not implemented yet (writes go
  to the in-core image; QDF export exists in the core).
- Tape loading through the monitor is not implemented (direct load
  only).
- BASIC `MUSIC` sound has not been verified against hardware.
- Save-state format is same-build only (currently `MZ15ST12`);
  older states do not load.
- On the RG40XX H stock RetroArch with Japanese UI, parts of
  RetroArch's own disc OSD messages may render as tofu boxes.
  Both the message text and the font belong to stock RetroArch;
  this is not a core bug (core OSD messages are ASCII only).
  See "既知の問題" in `PROCEDURE_JA.md`.

## Licensing and provenance

This project is MIT-clean. `LICENSE` covers the project's own code
(Copyright (c) 2026 Knan). Parts translated from
[MZ-2K Player](https://mz2k-player.nezipop.workers.dev/) by nezipop, and the
bundled clean-room monitor (MZP-1500), character font (MZFONT700),
and 1500 BASIC, are MIT-licensed by nezipop; see `LICENSE.mzplayer`.
The items that license excludes (the `js/font16.js` letter shapes
and the demo games) are not part of this tree.
`frontends/libretro/libretro.h` is the official libretro API header
(Copyright (C) 2010-2024 The RetroArch team; license in the file).

Hardware facts were cross-checked against reference material and
real-device measurement; no GPL-licensed emulator code is included.

The PSP build statically links this core into RetroArch. The core
remains MIT, but distributing that PSP build carries GPLv3 source
obligations for the RetroArch part.

## Support

No support is provided for this project. Questions and bug
reports are not accepted (Issues and Discussions are disabled).
It has only been verified on the hardware listed above;
operation on other devices or firmware is not guaranteed.
Use at your own risk.
