#!/usr/bin/env bash
# Build Eternal Poison PC with llvm-mingw, CMake and Ninja.
#
#   tools/build.sh [Release|Debug|Diag]      (default Release)
#
# Diag is Release plus the guest call stack (EP_DEBUG_STACK) for diagnostics.
# Expects llvm-mingw in tools/toolchain/ and the generated code in generated/
# (tools/build_from_iso.sh does both steps before calling this).
set -euo pipefail
cd "$(dirname "$0")/.."
CONFIG=${1:-Release}
EXTRA=()
BUILD_TYPE=$CONFIG
if [ "$CONFIG" = Diag ]; then BUILD_TYPE=Release; EXTRA=(-DEP_DEBUG_STACK=ON); fi
LLVM_MINGW=${LLVM_MINGW:-$PWD/tools/toolchain/llvm-mingw-20260922-ucrt-x86_64}
CMAKE=${CMAKE:-cmake}
command -v "$CMAKE" >/dev/null || CMAKE="/c/Program Files/CMake/bin/cmake.exe"
NINJA=${NINJA:-$(command -v ninja || ls /c/Users/*/AppData/Local/Microsoft/WinGet/Packages/Ninja-build.Ninja_*/ninja.exe | head -1)}
"$CMAKE" -S . -B build/$CONFIG -G Ninja \
    -DCMAKE_MAKE_PROGRAM="$NINJA" \
    -DCMAKE_BUILD_TYPE=$BUILD_TYPE "${EXTRA[@]}" \
    -DCMAKE_C_COMPILER="$LLVM_MINGW/bin/x86_64-w64-mingw32-clang.exe" \
    -DCMAKE_CXX_COMPILER="$LLVM_MINGW/bin/x86_64-w64-mingw32-clang++.exe" \
    -DCMAKE_RC_COMPILER="$LLVM_MINGW/bin/x86_64-w64-mingw32-windres.exe"
"$CMAKE" --build build/$CONFIG
