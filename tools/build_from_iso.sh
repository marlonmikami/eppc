#!/usr/bin/env bash
# One command from your own disc image to a runnable program:
#
#   tools/build_from_iso.sh "path/to/Eternal Poison (USA).iso" [Release|Debug]
#
# 1. takes only the executable out of the ISO (build/disc/SLUS_217.79),
# 2. recompiles it to C (generated/),
# 3. builds build/<config>/eternal-poison.exe,
# 4. extracts the disc's files into build/<config>/data (2.6 GB): from then on
#    the program runs without the image (EP_NO_EXTRACT=1 skips this; the
#    program then reads the image, whose path goes into build/<config>/ep.ini).
# Nothing taken from the disc is ever committed (see .gitignore).
set -euo pipefail
cd "$(dirname "$0")/.."
ISO=${1:?usage: tools/build_from_iso.sh <image.iso> [Release|Debug]}
CONFIG=${2:-Release}
[ -f "$ISO" ] || { echo "no such file: $ISO" >&2; exit 1; }
PY=${PYTHON:-python}
MSYS_NO_PATHCONV=1 "$PY" -I tools/extract_disc.py "$ISO" build/disc --elf-only
"$PY" -I recomp/codegen.py build/disc/SLUS_217.79 generated
# VU1 microprograms recompiled earlier (images the game saved; see tools/vu1_update.sh)
[ -d build/vu1_images ] && "$PY" -I tools/vu1gen.py build/vu1_images generated/vu1
tools/build.sh "$CONFIG"
ISO_ABS=$(cd "$(dirname "$ISO")" && pwd -W 2>/dev/null || pwd)/$(basename "$ISO")
printf '[game]\niso = %s\n' "$ISO_ABS" > "build/$CONFIG/ep.ini"
if [ -z "${EP_NO_EXTRACT:-}" ]; then
    MSYS_NO_PATHCONV=1 "$PY" -I tools/extract_iso.py "$ISO" "build/$CONFIG/data"
    echo "Built build/$CONFIG/eternal-poison.exe with the game files in build/$CONFIG/data (the image is no longer needed)"
else
    echo "Built build/$CONFIG/eternal-poison.exe (game data read from $ISO_ABS)"
fi
