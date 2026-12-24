cmake_minimum_required(VERSION 3.25)
project(eternal_poison_pc C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The recompiled game code is generated from the user's own executable:
#   python tools/extract_disc.py "<your Eternal Poison (USA).iso>"
#   python recomp/codegen.py build/disc/SLUS_217.79 generated
# (another executable, e.g. a test of another disc: -DEP_GENERATED_DIR=... -DEP_GAME_ELF=...)
# The processor level of the graphics code (ep_gs) and the VU1 code in this build's program and
# tools: x86-64-v3 (AVX2). The package also carries ep_gs for x86-64-v2 (ep_gs_v2 below), and the
# setup picks one for the player's PC (docs/CPU_LEVELS.md). x86-64-v2 here: all of this build.
set(EP_CPU_LEVEL x86-64-v3 CACHE STRING "-march of the GS library and the VU1 code")

if(NOT EP_GENERATED_DIR)
    set(EP_GENERATED_DIR ${CMAKE_SOURCE_DIR}/generated)
endif()
if(EP_GAME_ELF)
    add_compile_definitions(GAME_ELF="${EP_GAME_ELF}")
endif()
if(NOT EXISTS ${EP_GENERATED_DIR}/sources.cmake)
    message(FATAL_ERROR "generated/ is missing: run recomp/codegen.py first (see README.md)")
endif()
include(${EP_GENERATED_DIR}/sources.cmake)

# The generated code: semantics of the EE, not of C. Optimised even in Debug
# builds so it runs at a playable speed; warnings are about the shape of
# machine-translated code, not bugs.
option(EP_DEBUG_STACK "record a guest call stack for diagnostics (slower)" OFF)
if(EP_DEBUG_STACK)
    add_compile_definitions(EP_DEBUG_STACK)
    # line tables (no full debug info): a host address in the recompiled code maps back to
    # its generated C line, and the comment above it to the guest instruction
    # (tools/host_pc.py; the read and write watches log host addresses)
    add_compile_options(-gline-tables-only)
endif()

add_library(ep_game OBJECT ${EP_GENERATED_SOURCES})
target_include_directories(ep_game PRIVATE runtime/include ${EP_GENERATED_DIR})
target_compile_options(ep_game PRIVATE
    -O2 -fwrapv -fno-strict-aliasing -ffp-contract=off -fno-fast-math
    -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable
    -Wno-unused-value -Wno-parentheses-equality -Wno-tautological-compare)

# the GS and GIF, shared by the program and the dump replayer
# the GPU renderers' shader sources, embedded: gs_mem.hlsl (GS memory, shared),
# gs_gpu.hlsl (the exact renderer's drawing), gs_hw.hlsl (the hardware renderer's)
set(EP_GS_HLSL_C)
foreach(hlsl gs_mem gs_gpu gs_hw)
    set(src ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src/gs/${hlsl}.hlsl)
    set(out ${CMAKE_CURRENT_BINARY_DIR}/${hlsl}_hlsl.c)
    add_custom_command(OUTPUT ${out}
        COMMAND ${CMAKE_COMMAND} -DIN=${src} -DOUT=${out} -DNAME=g_${hlsl}_hlsl
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
        DEPENDS ${src} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake)
    list(APPEND EP_GS_HLSL_C ${out})
endforeach()
# everything built for a processor level is in this library (and the VU1 images): the rest of
# the runtime runs on any x86-64 PC, so the check at start can say what is wrong
set(EP_GS_SOURCES runtime/src/gs/gs.c runtime/src/gs/gs_mem.c runtime/src/gs/gif.c runtime/src/gs/png.c
    runtime/src/gs/gs_gpu_mem.c runtime/src/gs/gs_gpu.c runtime/src/gs/gs_hw.c runtime/src/gs/font_hi.c
    runtime/src/gs/prompt_hi.c runtime/src/gs/picture_hi.c runtime/src/gs/pack_hi.c
    runtime/src/gs/vu1.c runtime/src/gs/cpu_level.c runtime/src/thread_check.c ${EP_GS_HLSL_C})
add_library(ep_gs STATIC ${EP_GS_SOURCES})
add_library(ep_gs_v2 STATIC ${EP_GS_SOURCES})      # for the package (tools/make_package.py)
target_link_libraries(ep_gs PUBLIC synchronization d3d11 d3dcompiler dxguid gdi32 ole32 windowscodecs)
target_compile_options(ep_gs PRIVATE -march=${EP_CPU_LEVEL})
target_compile_options(ep_gs_v2 PRIVATE -march=x86-64-v2)
foreach(lib ep_gs ep_gs_v2)
    target_include_directories(${lib} PUBLIC runtime/include runtime/src/gs)
    # no FMA contraction: the GPU GS must be able to repeat the arithmetic exactly
    target_compile_options(${lib} PRIVATE -O3 -ffp-contract=off -Wall -Wextra -Wno-unused-parameter)
endforeach()

add_executable(gsreplay tools/gsreplay.c)
target_link_libraries(gsreplay PRIVATE ep_gs)

# rerun VU1 program runs the game saved (EP_VU1_SAVE_RUNS), with the same VU1 core
# (with the recompiled images: -c compares them with the interpreter, -b times them)
add_executable(vu1replay tools/vu1replay.c)
target_include_directories(vu1replay PRIVATE runtime/include runtime/src/gs)
target_compile_options(vu1replay PRIVATE -O2 -march=${EP_CPU_LEVEL} -fwrapv -fno-strict-aliasing -ffp-contract=off)

# replay a graphics stream recording (EP_GFX_RECORD) offline: VIF1, VU1, GIF, GS
# (defined after the VU1 sources below)

# recompiled VU1 micro memory images (tools/vu1gen.py); an empty registry until there are any
set(EP_VU1_DIR ${EP_GENERATED_DIR}/vu1)
if(NOT EXISTS ${EP_VU1_DIR}/vu1_registry.c)
    file(WRITE ${EP_VU1_DIR}/vu1_registry.c
        "#include \"vu1_compiled.h\"
const Vu1Compiled g_vu1_compiled[] = {{0, 0, 0, 0, 0}};
const int g_vu1_ncompiled = 0;
")
endif()
file(GLOB EP_VU1_SOURCES CONFIGURE_DEPENDS ${EP_VU1_DIR}/*.c)
# compiled once, shared by the game and the tools (each image is one huge
# function: minutes to compile); same CPU level as the GS library (no FMA
# contraction, so results stay bit-exact)
add_library(ep_vu1_images OBJECT ${EP_VU1_SOURCES})
target_include_directories(ep_vu1_images PRIVATE runtime/include runtime/src/gs ${EP_GENERATED_DIR})
target_compile_options(ep_vu1_images PRIVATE -march=${EP_CPU_LEVEL} -fwrapv -fno-strict-aliasing -ffp-contract=off)
# vu1replay runs captured runs through them too (-c, -b)
target_sources(vu1replay PRIVATE $<TARGET_OBJECTS:ep_vu1_images>)
target_include_directories(vu1replay PRIVATE ${EP_GENERATED_DIR})

# The runtime: our own code, independent of the generated code (no generated
# headers), so the player package ships it prebuilt (libep_runtime.a with
# libep_gs.a and libep_imgui.a) and the setup only compiles the code made from
# the player's disc and links (tools/setup.py does what this file does).
# The movie subtitles, locked to the disc's movies, built into the runtime
# (docs/MOVIE_SUBTITLES.md): subtitles/movie_subtitles.txt (when changed: locked again, which
# needs the disc) -> subtitles/movie_subtitles.pack -> subtitle_pack.c. Neither: no subtitles.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
file(GLOB EP_SUBTITLES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/subtitles/movie_subtitles.txt"
    "${CMAKE_SOURCE_DIR}/subtitles/movie_subtitles.pack")
add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/subtitle_pack.c"
    COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tools/pack_subtitles.py" build
        "${CMAKE_SOURCE_DIR}/subtitles/movie_subtitles.txt" "${CMAKE_SOURCE_DIR}/subtitles/movie_subtitles.pack"
        "${CMAKE_BINARY_DIR}/subtitle_pack.c"
    DEPENDS tools/pack_subtitles.py ${EP_SUBTITLES} VERBATIM)
add_library(ep_runtime STATIC runtime/src/gs/gs_study.c runtime/src/gs/texmap.c
    runtime/src/main.c runtime/src/host_pad.c
    runtime/src/logo_skip.c
    runtime/src/code_patches.c
    runtime/src/widescreen.c
    runtime/src/target_info.c
    runtime/src/dialogue_log.c
    runtime/src/movie.c "${CMAKE_BINARY_DIR}/subtitle_pack.c"
    runtime/src/jukebox.c
    runtime/src/gallery.c
    runtime/src/menu_fade.c
    runtime/src/prof.c
    runtime/src/audio.c
    runtime/src/log.c
    runtime/src/config.c
    runtime/src/d3d.c
    runtime/src/shaders.c
    runtime/src/controls.c
    runtime/src/overlay.cpp
    runtime/src/menu_art.c
    runtime/src/hd_pictures.c
    runtime/src/ipu.c
    runtime/src/memory.c
    runtime/src/hw.c
    runtime/src/kernel.c
    runtime/src/sif.c
    runtime/src/iop_servers.c
    runtime/src/iop_cdvd.c
    runtime/src/iop_ezmidi.c
    runtime/src/sound_check.c
    runtime/src/eh.c
    runtime/src/iop_pad.c
    runtime/src/pad_combo.c
    runtime/src/pad_script.c
    runtime/src/frame_prof.c
    runtime/src/perf_hud.c
    runtime/src/watchdog.c
    runtime/src/iop_mc.c
    runtime/src/gfx.c
    runtime/src/gs/vif.c
    runtime/src/gs/gfxrec.c
    runtime/src/iso.c
    runtime/src/vu0.c
    runtime/src/dispatch_rt.c)
add_executable(eternal-poison $<TARGET_OBJECTS:ep_vu1_images> $<TARGET_OBJECTS:ep_game>)
# Dear ImGui (MIT, runtime/third_party/imgui): the settings menu (overlay.cpp)
add_library(ep_imgui STATIC
    runtime/third_party/imgui/imgui.cpp runtime/third_party/imgui/imgui_draw.cpp
    runtime/third_party/imgui/imgui_tables.cpp runtime/third_party/imgui/imgui_widgets.cpp
    runtime/third_party/imgui/imgui_impl_dx11.cpp runtime/third_party/imgui/imgui_impl_win32.cpp)
target_include_directories(ep_imgui PUBLIC runtime/third_party/imgui)
target_compile_options(ep_imgui PRIVATE -O2 -w -fno-exceptions -fno-rtti)
# the menu gets the controller from host_pad.c (SDL3 or XInput), not ImGui's own XInput
target_compile_definitions(ep_imgui PRIVATE IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)
target_include_directories(ep_runtime PRIVATE runtime/include runtime/src/gs)
target_link_libraries(ep_runtime PUBLIC ep_imgui ep_gs)
target_compile_options(ep_runtime PRIVATE -Wall -Wextra -Wno-unused-parameter
    -fwrapv -fno-strict-aliasing -ffp-contract=off)
# whole archive: the program's entry point and everything else live in the library
target_link_libraries(eternal-poison PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,ep_runtime>" ep_imgui)
# fibers need a big reserve on the main thread too
# -static: libc++ (ImGui) inside the exe; -mwindows: a Windows program, no console
# window (game.log has everything; errors that end it show a message box)
target_link_options(eternal-poison PRIVATE -Wl,--stack,16777216 -static -mwindows)
# The program players see: "Eternal Poison Recomp.exe", with assets/ep_icon.ico as its
# icon (our own artwork: tools/make_icon.py; the package carries it prebuilt, see
# tools/make_package.py).
set_target_properties(eternal-poison PROPERTIES OUTPUT_NAME "Eternal Poison Recomp")
set(EP_ICON "${CMAKE_SOURCE_DIR}/assets/ep_icon.ico")
if(EXISTS "${EP_ICON}")
    enable_language(RC)
    file(WRITE "${CMAKE_BINARY_DIR}/icon.rc" "1 ICON \"${EP_ICON}\"\n")
    target_sources(eternal-poison PRIVATE "${CMAKE_BINARY_DIR}/icon.rc")
endif()
target_link_libraries(eternal-poison PRIVATE xinput ep_gs gdi32 winmm d3d11 dxgi d3dcompiler dxguid dwmapi)

# The launcher at the top of the player package (runtime/launcher/launcher.c): runs the
# setup the first time and after updates, then starts the game. Our own code, shipped
# prebuilt. Its name is GAME_LAUNCHER_EXE in game_info.h.
enable_language(RC)
set(EP_LAUNCHER_RC "${CMAKE_BINARY_DIR}/launcher.rc")
set(EP_LAUNCHER_RC_TEXT "1 24 \"${CMAKE_SOURCE_DIR}/runtime/launcher/launcher.manifest\"\n")
if(EXISTS "${EP_ICON}")
    string(APPEND EP_LAUNCHER_RC_TEXT "1 ICON \"${EP_ICON}\"\n")
endif()
file(WRITE "${EP_LAUNCHER_RC}" "${EP_LAUNCHER_RC_TEXT}")
add_executable(launcher WIN32 runtime/launcher/launcher.c "${EP_LAUNCHER_RC}")
set_source_files_properties("${EP_LAUNCHER_RC}" PROPERTIES OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/runtime/launcher/launcher.manifest")
target_compile_options(launcher PRIVATE -O2 -Wall -Wextra -Wno-missing-field-initializers)
target_link_options(launcher PRIVATE -static -municode)
target_link_libraries(launcher PRIVATE comctl32 comdlg32 shell32 user32)
# the same name as the game it builds (players see one program): its own output folder
set_target_properties(launcher PROPERTIES OUTPUT_NAME "Eternal Poison Recomp"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/launcher")

# the input recorder's round-trip test (tests/pad_record_test.c): run it in an empty folder
add_executable(pad_record_test tests/pad_record_test.c)
target_include_directories(pad_record_test PRIVATE runtime/include runtime/src)
# the controller menu combination kept from the game (tests/pad_combo_test.c)
add_executable(pad_combo_test tests/pad_combo_test.c runtime/src/pad_combo.c)
# the VU0 vector arithmetic against its per-lane reference, bit for bit (tests/vu0_arith_test.c;
# the same compile flags as the translated code)
add_executable(vu0_arith_test tests/vu0_arith_test.c)
target_include_directories(vu0_arith_test PRIVATE runtime/include)
target_compile_options(vu0_arith_test PRIVATE -O2 -fwrapv -fno-strict-aliasing -ffp-contract=off -fno-fast-math)

add_executable(gfxreplay tools/gfxreplay.c runtime/src/gs/vif.c runtime/src/gs/vu1.c runtime/src/gs/gfxrec.c
    runtime/src/frame_prof.c $<TARGET_OBJECTS:ep_vu1_images>)
target_include_directories(gfxreplay PRIVATE runtime/include runtime/src/gs ${EP_GENERATED_DIR})
target_compile_options(gfxreplay PRIVATE -O2 -march=${EP_CPU_LEVEL} -fwrapv -fno-strict-aliasing -ffp-contract=off)
target_link_libraries(gfxreplay PRIVATE ep_gs)

# the runtime's flags (vu1.c is in ep_gs for its processor level); -g: line-level profiling of
# the VU1 interpreter
set_source_files_properties(runtime/src/gs/vu1.c PROPERTIES COMPILE_OPTIONS "-g;-fwrapv;-fno-strict-aliasing")
