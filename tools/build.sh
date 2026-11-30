#!/usr/bin/env bash
# Build Eternal Poison PC with llvm-mingw, CMake and Ninja.
#
#   tools/build.sh [Release|Debug]      (default Release)
#
# Expects the toolchain in tools/toolchain/ (tools/fetch_toolchain.sh) and the
# generated code in generated/ (python recomp/codegen.py build/disc/SLUS_217.79).
set -euo pipefail
cd "$(dirname "$0")/.."
CONFIG=${1:-Release}
LLVM_MINGW=${LLVM_MINGW:-$PWD/tools/toolchain/llvm-mingw-20260922-ucrt-x86_64}
CMAKE=${CMAKE:-cmake}
command -v "$CMAKE" >/dev/null || CMAKE="/c/Program Files/CMake/bin/cmake.exe"
NINJA=${NINJA:-$(command -v ninja || ls /c/Users/*/AppData/Local/Microsoft/WinGet/Packages/Ninja-build.Ninja_*/ninja.exe | head -1)}
"$CMAKE" -S . -B build/$CONFIG -G Ninja \
    -DCMAKE_MAKE_PROGRAM="$NINJA" \
    -DCMAKE_BUILD_TYPE=$CONFIG \
    -DCMAKE_C_COMPILER="$LLVM_MINGW/bin/x86_64-w64-mingw32-clang.exe"
"$CMAKE" --build build/$CONFIG
