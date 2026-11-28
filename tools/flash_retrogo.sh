#!/usr/bin/env bash
# Install Retro-Go beside Bevel OS: downloads the three app images of the Fri3d Camp badge_retro-go
# release and writes them to the "launcher", "retro-core" and "prboom-go" partitions of
# partitions.csv. Retro-Go then starts from the Retro-Go icon in Bevel OS, and its "Boot Fri3d App"
# (START+MENU) comes back to Bevel OS. Games and settings live on the SD card (/roms, /retro-go).
#
# The badge must be in download mode: send the serial command "bootloader" (python3 tools/bv.py cmd
# bootloader), or hold START while pressing reset. Port: $BV_PORT, else the first /dev/ttyACM*.
set -e
cd "$(dirname "$0")/.."
command -v esptool.py >/dev/null || . "${IDF_PATH:-$HOME/esp/esp-idf}/export.sh" >/dev/null 2>&1
TAG="v1.42-4+fri3d"
BASE="https://github.com/Fri3dCamp/badge_retro-go/releases/download/${TAG//+/%2B}"
DIR=build/retro-go/$TAG
mkdir -p "$DIR"
for f in retro_go_launcher_fox.bin retro_go_core_fox.bin retro_go_prboom_fox.bin; do
  [ -s "$DIR/$f" ] || curl -fsSL -o "$DIR/$f" "$BASE/$f"
done
# offsets must match partitions.csv
PORT=${BV_PORT:-$(ls /dev/ttyACM* 2>/dev/null | head -1)}
python -m esptool --chip esp32s3 -p "$PORT" -b 460800 --before no_reset --after ${AFTER:-watchdog_reset} write_flash \
    0x330000 "$DIR/retro_go_launcher_fox.bin" \
    0x430000 "$DIR/retro_go_core_fox.bin" \
    0x4d0000 "$DIR/retro_go_prboom_fox.bin"
