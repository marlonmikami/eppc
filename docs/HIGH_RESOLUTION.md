# Higher internal resolution: design (2026-12-11)

Goal (owner, 2026-12-11): draw the game at a higher internal resolution, like PCSX2's
"Internal Resolution" (Native, 2x ... 12x), aiming at **6x (3840 x 2688, about 4K)** on the
owner's desktop (NVIDIA RTX 5070 Ti). The laptop (Vega 8) stays at native: running well there
is enough. Only the hardware renderer ("GPU (fast)") gets the setting; "GPU (exact)" and
"Software (CPU)" stay native.

Background: docs/UPSCALING_STUDY.md (what the game does with GS memory, measured 2026-12-08;
its "sample planes" design is superseded by this one), docs/HARDWARE_RENDERER.md (the renderer;
section 9 foresaw this).

## 1. In short

- Render targets and the depth buffer become S times wider and taller (S = 1..6). Vertices keep
  their PS2 coordinates; the viewport is scaled, so each PS2 pixel is covered by S x S samples.
- The pixel shader already computes everything per pixel from the GS's own set-up (exact
  triangles, sprite texture coordinates). It now evaluates those formulas at the sample's
  position in PS2 pixel units, (x + i/S, y + j/S), instead of at (x, y).
- **Sample (0, 0) of each S x S block lies exactly on the PS2 pixel's sampling point,** so it
  gets exactly the native result. Write-backs to GS memory take that sample. GS memory therefore
  stays identical to what the native renderer produces, at every scale. That gives an exact
  regression test, and the game cannot behave differently because of the scale.
- Textures uploaded by the game are read from GS memory as now (native texels, filtered as the
  game asks). The few textures that are drawn surfaces (the soften pass, the shadow mask, screen
  transitions) are read from the scaled surface instead, so those effects keep the resolution.
- The display shows the scaled surface directly.

## 2. What the game needs (from the study and today's measurements)

- Two 640 x 448 frame buffers (CT32), one Z buffer (Z16S), and a 640 x 448 16-bit shadow mask
  drawn over the texture area each battle frame. No local copies, no CPU read-backs, no CLUTs
  from drawn pages, no format reinterpretation (UPSCALING_STUDY.md section 2).
- Drawn pixels are read as textures only in three places, all 1:1 and full screen:
  1. **the soften pass**: the frame buffer reads itself shifted by (-0.5, -1.25) pixels, 37.5 %
     blend: the PS2 anti-flicker filter (`[Video] flicker_filter` can switch it off);
  2. **the shadow mask composite**: the mask read with UV = XY + (0, 0.5);
  3. **screen transitions**: the previous frame as a full-screen sprite.
- PCSX2's game database applies one fix for this game when upscaling: `halfPixelOffset: 2`
  ("Special (Texture)", "Fixes blurriness when upscaling"). That is the half-pixel offset of
  effects 1 and 2 above. Section 4.3 handles it by construction.
- Write-backs today: about 3.5 per frame (the display, the soften pass's feedback, the mask);
  target copies up to about 38 per frame (HARDWARE_RENDERER.md 13.8).

## 3. Cost

At native the hardware draws take 0.2-0.4 ms of GPU time per frame on the desktop (13.8). The
fill-rate part grows with S^2 (36 x at 6x); vertex work and the memory work do not grow. A first
measurement at 2x, 4x and 6x is step 2 of the plan, before the effects work.

GPU memory at 6x (targets sized to their use, not the current 1024 x 1024 squares): each colour
or depth surface 3840 x 2688 is 41 MB; the shadow mask is a float surface (exact wrapping
counts), 165 MB; the target copy 41 MB. About 350 MB in all, fine on a 16 GB card. At native
nothing changes.

## 4. Design

### 4.1 Surfaces

- `Surf` gets its scale. Its texture is (bw * 64 * S) x (h * S), created when the surface is
  created or grows (today: a fixed 1024 x 1024). The target copy (`g_snap`) and the depth
  buffer follow their surface.
- The viewport and `hw_scale` (vertex shader) use the scaled size; scissor rectangles and the
  write-back / load rectangles are multiplied by S.

### 4.2 Rasterizing at sample positions

For a pixel shader invocation at scaled pixel (X, Y): PS2 pixel (x, y) = (X / S, Y / S)
rounded down, sub-sample (i, j) = (X mod S, Y mod S), sample position (x + i/S, y + j/S).

- **Triangles.** The edge functions are linear in the position, so in integers:
  `w(sample) = S * w(x, y) + A * i + B * j` (A, B: the edge's x and y steps). The edge rules
  (which zero is inside) stay as they are. The large-triangle float path takes the fractional
  position directly. Colour, depth, fog and texture coordinates come from the same barycentric
  weights as now.
- **Sprites.** The texture coordinate formula `(px * 16 - x0) / dx` uses the fractional
  position: `((x + i/S) * 16 - x0) / dx`.
- **Destination reads** (DATE, shader blending) read the scaled target copy at (X, Y).
- **Sample (0, 0)** gives i = j = 0: exactly today's computation. This is the property the
  write-back and the regression test rely on.

### 4.3 Textures that are drawn surfaces

Today a texture read over a drawn surface writes the surface back to GS memory first and reads
GS memory (the "write-back"), which at S > 1 would give a native-resolution texture.

New: when a textured primitive's texture is a surface's memory **in the same layout** (same
base and width, same format class) the shader reads the surface texture directly:

- the texel the PS2 pixel would read is computed as now (native rules: floor, clamp, the
  game's offsets), from the **sample (0, 0) position**, so the effect lines up exactly as at
  native;
- the sample then reads that texel's own sub-sample (i, j) in the scaled surface.

So each effect works as at native, but per sample: the soften pass blends each sample with the
matching sample 1 PS2 line below; the mask composite reads the mask sample for sample; a
transition shows the previous frame at full resolution. No half-pixel drift (PCSX2's
`halfPixelOffset` problem) can happen, because offsets are applied in native texels. Comparable
to PCSX2's "Align to Native".

- Feedback (the soften pass reads the target it draws to) keeps using the target copy, at
  scale.
- The mask is a float surface (16-bit frames, 13.4 / step 3): the direct read converts as the
  write-back does (wrap, pack to 5:5:5:1).
- Anything else that reads a drawn surface (another layout, a partial or offset read, a CLUT or
  copy from drawn pages; never seen) keeps the write-back path at native resolution and logs
  `hwgs] native-resolution read of a drawn surface ...` once, so it shows up in tests.

### 4.4 Write-backs and loads

- **Write-back** (surface -> GS memory) reads sample (0, 0) of each block: exactly the native
  values. GS memory, the game, the exact renderer underneath and the test tools see the native
  result.
- **Load** (GS memory -> surface) fills each S x S block with the native pixel.
- The display no longer needs a write-back per frame (4.5); with 4.3, the soften pass and the
  mask need none either. Write-backs remain only where the game or the exact renderer really
  reads the memory.

### 4.5 Display

`gs_gpu_display` decodes the displayed frame from GS memory into a native texture. New: when
the displayed buffer is a current hardware surface, the presenter takes that surface's texture
(the display rectangle times S) instead. The rest of the presenter (widescreen, scale modes,
shaders, HDR, background) already works on a texture of any size. Kept native: the late black
frame check (it reads the written-back native frame when it is needed).

- **Screenshots** (F12) are taken at the internal resolution (PCSX2's "display resolution").
- **Shader presets**: the CRT presets were tuned for 640 x 448 lines. They get the scaled
  picture; whether they should get the native one instead is for the owner to decide after
  seeing them.

### 4.6 The setting

- `[Video] resolution_scale = 1..6` (EP_RESOLUTION_SCALE), menu Video, "Internal resolution":
  Native (default), 2x (~720p), 3x (~1080p), 4x (~1440p), 5x (~1800p), 6x (~4K). Only with
  "GPU (fast)"; shown as not available with the other renderers.
- Applies at once if switching is simple (all surfaces written back, released, recreated at the
  new size); otherwise "after restart" like the renderer.
- 8x and up: possible later (D3D11 allows 16384-pixel textures; 8x is 5120 x 3584), not planned.

### 4.7 Sprite edges at scale

A sprite's sub-samples read no texel its native pixels do not: the texture coordinate stops
at the centre of the outermost texel that the first and last GS pixels read (bilinear), or
inside it (nearest), on each axis (gs_hw.hlsl `ps_draw`, `tex_lo` / `tex_hi`; the sprite's far
edges travel in the vertex's STQ, unused by sprites). A first version snapped the sub-samples
past the last pixel to that pixel's sample (0, 0) instead: the bottom of g, p, y ended in a
flat band of half-blended rows that looked doubled, more so at higher scales (owner,
2026-12-12); stopping at the texel centre keeps the fade smooth. Found on the dialog font (owner, 2026-12-11): letters sit in 24 x 24 cells with
nothing between them and are drawn bilinear, so from 3x the sub-samples under a letter's last
row took part of the first row of the cell below (the caron of S-caron under every v; PCSX2 does
the same). It also keeps atlas neighbours out of icon and digit edges. Sample (0, 0) is
unchanged, so checks 1 and 2 hold.

### 4.8 The sharper dialog font

At scale 2 and up the dialog font's letters are drawn from BIZ UDPGothic Bold instead of the
game's 24 x 24 cells (owner's choice, 2026-12-12, from MS Gothic and the free Japanese gothics;
no setting). runtime/src/gs/font_hi.c, the shader's `font_texel` (gs_hw.hlsl).

- **The game's font:** eng.dat (DATA/SYSTEM.DAT at 0xf4000), 256 x 288 4-bit texels at TBP
  0x3dc0 (width 4): two 2-bit fonts, low bits = even codes, high bits = odd codes, ten 24 x 24
  cells to a row; the CLUT picks one (CSA 0 / 1: white with alpha 0, 0x20, 0x40, 0x80). Each
  letter is a sprite over its cell (bilinear), drawn twice: a black shadow at (+1, +1), then the
  letter.
- **The replacement:** the same cells S times finer, two coverage channels (even / odd codes),
  drawn with Windows GDI (GetGlyphOutline, 65 grey levels) when the scale or the font changes
  (~50 ms). Each letter: the game's cap height (H, 17 texels), its baseline (row 20), the
  centre of the game letter's ink; widths squeezed by one factor per font (the median of the
  game's ink widths over the font's: x0.78 for BIZ UDPGothic Bold); a letter wider than the
  game's (+1 texel) is narrowed, one over the cell's top or bottom is fitted to the game's ink
  height. Codes the font lacks (the empty boxes) keep the game's letter, smoothed up.
- **The shader:** a sprite flagged in its record (texmode bit 20) samples the replacement
  (linear) and turns the two coverages back into colour through the game's own CLUT, blending
  the entries on either side of each level: colours, shadow and fades stay the game's.
- **Only where the font really is:** the game puts other pictures over the font's last rows
  (from e with grave, 0xE8) in places. A copy of GS memory follows every upload and copy that
  reaches the font's blocks (gs.c hooks, any renderer); each 24 x 24 cell is compared with
  eng.dat (read from the disc at start), and only an identical cell is replaced (100 of 112 in
  town). A sprite must lie inside one cell.
- **Known:** with the anti-flicker filter on, sharp letters show a faint grey second copy one
  pixel down and right (the soften pass blends in 37.5 % of the picture shifted by about a
  pixel; at native that is a blur, at scale a copy). Off: clean. Not handled: upscaling is
  parked (owner, 2026-12-12: a CRT shader looks better almost everywhere, and much of the
  game's text is baked into pictures).
- **Tests:** gsreplay `GS_FONT=<font or file>` with `GS_FONT_REF=<eng.dat>`; the game
  `EP_TEXT_FONT=<font or file>` (`game`: the game's letters).

### 4.9 The sharper button prompts (2026-12-16)

The Xbox, PlayStation and Nintendo prompts are ~20-texel icons pasted into the player's copies
of 38 game textures (tools/prompt_paste.py). The same tool writes `sharp.bin` next to each
style's textures: all 127 places (126 for PlayStation, which has no Select) at 6x, the icon from
the pack's large picture over the texture's own background, on exactly the spot the small one
has. Made on the player's machine like the textures, about 10 MB a style.

- **Finding them** (prompt_hi.c): the game uploads each of these textures whole (PSMT8, at
  changing addresses). An upload of a known size with the pasted palette indices at every place
  is that sheet; an upload, copy or draw over it forgets it. The Original prompts stay the
  game's; a player's own mods/ textures match nothing.
- **Drawing them** (gs_hw.hlsl `prompt_texel`): at 2x and up a primitive reading such a sheet
  takes the texels inside a place from the large picture (averaged down to the scale), the rest
  as always; vertex colours, blending and fades stay the game's. With another palette in use
  (two of the icon's entries are compared) the game's picture is kept.
- Only in "GPU (fast)" above Native, so not with a shader preset on (those get the native
  picture).
- **Checked:** four recordings at 6x with and without sharp.bin: only the icons differ; the
  three styles; 2x, 3x, 4x; a style switched in play; a tutorial picture (ev161, loaded in place of
  a shop background, as no recording opens one); native: 60 pictures identical to the build before.
  The gallery help pictures have not been seen in play.
- **The settings menu** (overlay.cpp) at 2x and up: its letters from the sharper dialog font
  (font_hi_letter, the same outline and places), its prompt bar from the large icons (the sheet
  enlarged to the scale with the icons put in: parts_hi). Its words OK / Back / Select are
  4.10's.
- An installation set up before this has no sharp.bin: the prompts stay soft until the setup runs
  again (game.log says so).

### 4.10 Words and numbers painted into the textures (2026-12-16)

Much of the game's text is not the dialog font but pictures: OK / Back / Select, the Twilight's
Rest plates, the digits and labels of every status page. tools/word_paste.py draws them again in
the dialog font's replacement (BIZ UDPGothic Bold) at 6x, as places in a sharp.bin like 4.9's.

- **The layout** (config/word_layout.json): per texture the cell, the text and a look (colours,
  outline, slant). The tool measures the painted word and fits the new one to the same height
  and width: narrowed, or spaced out where the game's letters are wide apart; single digits keep
  the font's proportions, centred on the old ones.
- **Tried and dropped:** smoothing the game's own letter shapes (enlarged coverage, thresholded):
  wobbly at these sizes (16 texels or less).
- **Files:** `mods/words/sharp.bin` for the game's own textures (Original prompts, and sheets
  without prompts); each style's sharp.bin holds the words of the sheets it changes
  (`prompt_paste.py --words`). When several match an upload, the one with the most places wins.
- **4-bit sheets** (sysnum): matched as PSMT4; bit 31 of the sheet's first place in the file, and
  of its number of places in the shader's table, says so.
- **Done (157 places):** sys009 and sys027 (Options / settings menu and Save / Load bars, the save
  list), sys040 (the Twilight's Rest plates), sysnum (digits and labels: Twilight's Rest, Status,
  Equip, Lexicon, Save / Load, battle).
- **Still the game's pictures:** the page titles (SAVE, OPTIONS, LEXICON: serif letters on a
  painted banner), SKILL / EQUIP on the Status page, the Lexicon's own labels, the battle menu and
  battle labels (HP, EXP, LEADER, ATTACK!), signs in sysnum (/, +, -, x), arrows, frames and icons.
- **Checked:** ws_rest (49 pictures) with Original 4x, Xbox 2x, PlayStation 6x; two battles at 6x;
  the settings menu; native: the same 49 pictures identical to the build before.

### 4.11 The player's own larger pictures (2026-12-16)

`mods/hd/<game path>.png` is drawn in place of the whole texture of that name at 2x and up, e.g.
`mods/hd/dmap/ev/ev000.png` for /dmap/ev/ev000.tm2. For trying out enlarged or repainted
backgrounds; nothing is shipped (an enlarged copy of the game's art is still the game's art).

- **Getting the originals:** `tools/hd_export.py` writes them under those names (398 large 2D
  pictures by default). Any size up to 8192, the same proportions (the title's is stored square
  and stretched by the game); 6x is the most the screen shows.
- **How:** hd_pictures.c sees each TIM2 the game loads and, when a PNG is there, keeps its
  palette indices (gs/picture_hi.c, the last 8) and reads the PNG on a thread (80-95 ms for
  4x). An upload with the same indices is that texture (followed in GS memory with the prompts);
  gs_hw.hlsl `big_texel` reads the PNG there, with mip levels for lower scales. Wrapping, vertex
  colours, fades and blending stay the game's; opaque parts get the texture's own largest
  alpha (128, or 255 on the title). With other colours in the palette the game's picture is drawn.
- The file's date is looked at each time the game loads the texture: leave the screen and come
  back to see a changed picture. game.log (`hd]`) says what was read.
- Only whole palette textures with 32-bit colours (all 2D art); "GPU (fast)", no shader preset.
  Words and prompts (4.9, 4.10) come first where a sheet has both.
- **Checked:** title and Twilight's Rest at 6x and 2x: a plain 4x copy sits on the original
  exactly (a shift of one pixel is 6-10 times worse) with the same brightness; without mods/hd
  ws_rest's 49 pictures at 1x and 4x are identical to the build before.
- HLSL note: `a || !f(x, out y)` and `&&` run both sides; two functions writing the same out
  value need separate ifs (the prompts vanished until then).

### 4.12 PCSX2 texture packs (2026-12-16)

A community pack made for PCSX2 is used as it is: the unzipped folder next to the program (or in
mods), `SLUS-21779/replacements/**/*.png`. At 2x and up, "GPU (fast)", no shader preset. Nothing is
shipped: a pack is its author's work over the game's art; the player gets it themselves.

- **The names** are `<texture>-<palette>[-r<region>]-<format>.png`: XXH3-64 of the palette indices,
  XXH3-64 of the colours, TEX0's format and size (bit 14 always set). A whole texture is hashed as its
  GS memory blocks, row by row; a part given by CLAMP, or a texture smaller than a block, as its
  indices, a byte each. Older names hold the region's four corners, newer ones its width x height.
- **How** (gs/pack_hi.c): the names are read at the start (6,000 in about 20 ms). What the game uploads
  is also kept in CPU memory and hashed when a primitive uses it, again only after a change. Four
  threads read the PNGs (WIC), make the smaller levels and the texture; until then the game's own is
  drawn. Over 1.5 GB (`EP_PACK_MB`) the ones unused for 5 s are let go. gs_hw.c binds one a draw
  call (t12); gs_hw.hlsl `pack_texel` samples it with the texture's own wrapping, 8x anisotropic.
- **Order:** the sharp font, the sharp prompts and words, mods/hd (4.11), the pack, the game's own.
- **On / off:** [Video] hd_pack (default on; the menu's Upscaling group, greyed out without a pack). What
  the game uploads is followed while it is off too, so it applies at once. Checked: switched either
  way during the title, the picture is identical to a run that started that way.
- **Sheets with Xbox, PlayStation or Nintendo prompts** have a few other colours than the disc's:
  the pack's picture is used when it has the sheet in one palette only and the prompts are not faded.
- Palette textures only (all but 3 of the pack's 5,965 files).
- **Checks:** `EP_HD_PACK_LATER=<s>` switches it at that game second; `EP_TEXTURE_PACK` = another folder, or 0 for none; `EP_PACK_STUDY=1` logs each texture
  the pack does not have and the totals (game.log `pack]`). Coverage of the textures drawn: battle 91 %,
  town 93 %, Traviata 95 %, Uzaporium 98 %, town walk 99 %; what is missing is mostly 24x24 pieces the
  pack does not have. No position shift. Without a pack: 18 town pictures at 6x identical to the build
  before; native with the pack: identical. Battle at normal speed, 4x: 16.9 ms a frame with and
  without; the upload copy cost 2 ms a frame until whole blocks were copied at once (now 0.25).
- Memory: 180-590 MB on the routes above.

## 5. How it is checked

1. **Exactness at every scale (automatic):** gsreplay at scale S writes GS memory
   (`GS_VRAM_OUT`); it must be byte-identical to the native hardware render on every dump of
   both regression sets (132 dumps). Any difference is a bug in 4.2-4.4.
2. **The scaled picture against native, by eye:** gs_compare gets a scaled mode: the picture at
   S, shrunk by taking sample (0, 0), must equal the native picture (catches anything shifted);
   plus side-by-side crops at full size (native enlarged / scaled) for the owner and me.
3. **Against PCSX2:** the owner's captures of the same scenes at native and 6x.
4. **The routes in the game:** the scale does not change GS memory, so the lockstep runs repeat
   with identical prims / vif1 counts at any scale.
5. **GPU time** per kind (13.8 tool) at 1x, 2x, 4x, 6x on the routes, the 3D attack included.

## 6. Risks

| Risk | Why | Answer |
| --- | --- | --- |
| Seams, lines or bleeding at 2D sprite edges | sub-samples read texture coordinates between texels; bilinear sprites can pull in a neighbouring atlas texel | happened (letters, from 3x): sub-samples kept within the native texel range (4.7) |
| The soften pass looks soft | it blurs by one PS2 line by design, at any scale | `flicker_filter` off gives the sharp picture; off by default since 2026-12-12 (owner) |
| Text stays blocky | the font is a small texture | the "sharper text" goal (later; targeted decomp) |
| Heavy frames at 6x | fill rate x 36 in the 3D attack | measure first (plan step 2); the setting is per player |
| Exact triangle maths at sub-samples overflows | integer edge values grow by S | done (step 1): the sample's edge value `S * w + A * i + B * j` is only needed as a sign, computed exactly in 16-bit halves (gs_hw.hlsl `edge_sign`); checked by test 1 |
| Something reads a drawn surface in an unexpected way | parts of the game no run reached | write-back fallback at native (correct, just not sharp) and a log line |

## 7. Plan

| step | work | shows |
| --- | --- | --- |
| 1 | gsreplay `GS_SCALE=N` and scaled PNGs; surfaces sized by scale; viewport, scissor; sample positions in the shader (4.2); write-back from sample (0, 0); load by replication | first 2x / 6x pictures; test 1 on all dumps |
| 2 | GPU time at 1x-6x (per kind) on dumps and routes | whether 6x fits; where the time goes |
| 3 | direct reads of drawn surfaces (4.3): soften pass, mask, transitions | sharp shadows and transitions; fewer write-backs |
| 4 | display from the surface (4.5); screenshots at scale | the game at 6x on screen |
| 5 | the setting and the menu (4.6); docs/PORT_FEATURES.md | players can choose |
| 6 | checks 2-5, the owner's PCSX2 captures, fixes (seams) | go / no-go |

### 7.1 Progress

- **Step 1 done (2026-12-11).** `GS_SCALE` / `EP_RESOLUTION_SCALE` (1-8) in gs_hw.c: surfaces
  and the target copy are (1024 S) squares for now (sizing to use is part of step 4), viewport,
  scissors, copy boxes times S; the shader takes the sample position (4.2); write-back reads
  sample (0, 0), loads fill the S x S block. gsreplay writes `out_NN_xS.png` from the displayed
  surface. **Test 1: all 132 dumps byte-identical** in GS memory at 2x, 3x and 6x against
  1x (also with the scaled PNG readback on). The pictures look right (sharp geometry and text
  edges; the font texture itself is native).
- **Step 2 done (2026-12-11), desktop RTX 5070 Ti**, gsreplay `GS_TIME=1`, the 25 dumps of
  ws_battle / ws_town / ws_rest (about one game frame each), GPU busy in all:

  | scale | 1x | 2x | 3x | 4x | 6x |
  | --- | --- | --- | --- | --- | --- |
  | ms (25 dumps) | 20.5 | 27.1 | 38.4 | 52.6 | 95.0 |

  About 3.8 ms per frame at 6x (ws_rest_01: hardware draws 0.8 -> 4.0 ms, the rest nearly
  unchanged), well inside a 16.7 ms frame: 6x fits. Not measured yet: the 3D attack at 6x
  (route2 / prologue dumps) and GPU memory with the square surfaces (up to 24 surfaces of
  6144 x 6144; step 4 sizes them to use).
- **Step 3 done (2026-12-11).** Direct reads (4.3), gs_hw.c `direct_surf`, gs_mem.hlsl
  `direct_raw` (only in the hardware renderer's shaders, `GS_HW_DIRECT`). A sprite whose
  texture is a drawn colour surface (same base and width; CT32 read as CT32 / CT24, CT24,
  CT16 / CT16S) and whose texels lie inside it reads the surface: the texel from the GS
  pixel's own position, then that texel's sample (i, j). Three modes: another 8-bit surface
  (transitions), a 16-bit float surface (the shadow mask, converted as the write-back does),
  the target itself through the target copy (the soften pass). One surface per batch is bound
  (t1). On at S > 1; `GS_DIRECT=0/1` forces it. Sprites also count only the memory of the
  texels they read, not the whole declared texture (the soften pass's 1024 x 512 texture at
  0x1400 reached over the depth buffer and wrote it back each time). Triangles reading a drawn
  surface, other layouts and palettes keep the write-back and log `hwgs] native-resolution
  read of a drawn surface` (none in the regression sets).
  - **What it fixed:** before, the soften pass read the native frame from GS memory and drew it
    over the whole screen, so with the flicker filter on (the default) every 6x frame went
    back to native blocks. Now edges stay sharp; the filter's one-line vertical softening
    remains, as decided (section 8).
  - **Checks:** `tools/gs_compare.py --scale S` (new: checks 1 and 2 of section 5 in one
    run): all 97 dumps of the regression sets give byte-identical GS memory and an identical
    picture at sample (0, 0), at 2x and at 6x, with no native-resolution read; so do the 23
    long dumps at 6x (2232 frames compared). Native, exact against hardware: unchanged (187
    pixels > 2, 0 > 16). Write-backs on
    the long battle dump (223 frames): 524 -> 462 (the rest is mostly the display: step 4).
- **Step 4 done (2026-12-11).** Display from the surface (4.5):
  - gs_gpu.c `gs_gpu_display`: at S > 1 the displayed rectangle is copied from the frame's
    colour surface into the display texture at S times the size (gs_hw.c
    `gs_hw_display_surface`, gs_hw.hlsl `cs_display_surf`), with no write-back. No surface
    over it (start-up): the native picture as before. The late black frame check stays native
    (gs_gpu_mem.c `gsm_display_lit`: its own native texture, so the big picture is not read
    back).
  - A shader preset on: the presenter asks for the native picture (`gs_gpu_display_native`,
    section 8; one frame at 6x can still arrive when a preset is switched on). The on-screen
    note comes with the setting (step 5).
  - d3d.c: the picture's scale (`gs_gpu_display_scale`) gives the native size for the
    integer and aspect modes; a picture larger than its place in the window is drawn with
    an area filter (`ps_down`: n x n bilinear taps over each output pixel), so 6x in a 1080p
    window is supersampled, not point-sampled.
  - Screenshots: `shot_N.png` (scripts, Shift+F12) are the display texture, so 3840 x 2688 at
    6x; F12 (the player's) is the window's picture as before.
  - Surface size: all surface textures and the target copy are one size, the largest frame in
    use (640 x 448 here, times S), grown when needed (`size_for`; Direct3D wants colour and
    depth targets of a draw equally large); was (1024 S)^2. At 6x: 39 MB per surface, 158 MB
    the float shadow mask (was 151 / 604 MB).
  - gsreplay at scale: `out_NN.png` native (`gs_gpu_display_native(1)`), `out_NN_xS.png`
    through the game's own display path.
  - **Checks:** gs_compare `--scale` 0 differences (97 dumps at 2x and 6x, long dumps at 3x);
    native exact against hardware unchanged (187 > 2, 0 > 16). ws_battle route at 6x in the
    game: same primitive and VIF1 counts as at 1x (lockstep), write-backs about 3 -> 1 per
    frame, the window shows the 6x picture filtered down (smooth edges), screenshots
    identical before and after the surface resize. With CRT Lottes: 640 x 448 to the preset.
    The Direct3D debug layer is not installed here (Windows "Graphics Tools").
- **Step 5 done (2026-12-11).** The setting (4.6):
  - `[Video] resolution_scale` 1-6 (config.c, default 1; EP_RESOLUTION_SCALE), menu Video,
    "Game picture": "Internal resolution", Native (640x448) to 6x (3840x2688, ~4K). Greyed
    out with "Needs the GPU (fast) renderer" when another renderer runs.
  - Applies at once: widescreen.c reads it each frame into `g_gs_scale_request`; gs_hw.c
    `gs_hw_vblank` (GS thread, between frames) writes every surface back, drops them (they
    come back at the new scale, loaded from GS memory) and changes the scale. A game.ini value
    takes effect before the first picture (the renderer starts at 1x). EP_RESOLUTION_SCALE /
    GS_SCALE set at the start fix the scale (tests).
  - Shader preset on with a scale above 1: a note on screen for 6 s (d3d.c), and one under
    the setting in the menu.
  - **Checks:** gsreplay `GS_SCALE_SWITCH="30:4,90:2,150:6,200:1"` on the long battle dump:
    GS memory byte-identical to native, each stretch's pictures at its scale. In the game
    (ws_battle route, game.ini resolution_scale = 3): 3x from the first picture, screenshots
    1920x1344; the menu shows the row (and greyed out with renderer = gpu).
- **Step 6 done (2026-12-11).** Checks 2-5 and the owner's PCSX2 captures:
  - Routes ws_newgame / town / rest / traviata / battle at 1x and 6x: identical primitive and
    VIF1 counts; all 90 screenshots equal native at sample (0, 0).
  - Against PCSX2 6x (24 matched scenes): menus, Lexicon, battle interface, dialog box and
    portraits essentially identical; 3D, characters and shadows alike (no blocky shadows, no
    border seams, no text ghosting, which the owner had seen in PCSX2).
  - GPU time per frame, ws_battle with the 3D attack (`EP_GS_STUDY`, RTX 5070 Ti), average /
    worst: 1x 0.66 / 8.4 ms, 2x 0.89 / 7.9, 4x 1.90 / 10.0, 6x 3.55 / 13.0 (hardware draws
    3.0 of the 3.55). Fast forward at 6x is GPU-bound, about half the 1x speed.
  - Found by the owner: marks under letters. Under v from 3x: fixed by 4.7. Under z and ~ even
    at native: faults in the game's font data, also on a PS2; mended as the file is read
    (iso.c data fixes; docs/PORT_FEATURES.md "Fixes to the original game").
  - **Checks after the fixes:** gs_compare `--scale` 0 differences at 2x and 6x (97 dumps);
    native exact against hardware unchanged (187 > 2, 0 > 16); in the game the font in GS
    memory differs from the disc's in exactly the 5 mended texels.

## 8. Owner's decisions (2026-12-11)

- **Flicker filter:** follows the menu / game.ini setting as it is; upscaling does not change
  it. The default can be revisited later.
- **CRT shader presets:** they are not made for an upscaled picture. With a preset on, the
  presenter gets the native picture, and an on-screen message says that the preset and
  upscaling do not work together.
- **Top scale:** 6x for now; higher may be considered later.
- PCSX2 reference captures at 6x (2880x2160, about 48 scenes) were supplied for step 6.
- **After step 6:** the default stays Native (1x); players turn upscaling on. Fast forward
  being slower at high scales is accepted. The one frame at scale when a preset is switched on
  is not an issue. Faults of the original game found along the way are fixed, not kept.
