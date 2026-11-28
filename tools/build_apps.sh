#!/usr/bin/env bash
# Build every apps/<Name>.c into disk/Apps/<Name>.elf (a position-independent ELF for the loader).
# An app needs nothing but apps/bevel.h. Uses ESP-IDF's toolchain: from the PATH if export.sh was
# already sourced, otherwise from $IDF_PATH (default ~/esp/esp-idf).
cd "$(dirname "$0")/.."
command -v xtensa-esp32s3-elf-gcc >/dev/null || . "${IDF_PATH:-$HOME/esp/esp-idf}/export.sh" >/dev/null 2>&1
CC=xtensa-esp32s3-elf-gcc
mkdir -p disk/Apps
for src in apps/*.c; do
  name=$(basename "$src" .c)
  [ "$name" = "crt" ] && continue
  out=disk/Apps/$name.elf
  $CC -Os -Wall -mlongcalls -fPIC -shared -nostartfiles -nostdlib -e bevel_entry \
      -fdata-sections -ffunction-sections -Wl,--gc-sections -fvisibility=hidden \
      -Wl,--strip-all -Wl,--strip-debug -Iapps apps/crt.c "$src" -lgcc -o "$out" || exit 1
  xtensa-esp32s3-elf-strip --strip-unneeded --remove-section=.comment --remove-section=.dynamic \
      --remove-section=.xt.lit --remove-section=.xt.prop --remove-section=.xtensa.info "$out"
  python3 tools/elf_fix.py "$out" >/dev/null   # drop R_XTENSA_NONE relocations (libgcc), which the loader rejects
  printf "%-14s %6d bytes\n" "$name.elf" "$(wc -c < "$out")"
done
