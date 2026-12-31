#!/bin/sh
# Build the RG40XX H (armhf) libretro core and package
# ~/mz1500_rg40xx_install.zip in one step.
#
# Prerequisite: Arm GNU Toolchain (arm-none-linux-gnueabihf) on PATH,
# e.g. export PATH=$HOME/armtc/bin:$PATH  (see BUILD_WSL2_JA.md 3.1).
# Run from anywhere:  sh ~/mz1500_emu/tools/build_rg40xx.sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
CC=${ARM_CC:-arm-none-linux-gnueabihf-gcc}
STRIP=${ARM_STRIP:-arm-none-linux-gnueabihf-strip}
OUT=${OUT:-$HOME/mz1500_rg40xx_install.zip}

command -v "$CC" >/dev/null 2>&1 || {
  echo "error: $CC not found on PATH" >&2
  echo "  export PATH=\$HOME/armtc/bin:\$PATH" >&2
  exit 1
}
command -v zip >/dev/null 2>&1 || {
  echo "error: zip not found (sudo apt install -y zip)" >&2
  exit 1
}

cd "$ROOT/frontends/libretro"
rm -f mz1500_libretro_armhf.so
make CC="$CC" \
     CFLAGS="-O2 -mcpu=cortex-a53 -mfpu=neon-vfpv4 -mfloat-abi=hard" \
     TARGET=mz1500_libretro_armhf.so
"$STRIP" mz1500_libretro_armhf.so
file mz1500_libretro_armhf.so
# Stock RG40XX H RetroArch is 32-bit ARM; refuse to package anything else.
file mz1500_libretro_armhf.so | grep -q "ELF 32-bit.*ARM" || {
  echo "error: core is not ELF 32-bit ARM (armhf); not packaging" >&2
  exit 1
}

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT INT TERM
mkdir -p "$STAGE/Roms/APPS/mz1500" "$STAGE/Roms/MZ1500"
cp mz1500_libretro_armhf.so "$STAGE/Roms/APPS/mz1500/mz1500_libretro.so"
cp mz1500_libretro.info "$STAGE/Roms/APPS/mz1500/"
cp "$ROOT/packaging/rg40xx/MZ1500_install.sh" "$STAGE/Roms/APPS/"
cp "$ROOT/LICENSE" "$ROOT/LICENSE.mzplayer" "$STAGE/Roms/APPS/mz1500/"
# Standalone bundled BASIC (samples/BASIC1500.MZT) always ships;
# it is part of the public tree, so a missing file is an error.
# Load it through the QD path (direct loading drops D000h+ stubs).
cp "$ROOT/samples/BASIC1500.MZT" "$STAGE/Roms/MZ1500/"
cp "$ROOT/samples/MONITOR1500.ROM" "$STAGE/Roms/MZ1500/"
cp "$ROOT/samples/CGROM1500.ROM" "$STAGE/Roms/MZ1500/"
# Sample content only if present (samples/scroll_map.mzt).
if [ -f "$ROOT/samples/scroll_map.mzt" ]; then
  cp "$ROOT/samples/scroll_map.mzt" "$STAGE/Roms/MZ1500/"
fi

rm -f "$OUT"
(cd "$STAGE" && zip -qr "$OUT" Roms)
echo "done: $OUT"
unzip -l "$OUT"
