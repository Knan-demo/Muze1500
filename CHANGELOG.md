English | [日本語](CHANGELOG_JA.md)

# Changelog

## 0.1.0

Initial public release.

- A Sharp MZ-1500 emulator core written in C99 for small and
  embedded devices, with a libretro frontend.
- QuickDisk (QD) images, `.mzt` / `.mzf` files, and `.m3u`
  playlists. Manual QD swapping while running makes two-stage
  titles work.
- Bundled clean-room compatible monitor, character font, and
  1500 BASIC (from mzplayer, MIT). Genuine ROMs supplied by
  the user take priority when present.
- PCG graphics, palette, dual SN76489 PSG plus 8253 speaker,
  save states, MZ-1R18 RAM FILE board, per-game key
  assignment, and a virtual keyboard.
- Bundled samples: the patched standalone BASIC
  `samples/BASIC1500.MZT` and a background scrolling demo,
  `samples/scroll_map.mzt`.
- QDC conversion tools `tools/qdc_raw_to_qdf.py` /
  `tools/qdf_to_qdc_raw.py` are included. They convert between
  QDC `.raw` flux captures and `.qdf` without losing chunks
  on disks with non-standard block placement (written to
  convert a Lode Runner QD). See `QDC_CONVERSION_JA.md`
  (Japanese).
- Confirmed on real hardware: ANBERNIC RG40XX H (stock
  firmware, RetroArch) and PSP-1000 (CFW, single-core
  RetroArch build with XMB title/icon).

Known limitations are listed in `README.md`.
