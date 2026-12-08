#!/usr/bin/env bash
# Recompile the VU1 programs on the disc and the micro memory images the game
# has saved (only needed when the log says "no recompiled program holds
# pair ..."), then rebuild.
#
#   tools/vu1_update.sh [Release|Debug|Diag]
#
# The program saves each image it had to interpret to vu1_images next to the
# executable (build/<config>/vu1_images, dist/vu1_images). This gathers them
# into build/vu1_images, generates generated/vu1/*.c (tools/vu1gen.py) and
# rebuilds. Run the game through new content first so its images are saved.
set -euo pipefail
cd "$(dirname "$0")/.."
CONFIG=${1:-Release}
mkdir -p build/vu1_images
for d in build/*/vu1_images dist/vu1_images; do
    [ -d "$d" ] && [ "$d" != build/vu1_images ] && cp -n "$d"/*.bin build/vu1_images/ 2>/dev/null || true
    # jump targets the runtime recorded (merged, one hex pair index per line)
    for t in "$d"/*.targets; do
        [ -f "$t" ] && [ "$d" != build/vu1_images ] && cat "$t" >> "build/vu1_images/$(basename "$t")"
    done
done
for t in build/vu1_images/*.targets; do [ -f "$t" ] && sort -u -o "$t" "$t"; done
ELF=$(python -I tools/game_info.py GAME_ELF)
python -I tools/vu1gen.py --elf "build/disc/$ELF" --images build/vu1_images generated/vu1
tools/build.sh "$CONFIG"
