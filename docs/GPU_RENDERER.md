# GPU renderer

How the GS (the PS2's rasterizer) runs on the graphics card, why it is built
this way, and how to reuse it. Nothing here is specific to Eternal Poison
except the measurements.

## Design: the GS in compute shaders, not a "hardware renderer"

Emulators usually translate GS draws into ordinary GPU triangles and keep
render targets as GPU textures. That needs a texture cache that guesses
when memory written as a render target is read back as a texture (in
another format, at another address), which is where most graphical bugs in
PS2 emulation come from.

This port does what paraLLEl-GS does instead: GS local memory is a 4 MB GPU
buffer with the real hardware layouts (swizzled 32/16/8/4-bit formats, Z
block XOR), and compute shaders apply the same pixel pipeline as the
software GS, pixel by pixel. Render-to-texture, CLUTs in memory, format
reinterpretation and feedback effects all work because there is only one
memory, as on the PS2.

- `runtime/src/gs/gs_gpu.hlsl`: the shader. A port of the software GS
  (`gs.c` pixel pipeline, `gs_mem.c` addressing). Kernels: `cs_draw`,
  `cs_upload` (host -> local transfers), `cs_copy` (local -> local),
  `cs_clut` (CLUT loads into numbered slots), `cs_display` (the displayed
  rectangle into an RGBA8 texture the presenter shows directly).
- `runtime/src/gs/gs_gpu.c`: primitive records (96 words: registers,
  vertices, edge functions), batching, binning, D3D11 resources.
- `runtime/src/gs/gs.c`: `g_gs_backend` 0 software, 1 GPU, 2 both
  (comparing). The GIF/register front end is shared.
- `runtime/src/d3d.c`: device, swap chain, presenting.

## Drawing

The screen is cut into 16x16 tiles. A batch of primitives is binned on the
CPU (bounding box -> tiles); `cs_draw` runs one thread group per touched tile,
one thread per pixel, walking the tile's primitives in submission order. So
every pixel sees its primitives in order, like the GS.

Tiles run in any order, so a batch may only contain primitives that cannot
see each other's results through memory other than their own pixel. The CPU
cuts a batch (`execute`) when a primitive

- textures from memory an earlier primitive of the batch wrote,
- writes memory an earlier primitive textured from or a CLUT load read,
- writes memory another primitive of the batch writes with a different
  base, width or layout (aliasing),
- reads what it writes (feedback): then the next batch starts with a copy of
  the texture range into a shadow buffer and the primitive samples that.

Uploads and CLUT loads are hoisted to the start of the batch (uploads, then
all CLUT loads in one dispatch, then the primitives) when nothing earlier in
the batch touched their memory; otherwise they cut it too. CLUT loads go
into a ring of 4096 slots, each starting as a copy of the previous one (GS
loads can be partial); primitives carry their slot number.

16-bit (and 8/4-bit) writes share 32-bit words between pixels of different
threads: they use `InterlockedAnd`/`InterlockedOr`.

Lines are expanded into points on the CPU with the software GS's own loop.

## Exactness

The software GS is the reference, and the two agree bit for bit on almost
everything:

- The GS library is built with `-ffp-contract=off` (no FMA) and the shader
  marks interpolation `precise`: the same IEEE single-precision operations in
  the same order.
- No per-pixel division: sprites multiply by 1/dx and 1/dy computed once on
  the CPU (HLSL division is not exact). Triangles use single-precision
  barycentrics `(float)w * (float)(1/area)` on both sides.
- Remaining difference: perspective texture coordinates divide by q per
  pixel (a few pixels off by 1-2 levels in some frames). Triangles whose
  edge functions do not fit 32 bits use float edges (inexact on their edges).

`EP_GS_GPU_CHECK=1` (game) or `GS_GPU=2` (gsreplay) runs both renderers and
compares every displayed frame, saving `gpucheck_N_sw/_gpu.png` for big
differences. `EP_GPU_SERIAL=1` puts every primitive in its own batch (if a
difference disappears with it, the batching rules are wrong).

Eternal Poison: boot -> title -> menus -> battle (MOVE, attack range):
2161 displayed frames, 0 differences.

## Shader compilation

fxc needs minutes to optimize this shader and ~6 s without optimizing
(`D3DCOMPILE_SKIP_OPTIMIZATION`; the driver optimizes the bytecode anyway).
Compiled kernels are cached in `shader_cache\<entry>_<source hash>.cso` next
to the program, so only the first start after a shader change pays.

## Results (Ryzen 5 5600, RTX 5070 Ti)

| | software GS (8 threads) | GPU GS |
| --- | --- | --- |
| gsreplay, title frame | 12 ms | 2 ms (incl. 4 MB read-back) |
| gsreplay, battle frame | 14 ms | 3.5 ms |
| game, drawn frames per second (menus / battle) | 20 / 25-30 | 60 / 60 |

## Reusing it

The GS is the same on every PS2 game: copy `gs_gpu.c`, `gs_gpu.hlsl`,
`gs_gpu.h`, `cmake/embed.cmake` and the CMake block (embed the shader, link
d3d11/d3dcompiler/dxguid, `-ffp-contract=off`). It needs the software GS's
`Setup`/`Vtx` (gs_internal.h) and the hooks in gs.c (`g_gs_backend`). Get the
software GS right first, then use check mode until every frame matches.

## Next

- Upscaling: render at N x by giving each GS pixel N x N samples (the
  memory layout stays; the display kernel resolves).
- CRT shaders (goals.txt) in the presenter.
- Remove the per-frame `Flush` if it costs latency; measure input lag.
