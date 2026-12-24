# Handheld ports: PS Vita and Anbernic RG35XX H (feasibility notes, 2026-12-24)

Written for a future session that starts this work. Nothing here was built or measured on either
device. The figures from our port are from docs/PERFORMANCE.md; the per-device speed ratios are
estimates and must be measured before any plan rests on them (step 1 below).

## Verdict

- **Neither device can run the port as it is.** The port does not emulate the EE (the recompiled
  game code is cheap), but it still does the console's graphics work in software on the CPU: VIF1 +
  VU1 (feed thread) and the GS front end (GS thread). That work is the limit even on PCs.
- **RG35XX H: a long shot, worth one measurement.** It runs 64-bit Linux, has 4 cores, 1 GB and
  OpenGL ES / Vulkan; its 640x480 screen matches the game's 640x448, so no upscaling. Probably
  30 fps at best in battles, maybe 60 on the map and in menus. It needs the Linux port first
  (an owner goal anyway, goals.md).
- **Vita: not viable without a different design.** About 3x slower again than the H700 and 32-bit;
  its GPU (PowerVR SGX543MP4+, via GXM / vitaGL) has no compute shaders and an OpenGL ES 2-level
  feature set, which our hardware renderer's design does not fit. The Vita's PS2 games (God of War,
  Jak, Sly, Ratchet collections) were remasters rebuilt from their source code by studios, not
  emulation; no PS2 emulator exists for it. A Vita version would mean replacing the VU1/GS path with
  native drawing of the game's own objects (a partial decompilation of its renderer), a project of
  its own.

## The devices

| | PS Vita | Anbernic RG35XX H |
| --- | --- | --- |
| CPU | 4x Cortex-A9 (32-bit ARMv7, NEON), 333 MHz stock, 444 MHz officially, up to 494-500 with plugins (PSVshell, LOLIcon); about 3 cores for apps | Allwinner H700, 4x Cortex-A53 (64-bit ARMv8), 1.5 GHz |
| RAM | 512 MB main + 128 MB video | 1 GB LPDDR4 |
| GPU | PowerVR SGX543MP4+ (GXM; vitaGL gives an OpenGL ES 2-like API) | Mali-G31 MP2, ~650 MHz (OpenGL ES 3.2, Vulkan 1.1 drivers vary by firmware) |
| Screen | 960x544 | 640x480 |
| Software | homebrew (HENkaku etc.), VitaSDK (GCC, arm-vita-eabi) | Linux (stock, Knulli, muOS, ROCKNIX), SDL2/3 |

## What our port needs (measured on PCs, 2026-12-24)

- PS2 memory 32 MB + 4 MB GS memory; the exe is 35 MB; the disc's files 2.6 GB (DATA). Fits both.
- CPU work, desktop cycles per 5 s, recording 17 (docs/PERFORMANCE.md): a battle turn 5.9 G for the
  graphics (feed 3.15 + GS 3.3), the heaviest stretch after an overkill 10 G (5.0 + 5.5). Plus the
  EE's own work (about 11 % of a frame there on the desktop, after the VU0 change).
- Owner's laptop (Ryzen 7 5700U): in the worst frames the feed and GS threads each work 20-22 ms.
- Rough speed ratio, per core, against that laptop (IPC and clock; to be measured): Cortex-A53 at
  1.5 GHz about 6-8x slower, Cortex-A9 at 444 MHz about 20-25x slower. So the worst frames would be
  ~150 ms per graphics thread on the H700 (7 fps) and far beyond on the Vita; an ordinary battle
  turn about a third of that. Map and menu scenes are much lighter (not measured separately yet:
  measure them in step 1).

## What has to change in the code (both devices)

1. **A non-Windows platform layer.** 39 of the runtime's files use Win32 or Direct3D 11: windowing,
   threads, events, WaitOnAddress, timers, file paths, XInput. ROADMAP.md item 3 (Linux) is this
   work; SDL 3 is already in use for controllers.
2. **No x86 intrinsics.** SSE2 in runtime/include/ps2cpu.h (VU0 math, `vu_arith`), gfx.c, gs/gs.c,
   gs/vu1_core.h. Keep the plain-C reference versions (`vu_arith_ref`) as the fallback; NEON later.
   The CMake flags assume x86-64-v3 / SSE4.2 (docs/CPU_LEVELS.md).
3. **128-bit integers.** ps2cpu.h uses `unsigned __int128` for the EE's 128-bit registers. GCC has
   it on 64-bit ARM, not on 32-bit ARM (the Vita): there it needs two 64-bit halves.
4. **A renderer.** The hardware renderer is Direct3D 11 with compute shaders (resolve passes) and
   per-pixel exact-blend shaders (docs/HARDWARE_RENDERER.md). The H700: port it to OpenGL ES 3.2 or
   Vulkan, and check the Mali-G31 can afford it (a few percent of a Vega 8's shader throughput, estimated). The Vita: no compute, so
   the design would have to change (see the verdict).
5. **The generated code is portable C** (108 MB of source, from recomp/codegen.py); it compiles for
   ARM unchanged once ps2cpu.h does. The VU1 images (dist/vu1_images) are compiled programs too.
6. **The packaging.** The player's PC builds the game today (HISTORY: "Player package and launcher",
   option A). On a handheld the build would happen on a PC (a cross-compiling toolchain in the
   package) or, on Linux handhelds, on the device itself (slow: 108 MB of C on 4 A53 cores, likely
   an hour or more). The legal model (the player's own disc) stays the same.

## Where to start (RG35XX H)

1. **Measure before porting the renderer.** Linux/aarch64 build of the runtime with a renderer that
   draws nothing (the GS front end still runs), run on an ARM Linux machine (the device itself, or a
   Raspberry Pi as a stand-in, scaled), replay the usual recordings, read the per-thread times
   (perf lines, "long vblank" lines). That says whether battles can reach 30 fps and the map 60.
2. If it can: the Linux platform layer properly (it is also the Linux goal), then a GLES 3 / Vulkan
   renderer, then the handheld's controls and screen (640x480, native resolution, no shaders).
3. Speed work that helps everywhere: the GS thread's spread-out work, VU1 result reuse and VU1 in
   parallel (docs/ROADMAP.md C), a frame-skip mode (draw every second frame, logic at 60) for weak
   devices.

## Sources

- RG35XX H specifications: Anbernic's product page (https://anbernic.com/en-de/products/rg35xx-h),
  Notebookcheck (https://www.notebookcheck.net/Anbernic-RG35XX-H-Launch-date-pricing-and-full-specifications-confirmed-for-new-retro-gaming-handheld.789003.0.html),
  Retro Catalog (https://retrocatalog.com/retro-handhelds/rg-35xx-h).
- Vita clocks: TweakTown (https://www.tweaktown.com/news/47804/sony-underclocked-ps-vitas-cpu-frequency-444mhz/index.html),
  PSVshell (https://www.gamebrew.org/wiki/PSVshell_Vita), ConsoleMods
  (https://consolemods.org/wiki/Vita:Overclocking_(PSVshell)); memory: Yifan Lu
  (https://yifan.lu/2016/07/28/henkaku-vita-homebrew-for-everyone/).
- General knowledge, not checked in a source this session: the Vita PS2 collections being source
  ports, no Vita PS2 emulator, the A53 / A9 speed ratios, the Mali-G31's and SGX543's feature sets.
