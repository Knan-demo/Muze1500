#!/bin/sh
# Build the PSP EBOOT (RetroArch + Muze1500 core, static link) and
# package ~/muze1500_psp.zip in one step.
#
# Prerequisites (see BUILD_WSL2_JA.md 4.1):
#   PSPDEV set (default: ~/psp_spike/pspdev) and $PSPDEV/bin on PATH.
#   RetroArch source at ~/psp_spike/ra (cloned + checked out here if
#   missing; the single-core patch is applied here if not yet applied).
# Run from anywhere:  sh ~/mz1500_emu/tools/build_psp.sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
PSPDEV=${PSPDEV:-$HOME/psp_spike/pspdev}
export PSPDEV
PATH="$PSPDEV/bin:$PATH"
export PATH
RA_DIR=${RA_DIR:-$HOME/psp_spike/ra}
PATCH="$ROOT/packaging/psp/retroarch_psp_single_core.patch"
OUT=${OUT:-$HOME/muze1500_psp.zip}
# RetroArch commit the patch is made against (fuller hash: the short
# e6120b7 is ambiguous in current RetroArch).
RA_COMMIT=e6120b7ad4

command -v psp-gcc >/dev/null 2>&1 || {
  echo "error: psp-gcc not found (PSPDEV=$PSPDEV)" >&2
  exit 1
}
command -v zip >/dev/null 2>&1 || {
  echo "error: zip not found (sudo apt install -y zip)" >&2
  exit 1
}

# 1. Core as a static library. RetroArch's Makefile.psp1 links
#    -lretro_psp1 from $PSPDEV/psp/lib, so the copy there is required.
#    No MZ1500_PSP_PERFLOG: this is the clean (publication) build.
OBJ=$(mktemp -d)
STAGE=
trap 'rm -rf "$OBJ" "$STAGE"' EXIT INT TERM
for f in "$ROOT/frontends/libretro/libretro.c" \
         "$ROOT/src/mz1500.c" "$ROOT/src/z80.c" "$ROOT/src/pit8253.c" \
         "$ROOT/src/rom_data.c" "$ROOT/src/basic_data.c"; do
  base=$(basename "$f" .c)
  psp-gcc -O3 -std=c99 -Wall -Wextra -DMZ1500_PSP_RGB565 \
    -I"$ROOT/frontends/libretro" -I"$ROOT/include" \
    -c "$f" -o "$OBJ/$base.o"
done
psp-ar rcs "$OBJ/libretro_psp1.a" \
  "$OBJ/libretro.o" "$OBJ/mz1500.o" "$OBJ/z80.o" \
  "$OBJ/pit8253.o" "$OBJ/rom_data.o" "$OBJ/basic_data.o"
ls -la "$OBJ/libretro_psp1.a"
cp "$OBJ/libretro_psp1.a" "$PSPDEV/psp/lib/"

# 2. RetroArch source + single-core patch (idempotent).
if [ ! -d "$RA_DIR/.git" ]; then
  mkdir -p "$(dirname "$RA_DIR")"
  git clone https://github.com/libretro/RetroArch.git "$RA_DIR"
  git -C "$RA_DIR" checkout "$RA_COMMIT"
fi
HEAD=$(git -C "$RA_DIR" rev-parse --short=10 HEAD)
case "$HEAD" in
  e6120b7ad4*) ;;
  *)
    echo "error: $RA_DIR is at $HEAD, expected $RA_COMMIT" >&2
    echo "  git -C \"$RA_DIR\" checkout $RA_COMMIT" >&2
    exit 1
    ;;
esac
if git -C "$RA_DIR" apply --check "$PATCH" 2>/dev/null; then
  git -C "$RA_DIR" apply "$PATCH"
  echo "patch applied"
elif git -C "$RA_DIR" apply --reverse --check "$PATCH" 2>/dev/null; then
  echo "patch already applied"
else
  # An older version of the patch may be applied.  If every
  # modified tracked file is one the patch touches, reset those
  # files to the pinned commit and apply the current patch.
  PATCH_FILES=$(sed -n 's|^diff --git a/\(.*\) b/.*|\1|p' "$PATCH")
  MODIFIED=$(git -C "$RA_DIR" diff --name-only)
  OK=1
  for f in $MODIFIED; do
    case " $PATCH_FILES " in
      *" $f "*) ;;
      *) OK=0 ;;
    esac
  done
  if [ "$OK" = 1 ] && [ -n "$MODIFIED" ]; then
    echo "older patch applied; resetting patched files and re-applying"
    git -C "$RA_DIR" checkout -- $PATCH_FILES
    git -C "$RA_DIR" apply "$PATCH"
    echo "patch applied"
  else
    echo "error: patch neither applies nor is already applied in $RA_DIR" >&2
    exit 1
  fi
fi

# 3. Link the EBOOT. PSP_LARGE_MEMORY=0 for PSP-1000 (32MB);
#    HAVE_KERNEL_PRX=0 is required with the single-core patch.
#    Makefile.psp1 does not track the external libretro_psp1.a, so
#    without removing these, a rebuilt core would silently package
#    the previous EBOOT ("Nothing to be done"). Removing the elf
#    forces relink + EBOOT packing only, not a full rebuild.
# PARAM.SFO too: its rule does not depend on the title variable, so
# a stale SFO would keep the previous XMB title.
rm -f "$RA_DIR/retroarchpsp.elf" "$RA_DIR/EBOOT.PBP" "$RA_DIR/PARAM.SFO"
# XMB title/icon: command-line variables override Makefile.psp1's
# "RetroArch PSP1" title and supply the icon it leaves unset, so
# the single-core patch does not need to change for this.
make -C "$RA_DIR" -f Makefile.psp1 PSP_LARGE_MEMORY=0 HAVE_KERNEL_PRX=0 \
  PSP_EBOOT_TITLE=Muze1500 \
  PSP_EBOOT_ICON="$ROOT/packaging/psp/ICON0.PNG"
ls -la "$RA_DIR/EBOOT.PBP"

# 4. Package. CORES/*.pbp is never executed; it registers the content
#    extensions with the browser. scroll_map only if present.
STAGE=$(mktemp -d)
GAME="$STAGE/PSP/GAME/Muze1500"
mkdir -p "$GAME/CORES" "$GAME/INFO" "$GAME/content" \
         "$GAME/RETROARCH/CONFIG/Sharp MZ-1500 (Muze1500)"
cp "$RA_DIR/EBOOT.PBP" "$GAME/EBOOT.PBP"
cp "$RA_DIR/EBOOT.PBP" "$GAME/CORES/mz1500_libretro.pbp"
cp "$ROOT/frontends/libretro/mz1500_libretro.info" "$GAME/INFO/"
: > "$GAME/INFO/core_info.refresh"
cp "$ROOT/LICENSE" "$ROOT/LICENSE.mzplayer" "$GAME/"
cp "$ROOT/packaging/psp/BASIC.mzt" "$GAME/content/"
# Standalone bundled BASIC always ships (part of the public tree,
# so a missing file is an error). BASIC.mzt above is the dummy that
# boots the built-in BASIC; BASIC1500.MZT is the real standalone
# file and must load through the QD path (direct loading drops
# the D000h+ patch stubs).
cp "$ROOT/samples/BASIC1500.MZT" "$GAME/content/"
cp "$ROOT/samples/MONITOR1500.ROM" "$GAME/content/"
cp "$ROOT/samples/CGROM1500.ROM" "$GAME/content/"
if [ -f "$ROOT/samples/scroll_map.mzt" ]; then
  cp "$ROOT/samples/scroll_map.mzt" "$GAME/content/"
fi
cp "$ROOT/packaging/psp/muze1500_override.cfg" \
   "$GAME/RETROARCH/CONFIG/Sharp MZ-1500 (Muze1500)/Sharp MZ-1500 (Muze1500).cfg"
# Guard the standing rule: no video_smooth in the bundled override.
if grep -q "video_smooth" "$GAME/RETROARCH/CONFIG/Sharp MZ-1500 (Muze1500)/Sharp MZ-1500 (Muze1500).cfg"; then
  echo "error: override cfg contains video_smooth; not packaging" >&2
  exit 1
fi

rm -f "$OUT"
(cd "$STAGE" && zip -qr "$OUT" PSP)
echo "done: $OUT"
unzip -l "$OUT"
