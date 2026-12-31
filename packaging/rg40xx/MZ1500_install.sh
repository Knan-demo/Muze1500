#!/bin/sh
# MZ-1500 libretro core installer for RG40XX H stock firmware.
# Copies mz1500_libretro.so/.info from APPS/mz1500/ (TF1 or TF2)
# into /mnt/vendor/deep/retro/{cores,info}.
# Everything is logged to mz1500_install.log in Roms/APPS/
# (TF1 /mnt/mmc and/or TF2 /mnt/sdcard, whichever exists),
# because the stock launcher may not show script output.
# No recursive search: only the fixed candidate paths below are
# checked, so the script cannot hang scanning whole cards.
set +e

MMC=${MZ1500_MMC:-/mnt/mmc}
SDCARD=${MZ1500_SDCARD:-/mnt/sdcard}
RETRO=${MZ1500_RETRO:-/mnt/vendor/deep/retro}
CORES=$RETRO/cores
INFO=$RETRO/info

LOGDIRS=""
for d in "$MMC/Roms/APPS" "$SDCARD/Roms/APPS"; do
  if [ -d "$d" ]; then LOGDIRS="$LOGDIRS $d"; fi
done

log() {
  # NB: do not use $d here; callers loop over $d and log inside the loop.
  echo "$*"
  for _logd in $LOGDIRS; do
    echo "$*" >> "$_logd/mz1500_install.log" 2>/dev/null
  done
  return 0
}

# Start a fresh log in each existing candidate directory.
for d in $LOGDIRS; do
  : > "$d/mz1500_install.log" 2>/dev/null
done
log "MZ1500_install.sh log"
log "date: $(date 2>/dev/null)"
log "log dirs:$LOGDIRS"
log "retro dir: $RETRO"

file_info() {
  # $1 = label, $2 = path
  log "checking $1: $2"
  if [ -f "$2" ]; then
    size=$(wc -c < "$2" 2>/dev/null)
    log "$1: $2 size=$size"
    if command -v md5sum >/dev/null 2>&1; then
      log "$1 md5: $(md5sum "$2" 2>/dev/null)"
    else
      log "$1 md5: (md5sum not available)"
    fi
    log "$1 ls: $(ls -l "$2" 2>/dev/null)"
  else
    log "$1: $2 (not found)"
  fi
  return 0
}

# Fixed candidate source directories only; no find fallback.
SRC=""
for d in "$MMC/Roms/APPS/mz1500" "$SDCARD/Roms/APPS/mz1500" \
         "$MMC/APPS/mz1500" "$SDCARD/APPS/mz1500"; do
  log "candidate: $d"
  if [ -f "$d/mz1500_libretro.so" ]; then
    log "candidate .so: found"
    if [ -f "$d/mz1500_libretro.info" ]; then
      log "candidate .info: found"
    else
      log "candidate .info: NOT found"
    fi
    SRC="$d"
    break
  else
    log "candidate .so: not found"
  fi
done
log "source: $SRC"

if [ -z "$SRC" ]; then
  log "ERROR: mz1500_libretro.so not found in any candidate directory"
  log "expected one of:"
  log "  $MMC/Roms/APPS/mz1500/mz1500_libretro.so"
  log "  $SDCARD/Roms/APPS/mz1500/mz1500_libretro.so"
  log "  $MMC/APPS/mz1500/mz1500_libretro.so"
  log "  $SDCARD/APPS/mz1500/mz1500_libretro.so"
  sync
  log "done (error)."
  sleep 2
  exit 1
fi

file_info "source .so" "$SRC/mz1500_libretro.so"
file_info "source .info" "$SRC/mz1500_libretro.info"
file_info "dest .so (before)" "$CORES/mz1500_libretro.so"
file_info "dest .info (before)" "$INFO/mz1500_libretro.info"

log "mkdir -p $CORES $INFO ..."
mkdir -p "$CORES" "$INFO"
rc=$?
log "mkdir: exit=$rc"

log "cp $SRC/mz1500_libretro.so $CORES/ ..."
cp -f "$SRC/mz1500_libretro.so" "$CORES/"
rc=$?
log "cp core: exit=$rc"

log "cp $SRC/mz1500_libretro.info $INFO/ ..."
cp -f "$SRC/mz1500_libretro.info" "$INFO/"
rc=$?
log "cp info: exit=$rc"

log "chmod 755 $CORES/mz1500_libretro.so ..."
chmod 755 "$CORES/mz1500_libretro.so"
rc=$?
log "chmod 755 core: exit=$rc"

file_info "dest .so (after)" "$CORES/mz1500_libretro.so"
file_info "dest .info (after)" "$INFO/mz1500_libretro.info"

# Remove RetroArch core-info cache so a renamed core is picked up.
# Bounded depth only; each cache file is listed in the log first.
log "searching for core info cache under $RETRO (maxdepth 3) ..."
CACHES=$(find "$RETRO" -maxdepth 3 \( -name 'core_info.cache' -o -name '*core*info*.cache' \) -type f 2>/dev/null)
rc=$?
log "cache search: exit=$rc"
if [ -n "$CACHES" ]; then
  echo "$CACHES" | while IFS= read -r f; do
    log "cache found: $f"
    rm -f "$f"
    log "cache removed: $f exit=$?"
  done
else
  log "cache found: (none)"
fi

log "sync ..."
sync
log "sync: exit=$?"
log "done. Start RetroArch, Load Core > Sharp MZ-1500 (Muze1500)."
sleep 2
exit 0
