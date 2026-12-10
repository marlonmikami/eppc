# Rendering at a higher resolution: study and plan (2026-12-08)

> **Status (2026-12-10): likely superseded.** The hardware renderer being built
> (docs/HARDWARE_RENDERER.md) makes higher resolutions much simpler and cheaper:
> its render targets and depth buffer just become bigger (its section 9). The
> measurements and the analysis of the game's effects below (sections 1-3, 5)
> still apply and feed that work; the "sample planes" design (sections 4, 6) is
> the fallback for the exact compute renderer only. The flicker filter setting
> asked about in 2.2 exists since (`[Video] flicker_filter`).
>
> Earlier status: planned, deferred until after the 1.0 release (owner, 2026-12-08).

Question: can the GPU GS draw Eternal Poison at 2x (1280x896) or more,
instead of upscaling the finished 640x448 picture (FSR, CRT shaders)? What
does the game do with GS memory that would get in the way, what would the
change look like, what does it cost, and what could break?

Short answer: **yes, and the game is about as friendly as a PS2 game gets.**
It draws into two frame buffers and one 16-bit mask. It never copies,
reads back, or reinterprets rendered pixels, and it never takes a palette
from them. Two effects read rendered pixels as a texture, both 1:1 and
full screen: shadow volumes and a soften pass. The proposed design is to
keep N x N copies of GS memory, each drawn with the picture shifted by a
fraction of a pixel. Copy 0 stays exactly what the PS2 draws. **2x fits
in the frame time on the test GPU; 4x does not.** Estimated effort is 6 to
9 working days.

## 1. How it was measured

`EP_GS_STUDY=1` (runtime/src/gs/gs_study.c, hooks in gs.c and gs_gpu.c;
measurement only, nothing changes). It works as follows:

- It keeps a mark for each 8 KB page of GS memory: which target last drew
  it (colour or depth) and in which frame, or whether it was uploaded.
- It checks every draw, texture read, CLUT load, transfer and display
  against those marks.
- It times the GPU GS with D3D11 timestamp queries around each batch,
  separately for the draw dispatch, which is the part that grows with the
  resolution.

In game.log:

- Every 5 s: `gsstudy] t ...` with counts, and `gsstudy] gpu t ...` with
  times and a histogram.
- At exit and every 60 s: the tables (targets, render-to-texture,
  target x texture pairs, CLUT, copies, read-backs, uploads, displayed
  buffers).
- The first draws of each target x texture pair as `sample:` lines, with
  the vertices, texture coordinates, blend, tests and colour.

Routes, run on the GPU GS without fast forward:

- `ws_town`: title, menus, town, shops and dialogue; 7,500 vblanks.
- `ws_battle`: battle map, units, the 3D attack scene and its shadows;
  3,400 vblanks.
- `route2_battle`: the same kinds of scenes, from the other saves.

## 2. What the game does with GS memory

All three routes show the same picture.

| Address (blocks) | Contents | Notes |
| --- | --- | --- |
| `0x0000` | frame buffer A, 640x448 CT32, FBW 10 | double buffered with B, alternating each frame |
| `0x1400` | frame buffer B, 640x448 CT32 | |
| `0x2800` | Z buffer, Z16S | shared by A, B and the mask |
| `0x3200` and up | textures (T8/T4, re-uploaded every frame) **and** a 640x448 CT16S mask drawn over them each frame | see 2.1 |
| `0x3dc0` | T4 font / small UI sprites | |

Never seen on any route (counts are 0):

- local-to-local copies;
- local-to-host read-backs;
- CLUT loads from rendered pages;
- a texture read in a different format class than the one it was drawn
  in (for example drawn as CT32, read as T8);
- the Z buffer read as a texture.

These are the cases that make upscaling hard in other games, because a
picture drawn at a higher resolution has to be turned back into PS2 bytes.
Here that never happens.

Reads of rendered pages (`rtt`) are only the two effects below, plus 4 to
9 reads per route of the previous frame. Those are screen transitions: a
full-screen sprite of the old picture.

### 2.1 Shadows: a stencil-like mask in a 16-bit buffer

This happens in each frame with shadows (battle). Town frames only do
steps 1 and 3.

1. The mask at `0x3200` (CT16S, 640x448, the same Z buffer) is cleared to
   0 with ten 64x448 sprites (ZTST always, no Z write). This draws over
   the texture area. The textures used this frame are already drawn, and
   they are uploaded again the next frame.
2. The shadow volume triangles are drawn into the mask with the Z test
   against the scene's depth (GEQUAL, no Z write):
   - front faces add 8 (blend `Cs*FIX + Cd`, FIX 128);
   - back faces subtract 8 (`Cd - Cs*FIX`).

   Triangles go beyond the screen (y up to 680).
3. The mask is composited onto the frame buffer:
   - ten 64x448 sprites, texture = the mask (CT16S, point sampling,
     texel = pixel: UV = XY + (0, 0.5));
   - blend `Cd - Cs*Ad`, alpha test NOTEQUAL 0;
   - this darkens the pixels with a nonzero count.

At a higher resolution the mask has to be at the higher resolution too,
because the volumes are tested against the high-resolution Z buffer. The
composite then reads it sample for sample. With the design below this
works without special handling.

### 2.2 The soften pass (a vertical flicker filter)

This happens once per frame, in every scene:

- a full-screen sprite whose texture is the frame buffer it draws into;
- shifted by (-0.5, -1.25) pixels, point sampling;
- blend `(Cs - Cd)*As + Cd` with vertex alpha 48 (37.5 %);
- RGB only (FBMSK `ff000000`).

Each pixel becomes 62.5 % itself + 37.5 % the pixel one line below: a
vertical blur of one line, the usual PS2 anti-flicker filter for
interlaced TVs.

At a higher resolution the blur would stay one PS2 line tall, which is
2 lines at 2x. Vertical detail is then softened about as much as it is
now, while horizontal detail gains fully.

**Done (2026-12-08): `[Video] flicker_filter`** (default on), gs.c
`is_deflicker_pass`. The original note: skip this one draw. It is easy to recognise (full-screen sprite,
texture = target, alpha 48, FBMSK `ff000000`). The picture is then sharper
vertically, at 1x as well. This makes a good setting regardless of
upscaling ("Flicker filter", on by default). **Owner's call.**

A variant (some frames, ABE off, offset -0.5, -0.5, Z write on) copies
the frame onto itself unchanged and writes Z. It is harmless.

### 2.3 Everything else

All other draws texture from uploaded data:

- 3D models (T8 triangles);
- full-screen 2D backgrounds (T8 sprites, up to 640x448);
- UI, font and portraits (T4/T8 sprites);
- untextured triangles and sprites (fades, boxes).

Movies are uploaded pictures. None of these need anything beyond drawing
more samples.

## 3. GPU time today

GS busy time per vblank: the sum of the batches, timestamp queries. Two
runs shared the GPU, so these figures are slightly high. Test PC: RTX
5070 Ti.

| Route | Average | Draw dispatches | Worst 5 s window | Max frame |
| --- | --- | --- | --- | --- |
| town / menus | 0.85 ms | 0.50 ms | 1.14 ms | 6.6 ms |
| battle | 1.05 ms | 0.61 ms | 2.61 ms (3D attack) | 9.1 ms |

The draw dispatch is about 60 % of the time. It scales with the number
of samples. Uploads, CLUT loads and the CPU side do not.

| Scale | Samples | Battle average (worst window) | Battle max frame | Verdict |
| --- | --- | --- | --- | --- |
| 1x | 1 | 2.6 ms | 9 ms | today |
| 2x | 4 | ~7 ms | ~30 ms | fits 16.7 ms on average; the rare heaviest frames would drop a frame |
| 3x | 9 | ~15 ms | ~70 ms | borderline even on this GPU |
| 4x | 16 | ~25 ms | ~120 ms | no |

Some of that time is fixed cost per tile: the primitive list walk and the
setup. It could be shared between the samples of a pixel, which would
bring 3x into reach. That is an optimisation for later, not the first
step.

On a weaker GPU (half this one), 2x stays at about 14 ms in the heaviest
battle scenes. **The setting has to be optional, with 1x as the default.**

## 4. The design: N x N sample planes

The renderer emulates GS memory: a 4 MB buffer with the real layouts. The
draw kernel is a port of the software GS pixel pipeline. The plan keeps
all of that:

1. **Planes.** GS memory becomes N x N planes of 4 MB each (2x: 16 MB,
   4x: 64 MB).
   - Plane (i, j) is a complete GS that draws the picture shifted by
     (i/N, j/N) pixels: each pixel is sampled at x + i/N, y + j/N.
   - **Plane (0, 0) samples where the PS2 does, so it stays bit-exact**
     with the software GS. Check mode (`EP_GS_GPU_CHECK`) and gsreplay
     comparisons keep working on it.
2. **Draws.**
   - `cs_draw` is dispatched N x N times: the plane is the Z dimension.
   - Each thread adds its plane's offset to the sample position: the edge
     functions, sprite coverage and attribute interpolation.
   - Everything else is unchanged: tests, blending, formats, sub-word
     writes, and the batch cutting by hazards.

   For 2x and 4x the offsets (8 or 4, 8, 12 sixteenths) are integers in
   the GS's 12.4 coordinates, so the edge functions stay exact integers.
   3x needs the edge constants scaled by 3. That is possible, and big
   triangles take the float path.
3. **Uploads and copies** write every plane, in the same dispatches with a
   Z dimension.
   - **CLUT loads and read-backs read plane 0.** Both are exactly what the
     PS2 would see, so no rendered pixel is ever "resolved".
   - A local-to-local copy works plane by plane.
   - A texture read in another format works plane by plane as well: each
     plane is a consistent GS. This is how paraLLEl-GS supersamples.
4. **Texture reads**
   - **Point sampling:** a texel coordinate U picks native texel floor(U)
     in plane floor(frac(U) * N) (the same for V). For uploaded textures
     all planes are equal, so this is the same texel. For rendered
     textures, such as the shadow mask or the soften pass, it is the
     matching high-resolution sample, so 1:1 effects stay 1:1.
   - **Bilinear:** must use the native grid for uploaded textures and the
     high-resolution grid for rendered ones. The CPU already knows which
     pages were drawn: it tracks them for the batch hazards. Each
     primitive record gets a flag, "texture is rendered".
5. **Display.**
   - `cs_display` interleaves the planes into an N-times texture
     (1280x896 at 2x).
   - `d3d.c` presents it as now; widescreen and HDR are unaffected.
   - Slang shader presets receive the bigger picture. FSR and the
     smoothing presets are fine. CRT presets expect the PS2's line count,
     so with a CRT preset the picture should be taken from plane 0, at
     native size.
6. **Setting.** `[Video] internal_resolution = 1x | 2x`, plus 3x once it
   is fast enough. It is read at start, like widescreen: the planes are
   allocated once.
7. **The software GS** stays native. It is the reference, and it is used
   only in check mode or without a GPU.

## 5. What could break, and how it is checked

| Risk | Why | Check / answer |
| --- | --- | --- |
| Seams or lines at the edges of 2D sprites (UI, backgrounds drawn in strips, font) | samples between native pixels read texture coordinates between texels. With point sampling and sprite UV ranges they stay inside [u0, u1), but bilinear UI or sprites with odd UV offsets can pull in a neighbouring texel from the atlas | menu tour and town screenshots at 2x against 1x; if needed, sprites take their texture coordinates from the native pixel ("align sprite" in PCSX2 terms) |
| Half-texel offsets in the 1:1 effects (the mask composite reads UV = XY + (0, 0.5)) | at 1x the half texel disappears in floor(); with planes, the chosen sample can move by up to half a PS2 pixel (shadows one line off at 2x). This is PCSX2's "half-pixel offset" problem | compare shadow edges at 2x against 1x; if they are off, choose the plane from the texel coordinate rounded to the native texel's sample grid, for rendered textures only |
| The soften pass keeps a one-line vertical blur | it is in the game | the "Flicker filter" setting (2.2) |
| Lines (expanded to points) stay one PS2 pixel thick | intended, same as PCSX2 | none needed |
| Heaviest battle frames at 2x | about 30 ms worst case on the test GPU | the setting is optional; later, share per-pixel setup across samples |
| Shader presets | CRT presets want native lines | use plane 0 when a CRT preset is chosen |
| Test tools (screenshots, check mode, gsreplay) | they compare native pictures | shots from plane 0 by default, plus a 2x shot option |
| Late/black frame handling (read-back of the display) | reads the display texture | read plane 0 |

The software and GPU GS stay exact on plane 0, so any 1x regression
shows up in the existing check mode.

## 6. Plan and estimate

| Step | Work | Days |
| --- | --- | --- |
| 1 | planes in `gs_gpu.c` (buffers, views, Z dispatch), sample offsets in `cs_draw` for sprites, triangles and points; plane 0 checked bit-exact against the software GS (gsreplay, check mode) | 2 |
| 2 | uploads/copies to all planes, plane choice for point sampling, "rendered texture" flag and the high-resolution bilinear grid | 1.5 |
| 3 | `cs_display` interleave, `d3d.c` and shader presets (plane 0 for CRT), the setting and menu entry | 1 |
| 4 | the flicker filter setting, if wanted | 0.5 |
| 5 | screenshot comparisons on the town, battle, menu-tour and movie routes; fixing what shows up (sprite seams are the likely ones) | 1-3 |
| 6 | docs: GPU_RENDERER, README, playbook | 0.5 |

Total: 6 to 9 working days, for 2x. 3x would follow, after the per-pixel
setup is shared between samples (2 to 3 more days), if the time
measurements say it fits.

The approach is game-neutral. Nothing in it is specific to Eternal
Poison except the flicker filter detection. A game that reads rendered
pixels back in other formats still gets the correct result: each plane is
a consistent GS, and read-backs and CLUTs come from plane 0.
