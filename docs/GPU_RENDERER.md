# GPU renderer: the PS2 GS on the graphics card

This is the single most important piece for performance in a PS2 static
recompilation, and the part most likely to be reused in the next project.
It explains what the GS is, why the renderer is built this way, how every
part works, how it was verified, what went wrong on the way, and how to port
it to another game step by step. Nothing here is specific to Eternal Poison
except the measurements.

Files:

| file | what |
| --- | --- |
| `runtime/src/gs/gs.c` | GS front end (registers, vertex queue, transfers, CLUT loads), the **software** GS (reference), backend switch `g_gs_backend`, display requests, check mode |
| `runtime/src/gs/gs_mem.c` | local-memory layouts (swizzling) for the software GS |
| `runtime/src/gs/gs_internal.h` | `Vtx`, `Setup` (shared by both GSs), `gs_buf_range` |
| `runtime/src/gs/gs_gpu_mem.c`, `gs_gpu_mem.h` | GS memory on the GPU, shared by the GPU renderers: D3D11 device, `vram` / CLUT / column-table buffers, uploads, CLUT loads, local copies, display textures, CPU sync, shader compile + cache, GPU timing |
| `runtime/src/gs/gs_mem.hlsl` | the shared shader part: memory layouts, reads and writes, the texture lookup (`Tex`, `tex_sample`, `tex_function`, `fog_apply`), `cs_upload`, `cs_copy`, `cs_clut`, `cs_display`; with `GS_PS` defined (pixel shaders) memory is read-only and the writes and kernels are left out |
| `runtime/src/gs/gs_gpu.c` | the exact renderer's drawing, CPU side: primitive records, batching and hazards, binning |
| `runtime/src/gs/gs_gpu.hlsl` | the exact renderer's drawing kernel `cs_draw` (a port of the software GS); compiled after gs_mem.hlsl as one source |
| `runtime/src/gs/gs_hw.c`, `gs_hw.h`, `gs_hw.hlsl` | the hardware renderer on top of this one (`renderer = hardware`; docs/HARDWARE_RENDERER.md section 11) |
| `runtime/src/gs/gs_gpu.h` | the interface gs.c calls |
| `cmake/embed.cmake` | embeds the HLSL sources into the executable |
| `runtime/src/d3d.c` | D3D11 device, swap chain, presenting |
| `runtime/src/gfx.c` | chooses the renderer (`[Video] renderer`), presents each vblank |
| `tools/gsreplay.c` | replays PCSX2 GS dumps through any renderer (`GS_GPU=1|2|3`) |

---

## 1. Background: what has to be emulated

The PS2's Graphics Synthesizer (GS) is a fixed-function rasterizer with 4 MB
of its own memory ("local memory"). Everything lives in that memory: frame
buffers, depth buffers, textures, palettes (CLUTs). The EE/VU1 send it
register writes and vertices through the GIF; it draws points, lines,
triangles and sprites (axis-aligned rectangles) with texture mapping, fog,
alpha/destination-alpha/depth tests and blending.

Properties that make it hard:

- **Swizzled memory.** Pixels are stored in 8 KB pages of 32 blocks of
  columns, with a different arrangement per pixel format (32, 24, 16, 16S,
  8, 4 bit, and Z formats with a block XOR). Games reinterpret the same
  memory in other formats on purpose (draw 16S, read as 8-bit; load a CLUT
  from what was a render target).
- **Render to texture everywhere.** Post effects, shadows, menus and
  transitions draw into memory and read it back as a texture, often in the
  same frame, sometimes from the buffer being drawn (feedback).
- **Integer pipeline.** Colours are 0..255 integers with specific rounding
  (`(a - b) * c >> 7 + d` blending, `>> 7` texture modulation, fog `>> 8`).
- **Ordering.** Primitives affect each other strictly in order.

A software GS (ours: `gs.c`, threaded, bit-exact layouts) is simple to get
right but too slow: 20-30 drawn frames per second here, on 8 threads.

## 2. The choice: emulate the GS on the GPU, don't translate it

There are two ways to use a GPU:

1. **Translation ("hardware renderer", PCSX2's GSdx-HW).** Turn GS
   primitives into GPU draw calls; keep render targets as GPU textures.
   Fast and upscales trivially, but GPU textures do not share memory the
   way GS local memory does, so it needs a *texture cache* that guesses
   which render target a texture read refers to, converts formats, and
   handles partial overlaps. That guessing is where most PS2 graphics bugs
   come from, and every game needs fixes.
2. **Emulation in compute (paraLLEl-GS style).** Keep GS local memory as a
   4 MB GPU buffer with the real layouts, and run the GS pixel pipeline in
   compute shaders, one thread per pixel. There is only one memory, as on
   the PS2, so render-to-texture, format reinterpretation, CLUTs in memory
   and feedback simply work.

This project uses (2). Consequences:

- Correct by construction: the shader is a line-by-line port of the
  software GS, which was already right. The software GS stays the reference,
  and the two can be compared frame by frame.
- No per-game hacks; the result is the same for any PS2 game.
- Upscaling is harder than with translation (section 13).
- Every pixel is drawn by compute threads, so the GPU's rasterizer, depth and blending
  units sit idle. Fine on a strong card; on integrated graphics it is the limit (section 9).
  For this game a translating renderer with a small, known set of cases is being built
  next to this one: docs/HARDWARE_RENDERER.md.

## 3. Overview of the data flow

```
EE / VU1 --GIF--> gs.c front end (registers, vertex queue)
                    |  g_gs_backend: 0 software, 1 GPU, 2 both (check)
                    v
      gs_gpu.c / gs_gpu_mem.c (CPU)       gs_gpu.hlsl / gs_mem.hlsl (GPU)
  primitives -> 96-word records  ----------->  cs_draw    (16x16 tiles)
  host->local transfers           ----------->  cs_upload
  local->local transfers          ----------->  cs_copy
  CLUT loads (TEX0 with CLD)      ----------->  cs_clut    (numbered slots)
  vblank: displayed rectangle     ----------->  cs_display -> RGBA8 texture
                                                     |
                                     d3d.c presents it (no CPU copy)
```

GPU resources (`gs_gpu_mem.c` `gsm_init`; the three draw rings in `gs_gpu.c` `gs_gpu_init`):

| resource | type | contents |
| --- | --- | --- |
| `vram` (u0) | 4 MB raw buffer, UAV | GS local memory, same bytes as `g_gs_vram` |
| `cluts` (u1) | structured uint, 4096 x 512 | CLUT slots (16-bit entries) |
| `display` (u2) | RGBA8 texture x 2 | the shown picture (front/back) |
| `shadow` (t0) | 4 MB raw buffer | snapshot of `vram` for feedback primitives |
| `prims` (t1) | dynamic structured uint ring | primitive records |
| `tiles` (t2) | dynamic uint4 ring | per tile: x, y, first list entry, count |
| `tile_list` (t3) | dynamic uint ring | primitive indices per tile |
| `data` (t4) | dynamic uint ring | upload pixels, CLUT load descriptors |
| `coltab` (t5) | structured uint, 768 | the 8- and 4-bit column tables (a buffer, not shader constants: section 10) |
| `Params` (b0) | constant buffer | ring offsets and kernel parameters |

The dynamic rings are written with `MAP_WRITE_NO_OVERWRITE` (append) and
`MAP_WRITE_DISCARD` when they wrap, so the CPU never waits for the GPU.

## 4. Primitive records

`gs.c` resolves the registers into a `Setup` (frame/Z buffer, tests,
blending, texture, fog, scissor) once per primitive, exactly as for the
software GS. `gs_gpu_prim` turns `Setup` + vertices into a 96-word record:

- words 0-31: the header (`Prim` in the shader): frame/Z buffer, test bits,
  scissor, blend selectors, flags (ABE, PABE, FBA, COLCLAMP, FGE, TME, FST,
  gouraud, shadow, constant Z, big), texture base/width/format/size/mode,
  clamp, TEXA, fog colour, **CLUT slot**, type, pixel bounding box.
- words 32-95 by type:
  - sprite: corners (12.4 fixed point, sorted), texture coordinates at the
    corners (in texels), z, colour, fog, and **1/dx, 1/dy** (see section 7);
  - point: z, colour, texture coordinates, fog (lines are expanded into
    points on the CPU with the software GS's own loop, so they match);
  - triangle: three vertices (x y z r g b a s t q u v f) in drawing order,
    the flat-shading colour, 1/area, and the **edge functions** at the
    bounding-box origin with their per-pixel x and y steps and the top-left
    rule bits. These are computed in 64-bit integers on the CPU; if any value
    over the bounding box could exceed 32 bits the record is flagged "big"
    and stores floats instead (only for enormous triangles).

The bounding box is clipped to the scissor and to 0..2047.

## 5. Drawing: tiles in order

`cs_draw` runs one thread group per 16x16-pixel screen tile and one thread
per pixel. Each thread walks the tile's primitive list in submission order
and runs the full pixel pipeline for primitives that cover it. So **each
pixel sees its primitives in order**, like the GS. The CPU bins each batch:
count primitives per tile, prefix sums, fill lists (`execute`).

Tiles run in any order and in parallel. That is only correct if no
primitive in a batch can observe another primitive's result through memory
other than its own pixel. The CPU therefore cuts batches. It tracks block
ranges (`gs_buf_range`, 256-byte blocks a buffer can touch) read and written
by the batch so far, and calls `execute` before a primitive that would:

| situation | why it is a problem | rule |
| --- | --- | --- |
| textures from memory a previous primitive of the batch writes | the texel may be written by another tile, later | cut |
| writes memory a previous primitive textures from, or a CLUT load read | write-after-read across tiles | cut |
| writes memory another primitive writes with a different base, width or layout | the same bytes are different pixels: different tiles | cut |
| textures from what it writes itself (feedback) | needs the memory *before* the primitive | cut; the next batch starts with a copy of the texture range into `shadow` and the primitive samples `shadow` |

These are the same rules the threaded software GS uses for its workers
(gs.c `submit`), so they were already proven on this game.

Uploads, CLUT loads and copies:

- A batch runs as: `[shadow copy] -> uploads (one dispatch each) -> all CLUT
  loads (one dispatch) -> all primitives (one dispatch)`. Hoisting uploads
  and CLUT loads to the front is only correct when no earlier primitive of
  the batch touched their memory; otherwise they cut the batch.
- **CLUT slots.** A CLUT load can be partial (16 entries at an offset, CSA),
  so the GS's CLUT is a persistent table. Each load creates a new slot: a
  copy of the previous slot plus the loaded entries (`cs_clut`, in order,
  in one thread group). Primitives carry the slot that was current when they
  were submitted. 4096 slots in a ring; a batch holds at most 1000 loads.
- Local-to-local copies (`cs_copy`) are rare and end the batch.

Sub-word writes: 16-, 8- and 4-bit pixels share 32-bit words with pixels of
other threads, so they are written with `InterlockedAnd` + `InterlockedOr`
(clear own bits, set own bits). 32/24-bit pixels own their word.

## 6. Display and presentation

At each vblank `gs.c` asks for the displayed rectangle (PMODE, DISPFB,
DISPLAY registers). `cs_display` reads it from `vram` into an RGBA8 texture,
and `d3d.c` draws that texture to the window (flip-model swap chain,
tearing allowed: the game paces itself on the emulated vblank). Nothing is
copied back to the CPU. `gs_gpu_submit` flushes the D3D11 queue once per
vblank so the GPU starts working without waiting for the driver.

**Late frames.** Eternal Poison only draws its scene if the previous frame's
GS FINISH interrupt has arrived; when the EE runs late (a host hiccup, or
the 8x fast-forward during the logos), it draws only its base layer (here
23 or 43 primitives instead of 45 or 14,000), and flips a black buffer. On a
PS2 that never happens. The GPU display keeps two textures (front/back): a
newly flipped buffer drawn with fewer than 60 % of the previous frame's
primitives is drawn into the back texture and checked; if it is black, the
previous picture stays up (at most four vblanks, so real cuts to black
still appear). The read-back costs a few hundred microseconds and only
happens on those rare frames. `EP_KEEP_BLACK=1` turns this off,
`EP_DISP_DIAG=1` logs every flip (primitives drawn, lit/black, kept).

## 7. Exactness: making two different processors agree to the bit

The goal was bit-identical output to the software GS, so that any difference
in check mode means a bug. Floating point differs between CPU and GPU
unless both sides perform the same IEEE operations in the same order:

- **No FMA contraction.** clang fuses `a * b + c` into one FMA (different
  rounding) when allowed; the GS library is built with `-ffp-contract=off`.
  On the GPU, interpolation is marked `precise`, which forbids reordering
  and fusing.
- **No per-pixel division.** HLSL division is not correctly rounded (up to
  2.5 ulp). Sprites originally computed `(x*16 - x0) / dx` per pixel; a
  texture coordinate landing a hair either side of a texel boundary picked
  a different texel (differences of up to 184 levels). Now 1/dx and 1/dy
  are computed once on the CPU and both sides multiply.
- **Same precision.** Triangles used doubles in the software GS. Both now
  use `b_i = (float)w_i * (float)(1/area)` and single-precision attribute
  sums in the same order; depth is `z0 + round(d1*b1 + d2*b2)` with integer
  differences (exact for any realistic depth range).
- Integer parts (blending, texture functions, fog, tests, layouts) are
  ported as integer code and are exact by nature.

Remaining known differences: perspective-correct texture coordinates divide
`s/q` per pixel (a few pixels off by 1-2 levels in some frames), and "big"
triangles use float edge functions.

Result for Eternal Poison: **2161 consecutive displayed frames from boot
through title, menus and battle (including the attack range) identical**;
PCSX2 dumps: 0 to 86 pixels per frame off by at most 2 levels.

## 8. Verification tools

| switch | where | what |
| --- | --- | --- |
| `EP_GS_GPU_CHECK=1` | game | both renderers; every displayed frame compared; `gpucheck_N_sw.png` / `_gpu.png` when more than 0.1 % differs; `[gs] gpu check` lines in game.log |
| `tools/gs_compare.py` | gsreplay | the regression set (tools/gs_corpus.py) through two renderers: a difference table in ~30 s; `--bisect dump.gs`: the first primitive after which GS memory differs |
| `GS_GPU=1` / `GS_GPU=2` / `GS_GPU=3` | gsreplay | GPU only (timing includes a 4 MB read-back) / both, compared / the hardware renderer |
| `EP_GPU_SERIAL=1` | both | one primitive per batch: if a difference disappears, the batching rules are wrong; if not, the shader is |
| `EP_DISP_DIAG=1` | game | per flip: primitives drawn into the shown buffer, black frames kept |
| `EP_KEEP_BLACK=1` | game | show late black frames (as the game produced them) |
| `[Video] renderer = software` | ini | the reference renderer |

**Our own GS dumps** (2026-12-01): a `gsdump` step in a pad script (or
`EP_GS_DUMP_AT=<vblank>`) writes `gsdump_N.gs` in PCSX2's format: the GS state
(`gs_save_pcsx2_state`, the mirror of the loader), the privileged registers, then
every GIF transfer (recorded in `gif_transfer` through `gif_record_hook`, paths
numbered as PCSX2: VU1 3, VIF 1, GIF DMA 2) and a register block plus vsync marker
per vsync, for `EP_GS_DUMP_FRAMES` vsyncs (default 4). `gsreplay` frame 0 is the
state as captured (identical to a screenshot taken at that moment); later frames
are the recorded drawing. Compare with PCSX2's dump of the same scene with
`GS_DEBUG=2` (primitive lists grouped by setup: what is drawn where). First use:
the shadow pass matched PCSX2's structure, and the dump showed our frame bunching
(a vsync with nothing drawn, then two frames in the next).

Note (2026-12-10): the threaded software GS had a race that changed a few pixels
from run to run (fixed 2026-12-11: 4-bit texture uploads, STATUS); gs_compare.py still
runs it on one thread (`EP_GS_THREADS=0`) as the reference. On one thread it matches this renderer within 2 levels on
all 93 dumps of the regression set.

Method that worked: compare on recorded dumps first (fast, repeatable),
then in the game with a pad script (`EP_PAD_SCRIPT`) through the content;
when a frame differs, look at the difference image (scattered pixels =
arithmetic; whole areas = missing state/ordering), then use
`EP_GPU_SERIAL` to split "batching" from "shader".

## 9. Performance

Ryzen 5 5600, RTX 5070 Ti:

| | software GS (8 threads) | GPU GS |
| --- | --- | --- |
| gsreplay, title frame | 12 ms | 2 ms (incl. 4 MB read-back) |
| gsreplay, battle frame | 14 ms | 3.5 ms |
| game, drawn frames per second (menus / battle) | 20 / 25-30 | 60 / 60 |

Integrated graphics (Ryzen 7 5700U, Radeon Vega 8, 2026-12-10): field ~10 ms of GPU
time per frame, battles 13-20 ms, up to 56 ms with spell effects (`EP_GS_STUDY=1`). The
shader compiled with fxc's optimizer gained ~15% on the RTX and nothing there. This is
the reason for docs/HARDWARE_RENDERER.md.

Where the time goes on the CPU: building records and binning (cheap), one
`Map` per ring per batch, one dispatch per batch plus one per upload. Batch
counts are what to watch if a game is slow: every hazard cut and every
upload is a dispatch.

Shader compilation: fxc with optimization needs **minutes** for this shader
(the switch-heavy pixel pipeline inlined into a loop); without its
optimizer (`D3DCOMPILE_SKIP_OPTIMIZATION`) ~6 s, and the driver optimizes
the bytecode anyway. Compiled kernels are cached in
`shader_cache\<kernel>_<hash of the source>.cso` next to the program, so
only the first start after a shader change pays. The hash covers only the
sources and the profile (not the device), so the player package ships the
cache: tools/make_package.py runs the build's program with
`--compile-shaders <folder>` (every shader of both GPU renderers, no
device; on a laptop the first start otherwise showed a black screen for 11 s).

## 10. Pitfalls met on the way

| symptom | cause | fix |
| --- | --- | --- |
| first start hangs ~4 minutes | fxc optimizing | skip optimization + cache |
| ~200 ms per frame on an integrated AMD GPU (Vega 8), 1 ms on an RTX | `static const` tables indexed at run time, compiled without optimization, become per-thread scratch arrays (`dcl_indexableTemp`): every thread copied 768 entries before drawing | tables in a buffer (`coltab`, t5); check the disassembly (`D3DDisassemble`) for `dcl_indexableTemp` |
| fast boot ended early, wrong timings at boot | shader compile ran at 8x game clock (40 game-s safety limit hit) | start the fast boot after initialisation (the fast boot itself was replaced by a real logo skip, 2026-12-07) |
| screenshots took minutes | a debug path read GS memory per pixel through `gs_debug_read`, each call syncing 4 MB from the GPU | sync once (`gs_flush`), then read `g_gs_vram` |
| black frames every few frames during fast boot, rarely in battle | game runs late and flips an undrawn buffer (not a renderer bug) | keep the previous picture (section 6) |
| HLSL "syntax error near pass" | `pass` is a reserved word (effects) | rename |
| large differences on sprites only | per-pixel division in the shader | reciprocal from the CPU |
| ±1 level differences on 3D | double vs float, FMA | same float operations, `-ffp-contract=off`, `precise` |

## 11. Porting it to another game

The GS is the same in every PS2 game, so this is reusable as is:

1. Bring over the software GS first (`gs.c`, `gs_mem.c`, `gs_internal.h`,
   `gif.c`) and make it correct (see PS2_PORT_PLAYBOOK.md). It is the
   reference; the GPU GS is only as good as it.
2. Copy `gs_gpu_mem.c/.h`, `gs_mem.hlsl`, `gs_gpu.c/.h`, `gs_gpu.hlsl`,
   `cmake/embed.cmake` and the CMake block (embed both shader files, link
   `d3d11 d3dcompiler dxguid`, compile
   the GS library with `-ffp-contract=off`).
3. Keep the hooks in `gs.c`: `g_gs_backend` checks in `submit`, `trx_submit`,
   `trx_start` (copy), `clut_load`, `gs_flush`, `gs_display`,
   `gs_display_request`, `gs_display_lock`, `gs_load_pcsx2_state`.
4. Create the device (`d3d.c`) and call `gs_gpu_init(device, context)`, then
   `gs_set_backend(1)`; present `gs_gpu_display_srv`.
5. Record a few GS dumps in PCSX2 (title, menu, gameplay) and run
   `gsreplay` with `GS_GPU=2` until frames match; then play through the game
   with `EP_GS_GPU_CHECK=1` and a pad script.
6. Check for the late-frame pattern with `EP_DISP_DIAG=1`; adjust the 60 %
   rule if the game's frames vary a lot in primitive count.
7. Never read GPU memory from hot paths; anything that needs `g_gs_vram`
   on the CPU must call `gs_flush` once (it waits for the GPU).

## 12. Porting it to another graphics API (Vulkan, Metal)

Most of the GPU renderer is not Direct3D code. What a new backend replaces,
and what it keeps:

| Part | Lines | API-specific? | For a Vulkan backend |
| --- | --- | --- | --- |
| `gs_mem.hlsl` + `gs_gpu.hlsl`: tiles, rasterization, every GS rule (swizzles, CLUTs, blending, tests) | ~560 | no (HLSL compute) | **keep**: compile with DXC to SPIR-V (`dxc -spirv -T cs_6_0 -fvk-use-dx-layout`); bindings via `[[vk::binding(n)]]` |
| `gs_gpu.c` (~440 lines): primitive records, tile binning, batching/hazard rules | most | little (rings, one dispatch) | **keep** |
| `gs_gpu_mem.c` (~520 lines): buffers, dispatches, staging read-backs, shader compile + cache | all | yes | rewrite: storage buffers, compute pipelines, one command buffer per vblank, a staging buffer for `gs_gpu_to_cpu` / `gs_gpu_display_read` |
| Window swap chain, presenting, scaling viewport, vsync (`d3d.c`) | ~220 | yes | rewrite: VkSwapchain; vsync = MAILBOX (no tearing, never blocks), off = IMMEDIATE |
| `gs.c` hooks, `gfx.c` (display requests, frame skip, fast forward, locking) | - | no | keep |

**The contract a backend implements** (`gs/gs_gpu.h`, `d3d.h`): `gs_gpu_init`,
`gs_gpu_prim`, `gs_gpu_upload`, `gs_gpu_copy`, `gs_gpu_clut`, `gs_gpu_display`,
`gs_gpu_display_srv` (an opaque handle of the display image), `gs_gpu_display_read`,
`gs_gpu_submit`, `gs_gpu_to_cpu`, `gs_gpu_from_cpu`; and for the window
`d3d_init`, `d3d_present_srv`, `d3d_upload_frame`, `d3d_present`, `d3d_device`.
Direct3D objects only cross these as `void *`. A Vulkan backend can keep the
names (they are just "the presenter" and "the GPU GS") or rename them to
`gpu_*` / `present_*`.

**Resources the shaders use** (`gs_mem.hlsl` and `gs_gpu.hlsl`, `register(...)` lines): `vram` (4 MB,
read-write byte-address buffer, also atomics: `InterlockedAnd/Or` for partial
words), `cluts` (read-write), `display` (read-write RGBA8 image), `shadow`
(read-only copy of vram for primitives that read what they draw), `prims`,
`tiles`, `tile_list`, `data`, `coltab` (read-only), and one constant buffer. Entry
points use groups of 16x16, 256 and 512 threads. All of this exists in Vulkan
compute (storage buffers, storage image, push constants or a UBO); nothing
needs graphics pipelines.

**Rules that must survive the port** (they make the GPU bit-identical to the
software GS, section 7): the shader math is `precise` and never divides per
pixel; the C side is compiled with `-ffp-contract=off`; keep DXC from fusing
multiply-adds (`-Gis` / IEEE strictness). One thread owns the API context
(here `g_gpu_lock` in `gfx.c` serialises the feed thread's drawing and the EE
thread's presenting; Vulkan queues need the same: a queue is not thread-safe).

**How to know the port is right:** the software GS is the reference and stays
in the program (`[Video] renderer = software`). Run the new backend with
`EP_GS_GPU_CHECK=1` (both renderers, every displayed frame compared) and a
recorded route (`docs/INPUT_RECORDING.md`: `EP_PAD_SCRIPT=<recording>`) through
title, menus, a battle and the 3D attack view; also `gsreplay` with `GS_GPU=2` on
PCSX2 GS dumps. Zero differing frames is the bar the Direct3D backend met.

## 13. Next steps

- **A hardware renderer for this game** (in progress, docs/HARDWARE_RENDERER.md):
  real draw calls for integrated GPUs, sharing `gs_gpu_mem.c` (GS memory, uploads,
  CLUTs, display) with this renderer, which stays the default and the reference.
- **Upscaling.** Simplest on the hardware renderer (its section 9). For this
  renderer it was studied in docs/UPSCALING_STUDY.md (N x N sample planes,
  plane 0 stays exact; 2x fits, 4x does not). Earlier note:
  Render at N x: give each GS pixel N x N samples. With the
  memory-based design the cleanest way is a second, high-resolution colour
  (and depth) store for render targets alongside `vram`, used when a buffer
  is drawn and displayed, and resolved back into `vram` when a primitive
  textures from it (paraLLEl-GS does super-sampling this way). Needs care
  with feedback effects.
- Fewer dispatches for games with many small uploads (batch uploads like CLUT
  loads, one dispatch for all).
- Linux / Vulkan: see section 12 (paraLLEl-GS is a Vulkan GS of the same kind).
