# Hardware renderer: drawing the PS2's graphics with the PC's own drawing hardware

Design, 2026-12-10. **Status (2026-12-11): steps 1-3 done (sections 11-12), step 4 partly done; "GPU (fast)" matches the exact renderer within 3 levels on the regression set and within 5 on long runs (section 13), and holds 60 fps on the owner's Vega 8 laptop. Not released yet.**
Owner's decisions: the menu labels below; desktop first, the laptop checkpoint later (the laptop
plays today with battle animations off); build the testing tools first (step 1b).

## 1. In short

- **Today.** The game's graphics go through the "exact" GPU renderer (`[Video] renderer =
  gpu`, docs/GPU_RENDERER.md). It is a program that runs on the graphics card and imitates the
  PS2's graphics chip (the GS) pixel by pixel. It matches the PS2 to the bit. However, it does
  not use the parts of a graphics card that are built for drawing: the units that fill
  triangles, test depth and blend colours. A strong card does not notice. An integrated one
  does: on a Radeon Vega 8 laptop, battles take 13-20 ms of GPU time per frame, up to 56 ms
  during spell effects, which means about 30 fps.
- **Proposed.** A third renderer, `[Video] renderer = hardware`. It turns each PS2 draw into
  an ordinary PC draw call, the way PC games draw, so the dedicated hardware does the work.
- **The toggle.** The two renderers we have today stay as they are. The exact GPU renderer
  stays the default until the new one has proven itself; the owner decides when, or whether,
  that changes. Switching is one setting (game.ini or the F1 menu).
- **Expected result.** Several times less GPU time per frame. On the laptop, the battle should
  fit comfortably in 16.7 ms (60 fps). This is checked early, at a fixed checkpoint (section 7,
  step 2), before most of the work is done.
- **Price.** The picture will look the same but will not always be identical to the bit. A few
  pixels can be off by a shade at triangle edges or in texture filtering, as with every
  hardware renderer, PCSX2's included. Our tools measure exactly where and how much.
- **Effort.** About 2.5 to 3.5 weeks of sessions. The field map would be visible on the new
  renderer after the first week.

## 2. Why this is manageable for this game

GPU_RENDERER.md section 2 explains why the exact renderer emulates instead of translating. A
general translating renderer needs a "texture cache" that guesses what the game means whenever
it reads back pixels it has drawn: in another format, partly, through copies, as palettes.
That guessing is where most PS2 graphics bugs come from.

This game does almost none of that. Seven study runs (`EP_GS_STUDY=1`, 2026-12-08 and
2026-12-10) gave the same picture: the owner's laptop battle, the town, the rest area,
Traviata House, battles with the 3D attack, and a new game with the opening movie and character
select, about 78 million draws in all.

| | count |
| --- | --- |
| drawing targets | 3: screen buffers A (`0x0000`) and B (`0x1400`), 32-bit; a 16-bit shadow mask (`0x3200`); one depth buffer (`0x2800`) shared by all three |
| pixels read back in another format | 0 |
| copies inside GS memory | 0 |
| palettes loaded from drawn pixels | 0 |
| read-backs to the CPU | 0 |
| ways the game reads pixels it drew | 3: the shadow mask, 1:1; the "soften" pass, where the screen reads itself one pixel off; a few full-screen pictures of the previous screen (transitions) |
| shapes | triangles and rectangles (sprites) only |
| texture formats | 8- and 4-bit with palettes, 32-bit, 16-bit (movie frames), the 16-bit mask |
| blend modes | about six; alpha tests "≥ 1" and "≠ 0" |

So the new renderer only has to handle a short list of known situations. It also keeps a safe
fallback for anything outside that list (section 4.4).

## 3. The key idea: textures stay in PS2 memory, drawing moves to the PC hardware

The exact renderer keeps the PS2's 4 MB of graphics memory on the GPU, with the real PS2
layouts. Uploads and palette loads already go there, in `cs_upload` and `cs_clut`. The new
renderer **keeps that memory and those uploads unchanged**, and splits the work:

| | exact renderer (today) | hardware renderer |
| --- | --- | --- |
| textures, palettes, uploads | PS2 memory on the GPU | **the same**, shared code |
| filling triangles and rectangles | compute shader, per 16x16 tile, every pixel checks every primitive | **the GPU's rasterizer** |
| depth test | in the shader | **the depth unit** (one depth buffer per PS2 depth buffer) |
| blending | in the shader | **the blending unit**, where the mode allows (4.3) |
| texture lookup | in the shader, from PS2 memory | **in the pixel shader, from PS2 memory**, with the same code |
| render targets | inside PS2 memory | **ordinary GPU textures**, one per PS2 target |
| display | reads PS2 memory | reads the target texture |

Reading textures straight from PS2 memory in the pixel shader means **no texture cache, and no
guessing**. A texture is whatever the PS2 memory holds, exactly as on the console, decoded by
the same HLSL functions the exact renderer uses: layouts, palettes, TEXA, wrap modes, the GS's
own bilinear filter. The only new question is what to do when the game reads pixels it has
*drawn*. That case is the short list in section 2, and section 4.4 covers it.

## 4. How each part works

### 4.1 Draws

- gs.c already hands each primitive to the renderer as a `Setup` (all register state, resolved)
  plus its vertices: `gs_gpu_prim`. The new renderer gets the same call. (As built it sits
  on top of the exact renderer, backend 1, rather than being a backend of its own: section 11.)
- **Vertices.** Each primitive becomes vertices in a buffer:
  - position from the GS's 12.4 fixed point, with the PS2's pixel-centre convention;
  - depth;
  - colour;
  - texture coordinates (STQ or UV);
  - fog;
  - a **primitive index**.

  A sprite becomes two triangles.
- **Per-primitive data.** Everything that is not fixed-function state goes into a small record
  per primitive, a slimmed-down version of today's 96-word records: texture base, width, format,
  size, wrap and palette slot, the texture function, the alpha test, fog colour and so on. The
  pixel shader looks it up by the primitive index. So **changing textures does not need a new
  draw call**. A new draw call is only needed when the fixed-function state changes: target,
  depth mode, blend mode or write mask. Expected: tens to a few hundred draw calls per frame,
  for thousands of primitives.
- **Order.** The GPU keeps primitives in order within and across draw calls on the same target,
  as the GS does.

### 4.2 The pixel shader

It does what the fixed-function units cannot:

- the texture lookup from PS2 memory (point or GS bilinear);
- the texture functions (modulate, decal, highlight), in the GS's integer arithmetic;
- fog;
- the alpha test, as `discard`, with the GS's "alpha fail" variants (keep only colour, only
  depth, or only RGB) as write-mask variants.

It is one shader with branches on per-primitive data. The branches are uniform within a
primitive, so they are cheap.

### 4.3 Blending and depth

- **Depth.** The GS depth buffer (`0x2800`, 16-bit) becomes a GPU depth buffer of the same size
  (D32 float holds 16-bit integers exactly). Depth tests and writes map one to one: always,
  greater-or-equal, greater, depth write on or off.
- **Blending.** The GS blends as `(A - B) * C / 128 + D`, where A, B, D are source colour,
  destination colour or 0, and C is source alpha, destination alpha or a fixed value. 128 means
  1.0. Each mode this game uses maps onto the GPU's blend unit:
  - **"normal" (0101):** `Cs*As + Cd*(1-As)`, with the shader outputting As/128;
  - **"add" (0201):** `Cs*As + Cd`;
  - the subtract modes (2011, 2021), the fixed-alpha modes of the shadow mask (0221, 2021 with
    FIX 128), and the others in the list.

  Where the PS2 allows alpha above 128 (greater than 1.0), fixed-function blending would clamp.
  The shader then pre-multiplies, or, for the rare primitive that cannot be expressed, the
  primitive is drawn with **shader blending**: a copy of the target region is made first, and
  the shader reads it. The study tables say which modes occur. The doc's appendix will list
  each mode with its mapping once it is built.
- **Write masks.** `FBMSK ff000000` (keep alpha) and `ffffffff` (depth only) map to colour
  write masks.
- **Rounding.** The GS truncates (`>> 7`) where the blend unit rounds. Results can differ by 1
  level in places. This is the main source of "not identical to the bit". (As built: a bias
  in the shader makes the blender truncate too, section 13.4.)

### 4.4 Render targets and the memory tracker

- **Targets.** Each PS2 target (base address, width, format) becomes a GPU texture of its
  size:
  - A and B as RGBA8;
  - the shadow mask as a texture that holds the PS2 16-bit format exactly. Its 5-bit channels
    and 1-bit alpha are stored without loss.

  All three share the one depth buffer, as on the PS2.
- **The tracker.** For each 8 KB page of PS2 memory it records who owns the current contents:
  - **memory** (uploaded data), or
  - **target N** (drawn), with format and width.

  `gs_study.c` already keeps exactly these marks; the tracker reuses that code.
- **Reads, in order of how often they happen:**

  | the game reads ... | the renderer does | seen in this game |
  | --- | --- | --- |
  | pages owned by memory | decode from PS2 memory (3) | almost all reads |
  | a target, same format and width, not the one being drawn | sample the target texture directly | the shadow mask (1:1); previous-screen transitions |
  | the target being drawn (feedback) | copy the needed region to a temporary texture, sample that | the soften pass, once per frame |
  | anything else (another format, a partial or offset read, a palette or copy from drawn pages, a CPU read-back) | **fallback:** write the target texture back into PS2 memory in the PS2 layout (a small compute pass, "resolve"), then read from memory as the exact renderer would; and log it once (`hwgs] unexpected ...`) | never so far |

  The fallback keeps rare surprises correct (slower, but right), and the log line tells us
  about them. That matters for parts of the game no study run reached: later chapters,
  bosses, rare spells.
- **Uploads over drawn pages.** The game reuses the mask's memory for textures: it draws the
  mask, then uploads textures over it, tens of thousands of times a minute. An upload simply
  makes those pages "memory" again. Since the mask lives in its own texture here, the two no
  longer overwrite each other. That is harmless: the game never reads the mask after the
  uploads, or the textures after the mask (the study's "reads of drawn pages" are only the 1:1
  mask reads).

### 4.5 Display

- At each vblank the displayed buffer is a target texture: A or B, with PMODE / DISPFB as
  today. The existing display path copies it into the display texture that `d3d.c` presents.
  Widescreen, shader presets, screenshots and the F1 menu are unaffected.
- The "late black frame" rule (GPU_RENDERER.md section 6) moves over unchanged.
- If a display rectangle does not match a known target, it falls back to a resolve, as in 4.4.

### 4.6 Code layout

| file | change |
| --- | --- |
| `gs_gpu_mem.c`, `gs_mem.hlsl` | **done (step 1)**: the memory part (device, memory buffer, uploads, palettes, copies, display, shader cache, GPU timing), shared by both GPU renderers; `gs_gpu.c` / `gs_gpu.hlsl` keep the exact renderer's drawing. The resolve pass comes with step 4. |
| `gs_hw.c`, `gs_hw.h` (new) | **step 2**: the hardware renderer: surfaces (targets, depth), vertex and record buffers, draw-call batching, blend and depth states, the hooks the exact renderer calls (`gs_hw_sync`, ...) |
| `gs_hw.hlsl` (new) | **step 2**: vertex and pixel shaders, the depth-load shader, the load / write-back kernels. The texture lookup moved into gs_mem.hlsl (`Tex`, `tex_sample`, `tex_function`, `fog_apply`), used by both renderers; with `GS_PS` defined, GS memory is read-only there |
| `gs_gpu.c` | **step 2**: `gs_gpu_set_hw`; each entry point calls the hardware renderer's hook first (section 11) |
| `gfx.c`, `overlay.cpp`, `config.c` | **step 2**: `renderer = hardware`; the third choice in the Renderer list |
| `tools/gsreplay.c` | **step 2**: `GS_GPU=3`; tools/gs_compare.py `--a 1 --b 3` compares it with the exact renderer |

## 5. The setting

- **game.ini:** `[Video] renderer = gpu | software | hardware`; the default was `gpu` until
  2026-12-11, then `hardware` (owner, after the final check on the recordings).
- **F1 menu,** under Performance → Renderer. Suggested labels (owner's choice):
  - "GPU (exact)" for `gpu`;
  - "GPU (fast)" for `hardware`;
  - "Software (CPU)" for `software`.
- **Read at start.** Like today, the renderer is chosen when the game starts; the menu says a
  restart applies it.
- **If it fails.** If the hardware renderer cannot start, for example because a shader does not
  compile on some driver, the game falls back to the exact renderer and says so in game.log.

## 6. How it is checked

The exact renderer is the reference. Nothing is judged by eye alone.

1. **Recorded frames.** `tools/gs_compare.py --a 1 --b 3` replays the regression set
   (`tools/gs_corpus.py`: 88 dumps from the scripted routes, plus PCSX2's) through both renderers
   and compares them, frame by frame (`--bisect` names the first primitive that differs):
   - pixels differing by more than 2 levels;
   - pixels differing by more than 16 levels;
   - a difference image.

   The bar: scattered small differences (edges, rounding) are fine; **areas** that differ are
   bugs.
2. **Scripted routes.** The test scripts (town, rest area, Traviata, battles with the 3D attack,
   new game and movie) in the game with the new renderer: watchdog verdicts, screenshots to look
   at, and the fallback log. (Screenshots of two separate runs do not line up frame for frame
   until the deterministic runs exist; the dump set is the exact comparison.)
3. **The fallback log.** Every run reports any `hwgs] unexpected` line, meaning something
   outside the known list happened.
4. **Speed.** `EP_GS_STUDY=1` GPU times on the RTX and, at the checkpoint and at the end, on the
   owner's laptop.

## 7. Plan

| step | work | days | shows |
| --- | --- | --- | --- |
| 1 | split `gs_gpu.c` (memory part / exact drawing part); exact renderer unchanged (gsreplay identical). **Done 2026-12-10**: `gs_gpu_mem.c` + `gs_mem.hlsl`, 20 dump frames byte-identical | 1 | nothing visible: groundwork |
| 1b | tools: a GS regression set (one dump per pattern, one command, a difference table between two renderers), a first-differing-draw finder in gsreplay. **Done 2026-12-10**: tools/gs_corpus.py, tools/gs_compare.py (`--bisect`), EP_GS_GPU_CHECK fixed (route screenshots dropped: runs are not frame-exact) | 1 | faster, surer steps 2-6 |
| 2 | hardware backend basics: targets, depth, vertices, records, texture lookup from memory, the common blend modes; display; the setting. **Working 2026-12-10** (section 11): the whole regression set without differing areas, 98 % of primitives on the new path | 4 | **the field map and town on the new renderer**. Checkpoint: GPU time on the desktop against the exact renderer (done: about equal, both under 1 ms); the owner's laptop run next (owner, 2026-12-10) |
| 3 | the whole pixel pipeline: all texture functions, alpha-fail modes, fog, every blend mode in the tables (shader blending where needed), write masks. **Mostly done 2026-12-10** (section 12): DATE, every blend form (shader blending), 16-bit frames; no primitive of the scripted routes falls back. Left: alpha-fail modes other than KEEP, frame masks other than 0 / ff000000 / ffffffff, points and lines (none seen) | 3 | menus, UI, fades, movies |
| 4 | tracker and drawn-pixel reads: shadow mask, soften pass, transitions; the resolve fallback and its log line. **Partly done 2026-12-10** (section 12): the shadow mask and the soften pass on the new path, no reloads; textures still read from GS memory (a write-back first), about 3 write-backs per frame | 3 | battle shadows, the soften filter, screen transitions |
| 5 | display details: late black frames, screenshots, test tools on the new backend | 1 | |
| 6 | the scripted routes on both renderers; fix what shows up; the owner's laptop test. **In progress 2026-12-11** (section 13): exact triangles, truncating blends, texture alpha above 128, long-run drift; laptop runs of test.3 hold 60 fps | 3-4 | the go / no-go for offering it |
| 7 | docs: this file finalised, GPU_RENDERER.md, README (players), playbook | 0.5 | |

Total about 16-19 days of sessions. Everything up to step 6 stays behind the setting; the
default does not change.

## 8. Risks

| risk | what it would look like | answer |
| --- | --- | --- |
| pixel-centre and edge rules differ from the GS | thin gaps or one-pixel overlaps between 2D strips, UI edges shifted by a pixel | the GS's rules are known (top-left fill, integer centres); vertices are offset accordingly; the comparisons find any rest |
| blend rounding, alpha above 128 | shades off by 1-2 levels; rarely a wrong brightness | shader blending for the modes fixed-function cannot do exactly |
| the shadow mask's 16-bit format | wrong shadow darkness | stored exactly (4.4); compared against the exact renderer in battle scenes |
| texture lookup in the shader is slower than expected on weak GPUs | less gain than hoped | measured at the step 2 checkpoint; plan B is a cache of decoded textures for the busiest textures (uploads tell exactly when they change, so it needs no guessing) |
| effects no study run reached (later chapters, rare spells) | a missing or wrong effect | the resolve fallback keeps it correct and logs it; the owner can switch to the exact renderer at any time |
| different drivers (AMD, NVIDIA, Intel) | an effect that differs on one vendor | only basic D3D11 features (no exotic extensions); test on the RTX and the laptop's Vega 8 |

## 9. What it makes easier later

- **Higher-resolution rendering.** Targets and depth simply become 2x or 3x bigger, and the
  vertices scale. The 1:1 effects (mask, soften) read the same-size textures. That is much less
  work than the "sample planes" plan in UPSCALING_STUDY.md, and it costs far less GPU time,
  which matters on the laptop. Texture lookups stay native, from memory.
- **Lower CPU and GPU cost overall,** which helps the low-end goal and battery life on
  laptops.

## 10. Questions for the owner

Answered 2026-12-10: the menu labels "GPU (exact)" / "GPU (fast)" / "Software (CPU)" (may be
renamed later); the laptop checkpoint waits until later, desktop first.

## 11. As built: step 2 (2026-12-10)

Where the build differs from the plan above, and what was learnt.

**Structure.** The hardware renderer is not a separate backend. It sits on top of the exact
renderer (`g_gs_backend = 1`, plus `gs_gpu_set_hw(1)`), which keeps uploads, CLUT loads,
local copies, the display and **every primitive the new path does not support**. So the
picture is right from day one, and cases move to the fast path one at a time. A primitive goes
to the exact renderer, and is counted by reason, when it is a point or line, draws into a
16-bit frame, uses a Z32 depth buffer, a frame mask other than 0 / ff000000 / ffffffff, DATE,
an alpha-fail mode other than KEEP, a blend that does not fit (below), a frame wider or taller
than 1024, or reads a texture from its own frame or depth buffer. The counts go to game.log
about every 10 seconds (`[gs] hardware renderer: N primitives drawn, M by the exact renderer
(reasons); loads, write-backs, batches, draw calls`); gsreplay prints them at the end.

**Surfaces instead of a page tracker.** A frame or depth buffer drawn by the new path is a
"surface": base, width, format, rows in use, and a 1024x1024 texture (RGBA8, or D32 for depth,
the GS depth value / 2^24, exact for 16- and 24-bit depth). GS memory and the texture can each
be the newer copy:

- before the new path draws to a surface, it loads it from GS memory if memory changed since,
  and other surfaces over the same memory are written back and marked stale;
- before the exact renderer reads or writes memory under a surface (its primitives, uploads,
  CLUT loads, copies, the display, a CPU read-back), the surface is written back (a compute
  pass, only the rectangle drawn since the last write-back); after a write it is reloaded
  before the next draw;
- a texture read from a surface's memory writes the surface back first.

**Order.** The new path queues its draws; the exact renderer queues its own work. A flush runs
the exact renderer's queue first, then the draws. Work queued after a draw can only overtake
it where they touch different memory: draws write only their textures, and a write to memory
a queued draw reads as a texture flushes first.

**Draws.** One vertex buffer and one record buffer per batch; a new draw call only when the
target, depth buffer, blend state, depth state, write mask or scissor changes (in the regression
set: 747 draw calls for 264,640 primitives). The record holds what the pixel shader needs
(texture registers, CLUT slot, texture function, fog colour, alpha test, FIX); identical
consecutive records are shared. Triangles interpolate in hardware (noperspective, STQ divided
per pixel). Sprites compute their texture coordinates in the pixel shader from the pixel
position, with the exact renderer's formula: hardware interpolation can land a hair below a
texel edge and take the neighbour. Flat colour comes from a nointerpolation copy.

**Blending.** The GS's `(A - B) * C / 128 + D` maps onto Direct3D blending with dual-source
blending: the pixel shader's second output carries C / 128 as F. Supported: every (A, B, D) that
is `x*F op y*G` with x, y in {Cs, Cd}: (Cs-Cd)F+Cd, (Cs-Cd)F, CsF+Cd, CsF, (Cd-Cs)F+Cs, (Cd-Cs)F,
CdF+Cs, CdF, Cs-CsF, Cd-CsF, Cs-CdF, Cd-CdF, and A = B. Not (yet): C = destination alpha, FIX
above 128, PABE, COLCLAMP off, and the forms with 2Cs or 2Cd. As above 128 clamps to 1.0 in
the blender (a known difference).

**Lessons.**

- **`SV_VertexID` and a buffer indexed by it did not work across draw calls.** Every draw
  after the first in a batch read the first draw's vertices (on the desktop's driver, so the
  second draw of a batch silently drew the wrong primitive). A real vertex buffer with an input
  layout fixed it. The symptom pointed elsewhere at first: a write mask seemed to stop
  drawing, because it was what split the batch into two draw calls.
- **Matching frames can hide a broken renderer.** The first comparison was identical on 78 of
  93 dumps while no draw call wrote anything: the dumps start with the previous frame in GS
  memory, and a static menu redraws the same picture. A check that forces a visible change
  (all sprites red) settled it. Compare against a renderer that is known to draw, and check
  that the new one changes memory at all.
- **The driver compiles the pixel shader at the first draw** of each new state combination. The
  first in-game run had one 1.2-second stall when the battle began; later runs none (the
  driver's own shader cache). To do: warm the states up at start, or compile the pixel shader
  with optimisation.
- The Direct3D debug layer (`EP_D3D_DEBUG=1`, gsreplay's own device; messages to the log) needs
  the Windows optional feature "Graphics Tools", which is not installed on the desktop.

**Results (desktop).** The regression set (93 dumps, 196 frames) against the exact renderer:
no differing areas; 10,759 pixels differ by more than 2 levels and 135 by more than 16, all
scattered (triangle edges, depth and colour interpolation). The ws_battle route: ok, the
pictures look right. GPU time per vblank on the RTX: 0.54 ms against 0.56 ms for the exact
renderer (both small there); the heaviest battle seconds have clearly fewer frames above
1 ms. The real test is the Vega 8 laptop.

## 12. As built: step 3 (2026-12-10)

What still went to the exact renderer after step 2, measured on the laptop (per 10 s of
battle): DATE sprites (up to 17,000), the 16-bit shadow mask (5,000; 80,000 in the 3D attack
view), the blend that reads it (5,000) and the soften pass (500). Each one costs more than its
own drawing: the surface is written back first and loaded again before the next draw. That
syncing, about 4 loads and 8 write-backs per frame, was most of the remaining cost. Now:

- **Feedback (the soften pass).** Textures are read from GS memory, and a surface read as a
  texture is written back first, so a primitive that samples its own target already sees the
  picture from before it, as the exact renderer's snapshot does. The restriction is gone. The
  pass is blended by the shader (below): the blender's rounding would otherwise show over the
  whole picture (1-3 levels).
- **The target snapshot.** A copy of one colour surface (`snap_need`) that the pixel shader
  reads for the destination: DATE, C = destination alpha, shader blending. It matches the
  surface outside two rectangles (colour and alpha drawn since it was taken); a primitive whose
  box meets the one it needs flushes the batch and copies them again. DATE sprites that leave
  alpha alone share one copy. Counted as "target copies" in the log line.
- **Exact blends in the shader ("pre").** When A and B are Cs or 0, the shader computes
  `(A - B) * C >> 7` in the GS's integer arithmetic and the blender only adds it to Cd or
  takes it from Cd (ONE/ONE add or reverse subtract), or nothing when D is not Cd. Exact for
  any C, including FIX above 128 and destination alpha, and with COLCLAMP off when D is not Cd.
- **Shader blending.** Every other form the blender cannot do (C = destination alpha with Cd in
  the sum, PABE, 2Cs and 2Cd forms, COLCLAMP off) is blended entirely by the shader from the
  snapshot. So is a Cd*As form whose As can exceed 128 (the blender clamps its factor to 1.0).
  The renderer cannot cheaply know a texture's alpha (CLUTs live on the GPU), so the bound
  assumes texture alpha up to 0x80, the PS2 convention: As exceeds 128 only through the vertex
  alpha (modulate) or highlight's sum.
- **16-bit frames: the shadow mask.** Faces add and subtract a colour into a 16-bit target with
  COLCLAMP off: a count that wraps. The surface is a float texture holding `c << 3` per channel;
  the shader rounds an amount added down and one subtracted up to a multiple of 8; the blender
  sums without clamping (exact in float); the write-back takes the sum modulo 256 and packs
  5:5:5:1. That is the GS's result exactly (`((Cd +- x) & 255) >> 3`). A clamped sum, DATE or
  shader blending on a 16-bit target goes to the exact renderer (none seen).
- **Lazy loads.** Every frame the game uploads textures over the mask's memory, then clears the
  mask with ten opaque strips. A stale surface is no longer loaded before an opaque fill (a
  sprite writing every pixel of its rectangle, all channels, reading nothing): the filled
  rectangle grows, and the first draw that keeps older pixels loads only the rest, or nothing.
  Counted as "loads (N not needed)".

**Results.** Regression set against the exact renderer: no areas; 11,353 pixels > 2 levels
and 151 > 16 (step 2: 10,759 and 135, while 1-2 % of primitives still went to the exact
renderer). The additions are the blob shadows under units (DATE sprites with As up to 128 on
the blender: GS truncation against the blender's rounding, a few layers, up to 3 levels) and
triangle edges of the DATE glow under the selected unit. Every scripted route: no primitive
falls back, no errors. Per 10 s of the ws_battle route: loads 1,000-1,950 -> 0, write-backs
2,000-3,600 -> 1,550-2,100, target copies 1,000-3,900 (each one flushes a batch). GPU time per
vblank on the desktop (RTX, EP_GS_STUDY): 0.43 ms average against 0.59 for the exact renderer
(step 2: 0.57); the worst 3D-attack frame 6.3 ms against 9.2.

**Laptop (Vega 8, owner's run, 2026-12-10, normal speed, same route).** GS busy per vblank,
fast against exact: title 3.0 / 5.9 ms; field 4.8 / 8.9-10.3; 2D battle 3.7-3.9 / 6.4-7.6;
3D attack 4.2-5.7 (max 8.3) / 10.0-15.1 (max 28.6, then 40.3). Whole run 4.26 / 8.79 ms.
With fast the 3D attack held 60 fps with no hitch lines; with exact it logged dozens of
25-60 ms frames (present waiting on the GPU). Zero fallbacks, zero loads, about 3.5
write-backs per vblank, target copies up to ~4,200 per 10 s in the 3D attack. The first
start on the laptop compiled shaders for 11.4 s (exact renderer 10.7 s, fast 0.7 s); the
second start took 47 ms (driver cache).

**Lessons.**

- **A fallback can hide a difference.** The DATE glow under the selected unit has vertex alpha
  255, so As reaches 255; while DATE went to the exact renderer, the blender's clamp of As to
  1.0 never met it. Moving DATE over showed it at once (1,200 pixels off by more than 16). When
  a path takes over primitives, check what else they use.
- **An A/B switch per change** (a temporary environment variable that turns each new path off)
  attributed the differences in minutes: run the set with each off and compare per dump. With
  all of them off it reproduced the step-2 numbers exactly, which also showed the switch was
  faithful.
- **Check the surface itself, not only the picture.** The shadow mask was compared in GS memory
  just before the soften pass reads it: non-trivial (7 values, including wrapped counts), and
  146 of 573,440 bytes differing (triangle edges).
- `GS_HW_DEBUG=1` (gsreplay or the game's stderr): each fallback with its reason and state, and
  each primitive that reads the target snapshot.


## 13. As built: matching the exact renderer (2026-12-11)

The owner's decision (2026-12-11): before "GPU (fast)" gets more features, show that it draws
what the exact renderer draws, measured on the owner's own playthrough recordings
(`tools/gs_corpus.py --recording`). The comparisons after step 3 showed no wrong areas but many
scattered pixels, and one real fault on screen: on the battle-intro "Victory / Vanquish All
Enemies" screen of recording_16, 6,201 pixels were 3-6 levels brighter on fast. This round of
work took the differences apart one cause at a time. The steps were agreed with the owner
("go ahead with these 4 steps"):

| step | cause of the differences | fix |
| --- | --- | --- |
| 1 | the rasterizer interpolates colour, depth, fog and texture coordinates a little differently from the GS's integer set-up | the pixel shader recomputes every triangle value from the exact renderer's own set-up |
| 2 | the rasterizer's edge rule could cover a slightly different set of pixels | a check (`GS_HW_BBOX`) showed it already matches; no change needed |
| 3 | small differences that feed back from frame to frame (afterimages, the soften pass) might grow over a long scene | long dumps (240 frames each) and a drift figure in tools/gs_compare.py |
| 4 | the GS truncates the blend; the blender rounds to nearest. Texture alpha above 128 was assumed impossible | a bias in the shader for the common blend forms; a record of the alpha each texture can have |

### 13.1 Exact triangles (step 1)

**What was wrong.** Through step 3 a triangle's values were interpolated by the GPU's
rasterizer (noperspective attributes). The exact renderer instead computes integer edge
functions from the GS's 12.4 fixed-point vertices and takes every value from the same
barycentric weights (gs_gpu.hlsl `draw_triangle`). The two agree to the last bit or two. That
is enough to matter: a texture coordinate a hair below a texel edge samples the neighbour, a
depth value one step off flips a depth test, and a colour of 127.999 truncates to 127.

**What it does now.** Every triangle carries the exact renderer's set-up, and the pixel shader
repeats that renderer's arithmetic. The rasterizer only decides which pixels to visit.

- `gs_gpu_tri_setup(S, v, P, box, flags)` in gs_gpu.c is the exact renderer's triangle
  set-up, moved out of its drawing code into a function so that both renderers use the same
  code. It returns 0 for a triangle that has no pixels (zero area). Flag 512 is "depth is the
  same everywhere" (`F_ZCONST`); 1024 is "the edge functions do not fit in 32-bit integers"
  (`F_BIG`, float edge functions).
- gs_hw.c writes a **triangle record** of `TRI_WORDS` = 40 words per triangle into a second
  ring buffer (`r_tris`, shader slot t4; `hw_tri_base` in the constant buffer, where `hw_pad`
  was). Up to `MAX_TRIS` = 16,384 triangles per batch; a full batch is flushed.

  | words | contents |
  | --- | --- |
  | 0-1 | origin of the pixel box (integer pixels) |
  | 2-4 | the three edge functions at the origin |
  | 5-7 | their steps per pixel in x |
  | 8-10 | their steps per pixel in y (integers; floats with T_BIG) |
  | 11 | 1 / area (float) |
  | 12 | top-left rule bits 0-2, T_BIG 8, T_ZCONST 16, T_Z16 32 (a 16-bit depth buffer) |
  | 13-39 | per vertex, in the set-up's order, 9 words: z, r, g, b, a, s (or u), t (or v), q (1.0 with u, v), fog |

  Each vertex's `sx.x` holds the triangle's index in the batch.
- In the pixel shader (`H_TRI`):
  - **Coverage.** The edge functions at the pixel, with the GS's top-left rule; `discard`
    when outside. The rasterizer may visit a pixel the GS does not draw, but it never decides
    alone.
  - **Colour** (gouraud). `v0 * b0 + v1 * b1 + v2 * b2` per channel, in the exact renderer's
    order, as `precise` (the compiler must not reorder or fuse it).
  - **Depth.** Only when it matters (`H_ZOUT`: depth tested or written). It is the integer
    depth of vertex 0 plus the rounded interpolated difference, clamped to 16 or 24 bits, and
    written as `SV_Depth` = z / 2^24, exact in a 32-bit float. Writing SV_Depth turns off the
    GPU's early depth test for those draws; the cost is in the numbers below.
  - **Fog** and **texture coordinates** (STQ, or UV) from the same weights; the STQ divide is
    `precise` as well.
- Sprites keep their own path (section 11): their texture coordinates already used the exact
  renderer's formula.

**Result.** On the regression set, pixels more than 2 levels off went from about 18,300 to
1,965, and pixels more than 16 levels off from 188 to 0. GPU time on the regression set rose
3.5 %.

### 13.2 Exact edges (step 2)

The question was whether the rasterizer's own edge rule ever leaves out a pixel that the GS
draws. If it did, coverage in the shader could not add it back. `GS_HW_BBOX=1` is a check
mode: each triangle is drawn as its whole pixel box (two triangles), so the shader's edge
test alone decides coverage. The pictures were identical to the normal path on every frame:
184 of 184 on the regression set and 20 of 20 on the PCSX2 dumps. So the rasterizer covers
every pixel the GS draws, and no vertex snapping is needed. The check mode stays for future
changes (it is slow: every triangle shades its whole box).

### 13.3 Long runs and drift (step 3)

A regression dump holds 2-4 frames. Some effects read the previous frame (afterimages, the
soften pass, transitions), so a one-level difference could build up over a few hundred frames
and never show in a short dump. `tools/gs_corpus.py --frames 240` writes long dumps of the
scripted routes into build/gs_long (ws_battle_00-04, ws_town_00-17; about 2 GB; game data, kept
out of the regression set and out of git). For any dump of 8 frames or more, tools/gs_compare.py
adds a **drift** column: pixels > 2 per frame in the first quarter of the frames and in the
last quarter, flagged `GROWS` when the last is more than twice the first plus 20.
`--bisect --upto N` compares after N primitives instead of at the end, for a difference that
is later drawn over.

The long dumps found the damage-splash fault (13.5).

### 13.4 Truncating blends (step 4)

The GS blends `((A - B) * C >> 7) + D`: the product is truncated (rounded down). The GPU's
blend unit computes in floats and rounds the result to nearest. For "normal" alpha blending
the GPU's result was half a level too high on average, often one level. Layered effects add
these up: the Victory screen's fade (6,201 pixels 3-6 levels too bright) was this.

The fraction of `(A - B) * C / 128` is always a multiple of 1/128. So if the shader gives the
blender a term that is (0.5 - 1/256) levels smaller, rounding to nearest lands exactly where
truncation would. The four common forms get their own blend states, `BM_FLOOR` + 0..3, with
flag `H_FLOOR`:

| BM_FLOOR + | GS form | the shader outputs | blender |
| --- | --- | --- | --- |
| 0 | (Cs - Cd) F + Cd ("normal") | Cs F - δ | ONE, INV_SRC1_ALPHA, add |
| 1 | Cs F + Cd ("add") | Cs F - δ | ONE, ONE, add |
| 2 | Cd - Cs F ("subtract") | Cs F + δ | ONE, ONE, reverse subtract |
| 3 | (Cd - Cs) F + Cs | Cs (1 - F) - δ | ONE, SRC1_ALPHA, add |

δ = 0.5 - 1/256 levels; F = C / 128 from the second output, as before.

Limits:

- **The clamp case.** The shader's term cannot go below 0. When Cs F is smaller than δ (a dark
  colour at low alpha), the term clamps to 0, and the result can be one level above the GS.
  That is at most the error there was before. Over a long scene it can add up where an effect
  feeds back: ws_town_05 shows drift 7 -> 407 pixels per frame (`GROWS`), all within 5 levels.
  Bisected to this case. Left as it is: the alternative, shader blending from a snapshot,
  costs a target copy per batch.
- **Not on 16-bit targets** (the shadow mask has its own exact sum: section 12), and not with
  `GS_HW_NO_FLOOR=1` (the blender's own rounding, for A/B checks).
- The exact "pre" blends and shader blending (section 12) were already exact and are unchanged.

### 13.5 Texture alpha above 128 (step 4)

**What was wrong.** On the PS2, alpha 128 means 1.0, and textures normally stay at or below
128. The GS still accepts up to 255. The blend unit clamps its factor to 1.0, so a blend whose
source alpha exceeds 128 must be done in the shader (section 12). Through step 3, the renderer
assumed texture alpha never exceeds 128, because it had no cheap way to know a texture's alpha
(palettes live on the GPU). The long dumps showed the assumption is wrong for this game: the
**damage splash** in the 3D attack view uses texture alpha above 128, and fast drew it too
faint. It was a real fault from step 3 onwards, not a new one.

Simply assuming 255 for every texture was correct but doubled the GPU time, because almost
every textured blend then went to shader blending, with a target copy each.

**What it does now: an alpha shadow.** Every upload passes through the CPU, so the CPU can
record the alpha the data holds:

- `g_ash`: one byte per 32-bit word of GS memory, the word's alpha byte; `g_bmax`: the largest
  per 64-word block. Built from GS memory at start and after a reset (`alpha_from_vram`).
- **Uploads** (`gs_hw_upload_alpha`, called from gs_gpu.c): PSMCT32 writes the real alpha
  bytes; PSMCT24 leaves them alone; any other format marks the blocks unknown (255).
- **Copies** inside GS memory (`gs_hw_copy_alpha`): 32-bit to 32-bit carries the source's
  largest alpha; anything else is unknown.
- **Draws.** Drawn pixels live on the GPU, so each surface keeps `amax`, the largest alpha
  drawn to it: the primitive's alpha bound, +128 with FBA, 255 on 16-bit targets, 0 for CT24;
  255 for depth buffers other than Z24. When a surface's memory is given to another surface,
  its amax is merged into the shadow (`alpha_merge`). A primitive drawn by the exact renderer
  (a fallback) marks its target unknown (`gs_hw_mark_unknown`).
- **Palettes** (`gs_hw_clut_alpha`): a CLUT load takes the largest alpha of the words it reads
  (CSM1, 32-bit: 16 x 16, or 8 x 2 for 16 entries), together with any surface drawn there.
  `g_cmax` keeps it per 16 entries (`csa`). CSM2 and 16-bit palettes count as unknown or take
  TEXA.
- `tex_alpha_max(S)`: 32-bit textures take the shadow's largest alpha over their blocks (cached
  until the shadow changes, `g_agen`); palette textures take the CLUT's; 24-bit takes TA0;
  16-bit takes the larger of TA0 and TA1.
- `alpha_bound` now uses that: modulate `(At * Af) >> 7`, highlight `At + Af`, decal and
  highlight 2 `At`. A primitive whose bound exceeds 128 uses shader blending.

The shadow can only be too high, never too low (unknown counts as 255), so it is safe. When it
is too high, the only cost is speed.

`GS_HW_ALPHALOG=1` logs each kind of primitive that needed shader blending for alpha above 128
once to game.log (texture, formats, palette, texture function, the bound). `GS_HW_DEBUG=1`
prints every one on stderr.

### 13.6 Results

**Accuracy** (exact renderer against fast, `tools/gs_compare.py --a 1 --b 3`):

| set | before (step 3) | now |
| --- | --- | --- |
| regression set: 97 dumps, 204 frames, including the owner's recording_16 | ~18,300 pixels > 2, 188 > 16 | **187 > 2, 0 > 16**, no areas; largest difference 3 levels |
| the Victory screen (recording_16) | 6,201 pixels 3-6 levels too bright | 17, 10 and 2 pixels > 2 in its three dumps, max 3 |
| the owner's recordings 0-8 (2026-12-11, final check): 40 dumps, 80 frames | - | **177 > 2, 0 > 16**, no areas; largest 4 levels (recording_0 and _3/_4 menus: 10-30 pixels a frame, max 3) |
| long dumps: 23, 5,496 frames | - | **63,330 > 2, 0 > 16**, no areas; largest 5 levels; only ws_town_05 grows (13.4) |

The 3D attack, frame by frame (long dumps ws_battle_01-03, including Aero I): the largest
difference is 3-4 levels, and in most frames no pixel is more than 2 levels off. Side-by-side
screenshots of the lightning pillar and the hit flash (2026-12-11) were identical to the eye
(largest difference 1 and 2).

**Speed.** On the desktop, triangles cost 3.5 % more GPU time on the regression set (13.1). The
alpha shadow sends real alpha-above-128 blends to shader blending, so target copies on the
ws_battle route rose from 4,034 / 3,506 to 10,064 / 6,700 per 10 s.

**Laptop** (Vega 8, owner's runs of test build 1.0.0-beta.3-test.3, 2026-12-11). GS busy per
vblank:

| | fast | exact |
| --- | --- | --- |
| the whole run | 3.6-8.5 ms average | |
| the 3D attack | 6.6-8.5 ms average, worst 13 ms, 0 frames over 24 ms | 12-14 ms average, worst 44 ms, 57 frames over 24 ms (about 40 stutters) |

Owner: "Steady 60FPS and able to speed up the game very well." The shipped shader cache
loaded in 47 + 94 ms; nothing was compiled at the first start. One 231 ms pause on the very
first frame, and slow disc reads during loading, remain on fast. Fast now costs more than at
step 3 (4.2-5.7 ms in the attack), mostly from the shader blends the damage splash really
needs, but it stays well inside 16.7 ms.

### 13.8 Where the GPU time goes (2026-12-11)

Measured before starting the "textures from drawn surfaces, fewer target copies" step: each
timed GPU batch now carries a kind (gs_gpu_mem.h `GSM_TQ_*`; EP_GS_STUDY prints the totals at
exit, gsreplay `GS_TIME=1` too). Desktop (RTX), scripted routes at 8x, ms per vblank:

| route | GS total | GS memory work (uploads, CLUTs) | hardware draws | write-backs | target copies |
| --- | --- | --- | --- | --- | --- |
| ws_battle | 0.65 | 0.34 | 0.22 | 0.07 | 0.02 |
| ws_town | 0.68 | 0.32 | 0.33 | 0.02 | 0.02 |
| ws_rest | 0.90 | 0.43 | 0.42 | 0.02 | 0.03 |

Write-backs (about 3.5 per vblank) and target copies together are 5-10 % of the GS time; the
memory work (the game re-uploads textures and CLUTs every frame) is about half. So reading
textures straight from drawn surfaces would save little; the uploads are the larger item.
Not yet checked: how much of the memory figure is GPU work and how much is the GPU waiting
for the CPU between the batch's timestamps.

**Skipping repeated uploads: tried, not worth it (2026-12-12).** The idea: skip an upload
when GS memory already holds exactly those pixels. Measured on four recordings (battle, town
tour, rest, dialogue; "GPU (fast)", desktop):

| | town tour | battle | rest | dialogue |
| --- | --- | --- | --- | --- |
| uploaded per vblank | 3.3 MB | 2.3 MB | 3.4 MB | 2.2 MB |
| same place and pixels as an earlier upload | 75 % | 69 % | 72 % | 57 % |
| memory still holding them (skippable) | 1 % | 0 % | 0 % | 0 % |
| GS memory work, GPU ms per vblank (share of GS time) | 0.57 (43 %) | 0.66 (54 %) | 0.70 (46 %) | 0.55 (51 %) |

The repeats are not idle rewrites. The game streams textures through the same small areas of
GS memory: texture A, the draws that use it, then texture B into the same place, and next frame A
again. Each upload equals one from the frame before, but something else has been written there
in between. The 8-bit texture area at block 0x3200 is also uploaded in different shapes each
frame (512x512, 512x256, 256x256) and has a mask drawn over it every frame (UPSCALING_STUDY.md).

The test build kept, for each 256-byte block, a hash of the upload that last wrote it.
Every other write to GPU memory cleared the record: exact-renderer drawing, copies, write-backs,
a reload from the CPU. An upload was skipped when all its blocks (computed exactly, not page-wide)
still held its own hash. The pictures were identical with skipping on and off (240 screenshots).
The gain was about 1 % of the bytes, against hashing ~3 MB per vblank on the graphics thread, so
the code was removed.

Cutting this cost would need a texture cache: A and B kept as separate GPU textures and draws
pointed at them, as PCSX2 does. That is the design this renderer avoided on purpose (section 3:
textures read straight from GS memory). It is worth it only if integrated GPUs need the time.

### 13.7 Lessons

- **To match a reference renderer, run its arithmetic, not an equivalent.** Hardware
  interpolation and the GS's integer set-up are both "right", but they differ in the last bits,
  and texture sampling, depth tests and truncation turn those bits into whole levels. Moving
  the set-up into a shared function (`gs_gpu_tri_setup`), and doing the same operations in
  the same order with `precise`, removed 90 % of the differences at once.
- **Check the claim the design depends on with a mode that isolates it.** `GS_HW_BBOX` tested
  "the rasterizer covers every pixel the GS draws" in one run, instead of guessing at vertex
  snapping.
- **A convention is not a guarantee.** "Texture alpha stays at or below 128" is a PS2 habit,
  not a rule, and this game breaks it in a 3D attack effect. A bound that is cheap and always
  safe (a CPU-side record of the alpha, updated from data the CPU already sees) beat both the
  guess and the worst case.
- **Short dumps hide drift.** Effects that read their own previous frame can grow a small
  difference. Long dumps with a first-quarter/last-quarter figure find it, and they also found
  the damage splash, which no short dump caught.
- **Know which way each unit rounds.** The GS truncates, the blender rounds to nearest. When
  the fraction's step is known (1/128), a bias just under half a level makes one behave like
  the other.
