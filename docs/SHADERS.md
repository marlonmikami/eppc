# Post-processing shaders (CRT, bezels)

The picture the game outputs can go through any RetroArch "slang" shader
preset (`.slangp`) before it reaches the window: CRT effects (crt-royale,
crt-guest-advanced, crt-lottes, ...), bezels (Mega Bezel), anything in the
libretro slang-shaders collection. Game-neutral: nothing here knows about
Eternal Poison; copy it as is for another port.

## For players

```ini
[Video]
shader = eternal-poison/crt-consumer.slangp   ; a preset inside the shaders folder; empty = none
scale = integer                    ; even scanlines and mask: the largest whole multiple that fits
```

Both are also in the settings menu (F1 / Esc / Back+Start), whose Shader page lists
the presets of `shaders/list.txt` by name and has a "Shader: on/off" button (shown
when a preset is loaded).

- **The five presets** (owner's choice, 2026-12-09; config/shader_list.txt): CRT
  Consumer (ours, for 1080p and 4K), CRT Lottes (default settings; replaced CRT Royale 2026-12-09), Mega Bezel SMOOTH-ADV (its 0) and
  STD-NO-REFLECT (its 4; both best at 4K), FSR without grain. Each is a preset in
  `config/shaders/eternal-poison/` carrying the owner's settings as its defaults. All but FSR
  are **made files**: edit config/shaders_src and run tools/make_presets.py ("Trimmed presets" below).
- **Where a preset draws is chosen by the program** (owner, 2026-12-09, replacing the
  `[Video] shader_area` setting): Mega Bezel presets get the whole window (they draw
  the TV around the picture), the others the game's 4:3 picture (shaders.c
  preset_is_mega_bezel, `shaders_whole_window`).
- The parameters are behind "Show advanced" on the Shader page; a line under the
  Shader heading says which resolution suits which preset.
- `shaders/` next to the program holds only what those presets need, in the layout
  of the libretro collection (10.2 MB instead of 103 MB): `tools/shader_pack.py
  build/slang-shaders config/shader_list.txt <out>/shaders --overlay config/shaders`
  (tools/make_package.py runs it for a release). The whole collection is kept in
  `build/slang-shaders` (not in git; from libretro/slang-shaders).
- `librashader.dll` next to the program runs them.
- F8 switches the shader off and on while playing.
- At start the window shows "Compiling shader..." until the preset is ready
  (0.2 s for light presets, 1-2 s for our TV frames on a fast PC); the game starts after.
- The shader changes **while playing** (2026-12-08, owner): a new
  preset compiles in the background, the old one keeps drawing until it is
  ready, then they swap (the menu shows "Compiling shader..." under the row).
  A preset that fails leaves no shader, and the menu says so. Checked with a
  scripted run: none -> crt-geom -> none -> fsr -> a missing preset -> crt-lottes-fast,
  each compiled in 0.1-0.9 s, every picture as expected.
- **Tuning a preset in the menu** (2026-12-08, owner): the Shader page lists
  the running preset's parameters (its `#pragma parameter` lines, in the order
  the passes declare them, as RetroArch's menu does) as sliders that change the
  picture at once (no recompile). While that page is open the menu is a side
  panel with smaller text and no dark backdrop, so the picture can be judged.
  Changed rows are orange with a Reset button; "Reset all to the preset" puts
  every one back. Values that differ from the preset's are saved, when a slider
  is let go, in `shader_params.ini` next to the program, one `[section]` per
  preset (the `[Video] shader` value), and applied whenever that preset
  compiles. Ctrl+click a slider to type a value.
- If the DLL or the preset is missing or broken, the game draws without a
  shader; `game.log` has a `shader]` line saying why.

### Sharper upscaling: FSR 1.0 (2026-12-08)

AMD FidelityFX Super Resolution 1.0 (EASU edge-adaptive upscale + RCAS
sharpening, MIT) is in the slang collection: `edge-smoothing/fsr/fsr.slangp`.
It upscales the finished 640x448 picture to the window, sharper than bilinear;
it adds no detail the PS2 picture does not have (that needs rendering at a
higher resolution, a renderer change). The collection's preset adds film grain
(`FSR_FILMGRAIN = 0.3`), visible as noise on flat areas; the copy with 0.0,
`edge-smoothing/fsr/fsr-no-grain.slangp` (one line changed), is the one shipped:
now `config/shaders/eternal-poison/fsr.slangp`. Compiles in 0.3 s. One
preset runs at a time, so FSR and a CRT preset do not combine (a chain of both
would be a new preset listing the passes of each).

### Our presets (config/shaders, packed into dist/shaders)

`config/shaders` holds the presets made for this game, in the folder layout of
the collection (they refer to its files by relative path, `../crt/...`): all in
`eternal-poison/` (owner: mark ours). tools/shader_pack.py lays the folder over
the collection (`--overlay`). The FSR one moved there as `fsr.slangp` (2026-12-09).

**2026-12-09, owner: only two of ours stay** (later that day: the five presets above;
crt-consumer-nobloom renamed back to `crt-consumer`), to build on: `crt-consumer-nobloom`
(with its pass `shaders/crt-consumer-noflicker.slang`) and `mega-bezel-wall`
(made by tools/bezel_bg.py, not in config; removed the same day once every Mega Bezel
preset took [Video] background itself). The 224-line presets, the scanline
presets and crt-consumer-for-comparison were removed (git history has them); the
sections below keep what was learned making them.

### CRT at 1080p: 448 lines as 224 (2026-12-08, owner)

The game draws 448 lines. At 1080p with Picture size = integer the picture is
896 lines tall (the same as the 1280x896 test window): 2 pixels per line, so a
CRT preset's scanlines are a fine grille (gap 1 pixel) and some presets take
more than 400 lines for interlaced video and drop their scanlines (crt-geom).
A TV showed a 480i game at about 240 lines per field. These presets treat the
picture as 224 lines (4 pixels per scanline at 896):

- `eternal-poison/crt-guest-advanced-224.slangp`: crt-guest-advanced with its
  "Internal Resolution Y" = 2 (a #reference and one value).
- `eternal-poison/crt-easymode-224.slangp`: a first pass averaging each pair of
  lines (stock shader, linear, half height), then crt-easymode as shipped.
- The same first pass before the scanlines shaders (owner: they look very light
  here): `scanline-224`, `scanline-fract-224`, `scanlines-Modern-224` (Scanline
  Density 1), `scanlines-rere-224`, `scanlines-sine-abs-224`, plus stronger
  `scanline-224-strong` (Sine Comp B 0.35) and `scanlines-Modern-224-strong`
  (Intensity 0.30). Not made: `res-independent-scanlines` already draws 224
  lines (fauxRes) whatever the source; `ossc` / `ossc_slot` size from the original
  picture; `integer-scaling-scanlines` does its own integer scaling (a halved
  source would come out squashed).
- `eternal-poison/crt-easymode-224-nomask.slangp`: the same without the mask.
  Owner (2026-12-08): crt-easymode-224 showed vertical bands at stretch (and at
  the old integer, height only), not at 4x: the mask's RGB stripes repeat every 3
  screen pixels, and with 2.25 screen pixels per game pixel (1440/640 at 1080p
  stretch) the columns are 2,2,2,3 pixels wide and beat against them. A whole
  multiple in width (integer) or no mask avoids it. (Later finding, same day: the
  presenter gave the shader the window's width as its output size, see "Pitfalls
  met"; that stretched every mask by 4/3 at stretch, likely most of these bands.
  Fixed; worth re-checking easymode-224 at stretch.) `integer` makes the width a
  whole multiple too (1280x896 at 1080p, a little wider than 4:3). Picture size
  now has three modes (owner: the ones that matter for shaders): Stretch (4:3)
  1440x1080 at 1080p, Stretch (keep aspect ratio, square pixels) 1543x1080,
  Integer Scaling 1280x896. (In the menu since 2026-12-15: Stretch 4:3, Aspect Ratio,
  Integer Scaling.)

Compared on the title and Status screens (present shots, scale integer, no
other change): at 448 lines crt-easymode and crt-guest-advanced show mostly the
mask, hardly any scanlines; the 224 versions show clear scanlines, text stays
readable (slightly softer and darker). crt-guest-advanced-fast cannot be done
this way: its passes size the scanlines from the original picture
(OriginalSize), which a first pass does not change. Compile: 0.2 s (easymode),
0.8 s (guest).

### crt-consumer as a 1080p default (2026-12-08, owner)

Owner: crt-consumer "almost looks amazing" but is yellowish and flickers.
- Flicker: its Interlacing Toggle (on by default) with more than 400 lines
  draws no scanlines and multiplies every other frame by 0.95 (30 Hz).
- Toggle off: its "Interlacing Downscale Scanlines" = 2 draws 224 scanlines from
  the 448 lines: the same halving as our other presets, built in.
- Yellow: the shipped settings lower blue 4-5% against red (title red/blue 1.40
  -> 1.45, Status 1.08 -> 1.13); Colour Temperature -10 brings both back (1.39,
  1.08). Up close the main cast is the mask (type 0: alternating magenta / green
  columns, little blue in either): the crop looks green-yellow even with the
  balance corrected; with Mask Type -1 the colours match the game's.
- Brightness (mean, title): none 84, stock 81, 224 with mask 72, 224 no mask 84;
  wider beams (1.20/0.85) take back about 10%.

`eternal-poison/crt-consumer-224.slangp` (interlacing off, WP -10, beams 1.20/0.85)
and `crt-consumer-224-nomask.slangp` (plus Mask Type -1); removed with the next two
once nobloom was chosen (below).

Owner: the original look (interlacing on: no scanlines) was the good part. The
flicker is tied to that setting in the shader, so
`eternal-poison/shaders/crt-consumer-noflicker.slang` is crt-consumer.slang
(GPL 2 or later; the change is marked in the file) without the line that dims
every other frame. `crt-consumer-noflicker.slangp` (WP -10) and
`crt-consumer-noflicker-nomask.slangp` (plus Mask Type -1) use it;
`crt-consumer-for-comparison.slangp` is the stock preset beside them. Checked
over five consecutive frames of the title: stock 80.5 / 76.9 alternating, both
new ones steady (81.0; 93.0 without the mask, brighter than the game's 84 from
the glow and brightness boost); red/blue 1.38, green/blue 1.19 (game 1.40 / 1.20,
stock 1.45 / 1.23).

Owner: without the mask the picture loses its texture; the shader adds a lot of
bloom (the blonde girl's forehead). The bloom is the glow pass (Glow intensity
0.3): it adds the squared, blurred picture after gamma, up to +18% on white, so
faces and hair clip (title at full white: game 2.4%, noflicker 6.6%), and the
squaring favours red over blue, which is half of the "yellow" (the WP -10 above
only offset it). Glow off alone clips like the game but is darker (mean 96 vs
108) with crushed shadows (near black 23% vs 14%): the shader's input curve is
steeper than its Gamma Out 2.25 undoes. `crt-consumer-nobloom.slangp`: glow 0,
Gamma Out 2.7, Saturation 1.10 (the higher gamma washes colour out), WP 0, mask
kept. Title against the game, centre crop: mean 107.6 / 107.7, full white
2.2% / 2.4%, near black 14.2% / 14.2%, red/blue 1.41 / 1.41, green/blue 1.22 /
1.21, and each brightness band within 1-3 levels per channel. (Measured on these
numbers, not crops: the 2-pixel magenta/green mask turns pink or green in any
resized preview, depending on the resampling phase.)

Owner: nobloom "looks the best"; the other attempts (224, 224-nomask,
noflicker, noflicker-nomask) were removed (git history has them). Kept:
`crt-consumer-nobloom.slangp`, `crt-consumer-for-comparison.slangp` (stock) and
`shaders/crt-consumer-noflicker.slang` (nobloom's pass). The owner still sees
some colour distortion; the Shader page (above) is for tuning it by eye.

Interlace simulation (showing the odd and even lines on alternate frames, as a
480i TV did) exists in RetroArch's slang shaders (crt-guest-advanced's Interlace
Mode, crt-royale, this toggle), but on a 60 Hz flat panel it shows as flicker or
combing; the 224-line halving gives the 240p-like look without it.

### Mega Bezel without its start-up logo (2026-12-15)

Both our presets set `HSM_INTRO_WHEN_TO_SHOW = "0"`, its own "When to Show Intro" = OFF: no logo
and no TV static at the start (owner: "worked wonders"). Allowed by its licence (GPLv3); its
copyright notices and licence stay in the package, the credit in the README.

### Trimmed presets (2026-12-16)

Owner: the TV frame's compile (14 s, 28 s with a background) should not cost that much. The time
went into Mega Bezel features we never show (cabinet, LEDs, decals, night lighting, debug text):
its passes read hundreds of parameters at run time, so the compiler keeps all their code. With
the parameters as constants it drops that code by itself. Approved, and the four presets replaced
under the same names (a saved choice keeps working).

- **Sources**: the full presets and our passes are in `config/shaders_src/eternal-poison`;
  `python tools/make_presets.py` makes `config/shaders/eternal-poison` from them. The sections
  below describe the sources.
- **Notices**: each made file starts with the author and licence comments of every file it came from
  (some are MIT or NVIDIA, not Mega Bezel's GPL): the cut must never drop them.
- **CRT Consumer / Lottes**: 5 passes (`shaders/crt-tv`: info cache, screen coordinates, frame,
  CRT shader, combine) instead of 12. Left in the menu: the CRT shader's own sliders and 14 of the
  frame's (`KEEP` in the tool).
- **Mega Bezel** (tools/trim_preset.py `--crt`): the same 14, the reflection amount and the CRT's
  own. The debug text pass (7 s alone) only fed the start-up logo, which is off: both gone.
- **Background**: outside the TV the presets are transparent (`eternal-poison: transparent-outside`),
  so the program draws [Video] background first, as for FSR: its sliders are live and nothing
  compiles again. The frame's coverage is alpha, as 1 - (1 - a)^(1/2.2), so black shadows blend
  right on encoded colours. The wall is 2.6 % smaller than Mega Bezel drew it (its zoom); without
  a background picture: black, not its carbon. Other Mega Bezel presets a player adds still get
  the picture as their BackgroundImage.
- **CRT Consumer's mask at 4K**: it was drawn in single window pixels and vanished at 4K (the
  scanlines are off above 400 lines, so the mask is the whole effect). It now grows in whole steps:
  1x below 1620 lines, 2x at 4K, 3x from 2700. 1080p and 1440p unchanged to the pixel.
- **Measured** (RTX 5070 Ti, no cache; compile, then GPU time at 4K): Consumer 14 -> 0.7 s, 1.3 -> ~0.9 ms;
  Lottes 13 -> 0.8 s, 1.7 -> 1.0 ms; Mega Bezel standard 18-20 -> 1.3 s, 1.7 -> ~1.0 ms; smooth
  20-22 -> 1.8 s, 3.2 -> ~2.0 ms.
- **Pictures** (title): the game's picture within 1 level for Consumer and Lottes, up to 6 for Mega
  Bezel (grain). Not checked: HDR, a weak graphics card.

### A TV frame for our CRT shaders (2026-12-15)

Owner: Mega Bezel's frame around CRT Lottes and CRT Consumer, without reflection; then
("looks awesome") only these: the frameless versions were removed the same day.
`crt-lottes.slangp` and `crt-consumer.slangp` are now the framed ones, so a player's saved
choice keeps working. Sections below that describe the frameless presets
(`crt-consumer-noflicker.slang`, `crt-lottes-transparent.slang`) are history; the program
still supports `transparent-outside` for any preset that carries the comment.

- **Chain** (12 passes, against 24 in Mega Bezel's STD-NO-REFLECT): its info cache, our CRT shader in
  place of all its CRT passes (alias `CRTPass`), then its tube, frame and combine passes.
  Three 1x1 stock passes exist only because its combine pass names them (debug views).
- **The curve**: `shaders/bezel-screen-coord.slang` writes where each pixel falls on Mega
  Bezel's screen (`ScreenCoordPass`: xy curved, zw flat; 32-bit floats, as half floats
  are too coarse near 1). Our shaders read it instead of their own Warp, so the picture always
  follows the frame and Mega Bezel's size, position and curvature settings work.
  Their own curvature settings (and Consumer's corner ones) are removed.
- **Passes**: `shaders/crt-lottes-bezel.slang`, `shaders/crt-consumer-bezel.slang`. Their output
  is linear (power 2.2): Mega Bezel encodes at the end.
- **Settings**: Viewport Zoom 102.6 as our Mega Bezel presets; Consumer's values as before
  (the owner's); Mega Bezel's own vignette off.
- The program treats them as Mega Bezel (the file names Mega_Bezel): the whole window, and
  [Video] background as its BackgroundImage.
- Met: Direct3D refuses Consumer's glow loops (samples with gradients) after an early
  `return` that depends on the pixel: mask at the end instead. game.log cuts the message
  before the error itself; only warnings show.
- Checked (title, present shots) at 1920x1080 and 3840x2130, with the carbon background and the
  wall: frame and curve as Mega Bezel's, mask even, mean colours within 1.2/255 of
  the frameless presets. First compile about 35 s with several runs at once (Mega Bezel STD: 38 s in the
  same batch); cached afterwards. Not measured: frame cost on a weak graphics card.

### Mega Bezel backgrounds from the game's art

Mega Bezel draws a carbon-fibre picture behind its TV (`BackgroundImage` in its
presets). `tools/bezel_bg.py` makes pictures from the player's own disc files, in
`shaders/eternal-poison/backgrounds/<name>.png`. At first it also wrote a preset
`mega-bezel-<name>.slangp` (`#reference` to a Mega Bezel preset plus `BackgroundImage
= "backgrounds/<name>.png"`; librashader takes the override, checked 2026-12-08 with a
plain magenta picture); since [Video] background reaches every Mega Bezel preset (below)
that option is gone.

- `--style art --picture gaNNN`: a gallery picture (`/dmap/gallery/ga001-103.tm2`,
  640x448 in a parchment frame): the art inside the frame (found by its dark pixels;
  a fixed inset for light sketches), filling the screen, blurred (28 px at 4K: the
  sources are small, some nearly pixel art), darkened (0.55) and vignetted.
- `--style lace --colour gold|blue`: the title screen's lace border (`/dmap/title/tit_bg00.tm2`,
  top edge; it repeats every ~63.5 texture pixels, two repeats are resampled to a
  128-pixel tile) turned on its side: a strip down each side of the screen, points
  towards the TV, on near-black. Drawn as a shape (the lace's brightness scaled up 8x
  smoothly, cut at a level, filled with one colour): sharp at 4K, no seams from the
  source's lighting. Blue: the same lace in the dialog boxes' teal (their own blue
  ornament in `ev_win0` is a small one-off piece that does not repeat).
- `--style wall`: the menus' stone wall with the round gold ornament
  (`/status/sbg000.tm2`), its left half and its mirror, so an ornament sits at each
  side.

With the TV in the middle only the sides show (about 15% of the width each side, and
thin strips at the top and bottom), so pictures with interest at the edges work best.
Owner's verdict (2026-12-08): the wall works great and is the default style; the
gallery pictures (ga037 red castle, ga030 dark forest) are too covered by the TV to be
worth it (removed from dist; the style stays in the tool). Game art:
never shipped or committed; the setup step should run it like the button prompts
(open). Mega Bezel's own background parameters (brightness, opacity, ...) stay on the
Shader page. The lace style (the title's border as side strips, gold or blue) was made
the same day; the owner kept only the wall (2026-12-09).

### A background with any shader: [Video] background (2026-12-09)

For presets without a bezel (crt-consumer-nobloom) the bars around the picture were
black. `[Video] background` (settings menu, Shader page: a list of the PNGs in
`shaders/eternal-poison/backgrounds`) names a picture the presenter draws over the
whole window before the picture or the shader's picture (d3d.c background_draw):
scaled to cover the window, centred, linear with mipmaps (GenerateMips: the 4K wall
stays clean at 1080p), loaded with WIC when the setting changes (live). Not drawn under
a Mega Bezel preset (it covers the window; it gets the picture as its own, below), nor with an
HDR preset (it writes the back buffer directly; the background would be in the wrong
colour space). Works because shaders_draw only touches the picture's area (the
OutputSize fix). F12 screenshots stay the picture alone. Checked (present shots,
title): nobloom at 1920x1080 and 3840x2160, and no shader. With integer scaling the
top and bottom bars show the wall's middle too (where its halves meet).

Curved screens (owner, 2026-12-09: black borders around nobloom's curved edge): the
shader painted everything outside its curved, rounded screen opaque black, over the
background. `shaders/crt-consumer-noflicker.slang` change 2 writes alpha = its corner
factor (0 outside the screen; the colour was already multiplied by it, so it is
premultiplied) and the preset carries the comment `eternal-poison: transparent-outside`.
For such presets (shaders.c preset_transparent, opt-in because other shaders leave
anything in alpha) the picture texture is blended over the target (d3d.c, ps_alpha with
ONE / INV_SRC_ALPHA) instead of copied. Checked at 1920x1080 and 3840x2160: the wall
shows up to the curved, rounded edge, smooth.

CRT Lottes the same way (owner, 2026-12-12: the same black border around its curved
picture): `eternal-poison/crt-lottes.slangp` is now a full preset with our copy of the pass,
`shaders/crt-lottes-transparent.slang` (the collection's crt-lottes.slang plus alpha =
coverage of the warped screen, anti-aliased over about one output pixel with fwidth,
colour premultiplied), and the `transparent-outside` comment. Settings stay the
collection's defaults. Also: a transparent-outside preset now always draws into its own
texture and is blended (shaders.c), so the corners outside the curve show the background
when the picture fills the window too (before, the shader then drew straight into the
window and the corners stayed black; crt-consumer had the same). Checked (present shots):
3840x2054 with side bars and 1280x896 filling the window, the scene background up to the
curved edge, smooth, no dark rim.

### Scene backgrounds, brightness, blur, Mega Bezel (2026-12-09)

- **Pictures**: `tools/bezel_bg.py --all` makes the wall plus the owner's nine scene picks
  (`--style scene`: ev000 ev001 ev002 ev004 ev102b ev103 ev109 ev113 from `/dmap/ev/`,
  640x448 event backdrops, and the map sky m020020sky02b; flattened on black, Lanczos
  cover-scaled to 1920x1080). The Shader page's Background list shows every PNG in
  `backgrounds/` by name.
- **`background_brightness`** (0-100 %) and **`background_blur`** (0-100), sliders on the
  Shader page, live. d3d.c: a two-pass Gaussian (`ps_blur`) into two cached textures,
  redone only when the window size, a slider or the picture changes. It works at the mip
  level that is still at least the shown size, sigma = blur/100 x 4% of the window
  height (at most 6 texels at that level, radius at most 40), so 4K costs no more
  than 1080p.
- **Mega Bezel gets the same picture** (owner, 2026-12-09: its brightness and blur were
  "quite offset" from ours; POTATO drew the picture over the game). When the preset is
  Mega Bezel (its parameters include HSM_BG_BRIGHTNESS) and a background is set, d3d.c
  background_feed waits until the picture, both sliders and the window size have rested
  for 0.5 s, reads back our processed picture (blurred, darkened) and writes it as a PNG
  in %TEMP% (its own thread; the last two kept, deleted at exit). shaders.c then compiles
  the chain again through a wrapper preset (`%TEMP%\eternal-poison-bg-<pid>-<gen>.slangp`:
  `#reference` to the chosen preset by absolute path + `BackgroundImage` = that PNG,
  deleted after the compile); the old chain draws until the new one is ready (~1.3 s
  with the shader cache, 11-18 s without). Unprocessed (100 %, blur 0): the file itself,
  no extra compile. Measured: its side strips within 0.4/255 of nobloom's at 50 % / blur
  60 (the rest is its own edge vignette).
  - Until then the sliders are previewed with its own parameters, relative to what its
    picture already has: HSM_BG_BRIGHTNESS = 100 x (b/b0)^2.2 (it scales linear light)
    and HSM_BG_MIPMAPPING_BLEND_BIAS = (blur - blur0)/100 x 5 (a coarser mip level).
  - POTATO's picture is a baked frame with a hole for the screen, drawn over it
    (HSM_POTATO_SHOW_BG_OVER_SCREEN 1): set to 0, so ours lies under the screen.
  - Tried first: Mega Bezel's own background off (HSM_BG_OPACITY 0) and its picture
    blended over ours. Its layer pass composites premultiplied but then sets alpha to 1
    (bezel-images.inc, or a reflection mask), so its output has no coverage: black
    around the TV. Before that: only its brightness and mipmap-bias parameters, never
    quite ours.
- Checked at 1920x1080 on the title: nobloom sharp and at 50 % / blur 60; Mega Bezel
  SMOOTH-ADV and POTATO at 50 % / blur 60 (POTATO: the whole picture, ours under it).

## How it works

| Piece | File | What |
| --- | --- | --- |
| librashader loader | `runtime/third_party/librashader/` | C API headers 0.12.0 (MIT); `librashader_ld.h` loads the DLL at run time (no link dependency) |
| Shader module | `runtime/src/shaders.c/.h` | `shaders_start(device)` / `shaders_reload()` (settings menu): compiles the preset on its own thread (librashader's *deferred* creation: GPU set-up recorded on a deferred context; requests numbered, a stale result is freed); `shaders_draw(...)`: swaps in a finished chain (frees the old one, submits the set-up once), then draws each frame through the chain into a viewport; `shaders_pending()` (only the start-up compile), `shaders_compiling()`, `shaders_failed()`, `shaders_toggle()` (F8); parameters: listed at compile (`preset_get_runtime_params`, sorted by the passes' `#pragma parameter` order), saved values from `shader_params.ini` set on the new chain, `shaders_param_*` for the menu (`d3d11_filter_chain_set_param`, live) |
| Shader page | `runtime/src/overlay.cpp` `page_shader` | sliders, Reset, Reset all; side-panel layout while it is open |
| Presenter | `runtime/src/d3d.c` | calls `shaders_start` at the end of `d3d_init`; in `d3d_present`: while pending, black + "Compiling shader..." (GDI text in a texture); else `shaders_draw` into the picture's area (or the whole back buffer for Mega Bezel presets, `shaders_whole_window`), falling back to its own blit |
| Start-up wait | `runtime/src/gfx.c` `gfx_wait_shader`, called in `main.c` after `gfx_init` | keeps the window alive and the message on screen until the shader is ready, before the game is loaded and its clock started (otherwise the title music played behind the message) |
| Settings | `runtime/src/config.c` | `[Video] shader` (`EP_SHADER`); the area follows the preset (Mega Bezel: window) |
| Checking output | `present_shot_N.png` | with every screenshot (script `shot` step, `EP_SHOT`): the swap chain's picture, shader included, next to `shot_N.png` (the GS picture) |

Decisions:
- **Shader cache optional, off by default** (`[Video] shader_cache`,
  `EP_SHADER_CACHE`; owner 2026-12-08): librashader keeps it in
  `%LOCALAPPDATA%\librashader\librashader.db.1`, against the "nothing outside
  the game folder" goal, so the player chooses; the menu row says "creates a
  folder in AppData" and the help text gives the path. The place is fixed in
  librashader (librashader-cache `get_cache_dir`: platform_dirs AppDirs, no
  setting, nothing new in 0.12.1); moving it would need our own build of the
  DLL. The file is shared with any other program using librashader (on the
  owner's PC one from 2025 already existed). Measured (title, start-up compile):
  MBZ__3__STD 18.5 s without, 1.1 s from the second load; MBZ__0__SMOOTH-ADV-GLASS
  11.2 s -> 1.1 s; about 15 MB of cache per Mega Bezel preset. Light presets
  compile in 0.2 s either way.
- **Runtime loading only when a shader is set**: no DLL needed otherwise;
  an ABI mismatch is detected by `librashader_ld.h` and logged.
- The source is the game's whole output picture at its native size
  (640x448 here); `frames_per_second` 59.94 (NTSC).

## Packaging and licences

- `librashader.dll`: official release build (GitHub releases of
  SnowflakePowered/librashader; 0.12.0 has prebuilt Windows zips, later tags
  may not). MPL-2.0: ship it unmodified with a note naming the licence and the
  source (`licenses/librashader.txt` is that note, with the MPL 2.0 text beside it; the
  package puts it in `game/` and `licenses/`). The headers are MIT.
- The shader collection (libretro/slang-shaders, ~79 MB without `.git`): every
  shader has its own licence (many GPL, some MIT / public domain). Ship a
  chosen set, with their licence headers intact, rather than the whole
  collection.
- `tools/make_package.py` copies `librashader.dll`, `librashader.txt` and the packed
  `shaders/` into the package's `game/` folder, and the licences into `licenses/`.

## Reuse in another port

1. Copy `shaders.c/.h` and `runtime/third_party/librashader/`; add
   `shaders.c` to the build (no extra libraries: the DLL is loaded at run time).
2. In the presenter (Direct3D 11): `shaders_start(device)` after the swap
   chain exists; per frame `shaders_draw(dev, ctx, picture_srv, w, h, rtv,
   x, y, w, h)` and draw yourself only when it returns 0; show something while
   `shaders_pending()`.
3. Before the game starts: wait while `shaders_pending()`, presenting and
   pumping window messages (`gfx_wait_shader`).
4. A setting (`shader`) and a toggle key; bezel presets get the whole window.
5. Another graphics API: librashader has Vulkan, OpenGL, D3D12 and Metal
   runtimes with the same preset handling; only `shaders.c`'s create/frame
   calls change.

## Pitfalls met

- **The shader's OutputSize was the window's, not the picture's** (owner's 4K
  report, 2026-12-08: a green band down the right of the picture with
  crt-consumer-nobloom, Mask Type 4). librashader gives the final pass the size
  of the whole render target as OutputSize even when the viewport is smaller, and
  masks are laid out from `vTexCoord * OutputSize`: with a 4:3 picture in a 16:9
  window every mask was stretched by 4/3 (a 2-pixel magenta/green mask drawn
  m-m-G, every 3 pixels), and at 3840x2160 (exactly 4/3) every third pixel sat on
  a rounding edge that flipped part-way across, turning that strip green.
  RetroArch's OutputSize is the picture's. Fix (`shaders_draw`): when the picture
  is smaller than the target, the chain draws into a texture of the picture's size
  (the target's format) and it is copied into place (CopySubresourceRegion);
  a whole-window preset (Mega Bezel) draws straight into the target as before. Checked with
  the column pattern at 1920x1080 and 3840x2160: m-G-m-G everywhere. Colour and
  brightness measurements made before (crt-consumer-nobloom at 1280x896, picture
  1195 wide, OutputSize 1280: a 7% stretch) are close but not exact.
- Reproducing a resolution: `EP_WINDOW_SIZE=3840x2160` opens the (minimised) test
  window at that client size (Windows may cut it to the screen: 3840x2130 here);
  present_shot_N.png is then that size.

- Test runs with a heavy preset: the start-up wait for the compile (Mega Bezel
  11-18 s without the cache) trips the watchdog's HOST_HUNG (10 s); pass
  `-e EP_WATCHDOG=0` for such runs.

- librashader 0.12 parameters: `libra_preset_param_t.initial` is already the
  preset's value (or the pragma default); `preset_get_param` returns success
  **without writing** for parameters the preset file does not set (stale values
  showed in the first Shader page); `preset_set_param` likewise only changes
  values the preset sets, so saved values go to the built chain with
  `d3d11_filter_chain_set_param`. The list comes in hash order. A preset can sit
  outside its pragma range (glow_str 0, min 0.0001): the slider range is widened.

| symptom | cause | fix |
| --- | --- | --- |
| seconds of black screen with the menu music playing | compiling on the first presented frame blocks presenting; the game runs on | compile on a thread from start-up (deferred creation), wait before starting the game |
| bezel presets squeezed into the 4:3 area | they want the whole window and keep the shape themselves | the program gives Mega Bezel presets the window |
| bands and vertical stripes with CRT shaders on a 4K screen, picture smaller than expected | the program was not DPI-aware: with Windows scaling at 150% it got a 2560x1440 virtual screen and Windows stretched the result to 3840x2160, so the shader's scanlines and mask were resampled (RetroArch is DPI-aware) | main.c: SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2) at start; game.log "picture:" line gives game size, shown size, window size |
| bands across CRT scanlines (moire) | the 448-line picture scaled by a fraction (stretch: 2160/448 = 4.82 on a 4K TV): scanlines of uneven thickness | `[Video] scale = integer` (width and height whole multiples); Mega Bezel presets (drawn over the whole window) have their own integer-scale parameters |
| Mega Bezel oversaturated with HDR on | librashader reports float final passes as HDR (scRGB); Mega Bezel's output is SDR | HDR preset only with HDR10 output or a pass reading `HDRMode` (docs/HDR.md) |
| screenshots do not show the shader | they come from the GS picture, before presenting | `present_shot_N.png` reads the swap chain |
| `"\\"` in C strings broken by a patch script | heredoc + Python raw string | edit C sources with the Edit tool (docs/AGENT_GUIDE_DRAFT.md) |

Open (not needed for the goal): presets tuned for 240-line sources may treat
448 lines as interlaced. HDR presets (shaders/hdr): on an HDR display they write
HDR10 themselves (docs/HDR.md). The settings menu (F1) lists the presets.
