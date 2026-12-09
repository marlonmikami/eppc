# eppc - Eternal Poison PC

A native Windows port of **Eternal Poison** (PlayStation 2, Flight-Plan / Atlus
USA, 2008), made by **static recompilation**: the game's own MIPS code is
translated into C and compiled for x86-64, and a runtime stands in for the
PS2's kernel and hardware. Over time, recompiled functions can be replaced
with hand-written (decompiled) code.

> This project contains no game code or data. You need your own disc image of
> the North American release (**SLUS-21779**); the fan-made undub of it (Japanese
> voices, "Undub v1.1a") works too. Everything derived from it is
> produced on your machine and never committed (`build/`, `generated/`,
> `dist/` are git-ignored).

## Features

What the port does beyond running the game:

- **Runs natively at 60 fps**: game logic and rendering, with no emulator in between.
- **GPU renderer**: the PS2's graphics chip (GS) is emulated in Direct3D 11
  compute shaders, working on a copy of its 4 MB video memory exactly like the
  hardware, so effects that draw into memory and read it back just work.
  Verified pixel-identical with the software renderer on thousands of frames.
  ([how it works](docs/GPU_RENDERER.md))
- **Recompiled vector unit**: the PS2's VU1 microcode (3D transforms) is turned
  into native code too, with 4-wide SIMD arithmetic, about 4x faster than
  interpreting it. ([how it works](docs/VU1_RECOMPILER.md))
- **Graphics on its own core**: the PS2's graphics units (VIF1, VU1, GS) work
  beside the game, as on the console; the heaviest 3D scenes hold 60 fps.
  ([performance](docs/PERFORMANCE.md))
- **CRT and other shaders**: five RetroArch shader presets come with the game, tuned
  for it: CRT Consumer (best at 1080p), CRT Lottes, two Mega Bezel presets with a TV
  around the picture (best at 4K) and FSR sharp upscaling. Pick one in the settings
  menu; F8 (or the menu's Shader button) switches it off and on. Other RetroArch
  presets can be set in game.ini. For CRT presets, picture scale "integer" gives even
  scanlines.
  ([how it works](docs/SHADERS.md))
- **HDR** on HDR displays: the picture is expanded to HDR (whites at a set
  brightness, highlights up to the TV's peak), adjustable live in the settings
  menu.
  ([how it works](docs/HDR.md))
- **FPS counter**: "Show FPS" in the settings (Video) puts the frame rate in the top-left
  corner, in fullscreen too.
- **Short memory card screens**: the card answers at once here, so "Checking" / "Loading" /
  saving messages only flash by (can be turned off).
- **Saves work in PCSX2 too**: the saves folder's `mc0` is also a PCSX2 folder memory card
  (copy it into PCSX2's memcards folder, e.g. as `Mcd001.ps2`, and pick it as a folder card).
- **Readable conversation text**: the game draws the message box over its own text
  (grey, partly hidden, on a PS2 too); the port draws the text on top.
- **Background picture** (optional): instead of black bars around the picture, a picture made
  from the game's own art (the menus' ornament wall and nine scene backdrops;
  `tools/bezel_bg.py --all` makes them from your game files). Pick one in the settings,
  Shader page, Background, with sliders to darken and blur it. Mega Bezel presets use the
  same picture behind their TV and follow both sliders.
- **Sharper picture option**: the game blends every line with the one below (an
  anti-flicker filter for interlaced TVs, part of the original look, on by default);
  "Original anti-flicker filter" off in the settings (Video) gives a visibly sharper picture.
- **16:9 widescreen** (optional, in the settings menu; takes effect at the next start): the 3D view shows more at
  the sides, characters and portraits keep their shape, movies stay 4:3. Based on the
  PCSX2 widescreen patch by Arapapa, compiled into the recompiled code.
  ([how it works](docs/WIDESCREEN.md))
- **Movies with sound**: the PS2's MPEG decoder (IPU) is emulated.
  ([how it works](docs/IPU.md))
- **Quick start**: the company logos are skipped inside the game's own logo
  sequence (title music and all); the title appears about 4 seconds after launch,
  after the start-up loading. `skip_logos = false` plays them.
- **No disc image needed after the build**: the game files are extracted once
  into a `data` folder.
- **Settings menu** (F1, Esc, or Back + Start on a controller): pauses the game;
  remap the controller and keyboard buttons, change every setting, change the
  shader while playing or switch it on and off, restart or quit.
- **Settings file** (`game.ini`): changed by the settings menu, or edited with the game closed;
  delete it to get the defaults back. Renderer, graphics thread, logo skipping,
  volume, frame skipping, picture size (Stretch (4:3): as large as fits in the TV's shape;
  Stretch (keep aspect ratio): as large as fits with square pixels; Integer Scaling: the largest whole multiple that fits, best with CRT shaders), vsync (no tearing, without ever slowing the game), smoothing (on by default: even pixels at any window size), paths.
- **Saves as plain folders** (`saves\mc0`, one folder per save, as on a PS2
  memory card); existing PCSX2 memory card saves can be imported.
- **Fast forward** (Tab, or click the left stick on a controller; both can be changed in
  the settings menu's Controls page): the whole game runs 1.5x (adjustable) while music and
  voices keep their normal speed.
- **Keyboard and XInput controller** support.
- **Save backups**: at each start the memory cards are copied to `saves\backups\<date time>`
  when they changed since the last copy; the newest 10 are kept (settings menu, General).
- **Screenshots** (F12): the picture as shown (shader, widescreen and all, without the black
  bars, the FPS counter or the menu) as a PNG in the `screenshots` folder.
- **Pauses in the background**: when another window is in front (alt-tab, minimised) the game
  stands still and is silent; it can instead just mute, or keep running (settings menu, General).
- **Mouse pointer hidden** over the picture: always in fullscreen, in a window after 2 seconds
  without moving.
- **Crash reports**: a crash shows a message and writes a `crash_<date>.dmp` file (the program's
  state at the crash) next to `game.log`.
- **About page** in the settings menu: the version and the credits.
- **Seamless music loops**, sound effects and voices from the game's own sound
  banks.

Planned (see `goals.md` and `docs/ROADMAP.md`): higher rendering resolution
(upscaling), widescreen fixes for the menus,
button prompt styles, more readable subtitles, and in the long run frame rates
above 60.

## Status

The game boots, plays its movies and is playable from the title screen through
the story scenes and battles (moving, attacking, enemy turns, saving and
loading), including the optional 3D attack animations (with their shadows; a short slowdown at the end of some attacks remains).
Details: `docs/STATUS.md`.

| Part | State |
| --- | --- |
| Recompiler (decoder, function discovery, C generator) | done for this game (14,576 functions) |
| EE kernel: threads, semaphores, interrupts, alarms, timers | working |
| IOP (high level): file loading, memory card, controller, sound driver | working |
| Graphics: VIF1, VU1 (recompiled), GS on the GPU (software GS as reference) | working, 60 frames drawn per second |
| Movies (IPU) | working |
| Sound: music, sound effects, voices, movie sound | working |
| Memory card | host folders, load and save work |

## Running

After building (below), run `Eternal Poison Recomp.exe`. It reads the game files from
the `data` folder next to it (or, without one, the disc image in
`place_game_iso_here/`). Settings are in `game.ini`, created on the
first start. The first start after an update takes a few seconds longer while
the GPU shaders are prepared.

Keyboard: arrows, Enter = Start, Backspace = Select, Z/X/A/S =
Cross/Circle/Square/Triangle, Q/W = L1/R1, 1/2 = L2/R2. Tab = fast forward
on/off (L3, clicking the left stick, on a controller). F11 or Alt+Enter = borderless fullscreen on/off. F12 = screenshot
(into the `screenshots` folder). F8 = shader on/off.
F1 or Esc (Back + Start on a controller) = settings menu.

### Button prompts (optional)

The game shows PlayStation buttons. Xbox buttons can be put in their place, but
they are not shipped: the game's own menu pictures have to be edited, and those
stay on your machine. Off by default ("Xbox button prompts" in the settings,
Video). To make them:

1. Download Arks' free **Xbox Buttons** pack: <https://arks.itch.io/xbox-buttons>,
   and unzip it (the folder `XBOX BUTTONS - Premium Assets`).
2. Run (Python with Pillow; `data` is the folder with the game files):

   ```sh
   python tools/prompt_paste.py config/prompt_layout.json config/prompts/xbox.json \
       "<game folder>/data/DATA" "<game folder>/mods/prompts" --icons "path/to/XBOX BUTTONS - Premium Assets"
   ```
3. Turn "Xbox button prompts" on and restart the game.

With the setting on but no `mods/prompts` folder, the game keeps its own
prompts (`game.log` says so). Button pictures: "UI Elements" by Mikkel Julian
'Arks' Petersen (Arks @ScissorMarks).

No console window opens; everything the game reports goes to `game.log` next to
the program. If the game has to stop (a missing disc image, a crash) a message
box says so; keep `game.log` (and after a crash the `crash_<date>.dmp` file next
to it) for a bug report.

## Building

Requirements: Windows 10/11 x64, Python 3.12+, CMake 3.25+, Ninja, and
[llvm-mingw](https://github.com/mstorsjo/llvm-mingw) 20260922 (ucrt, x86_64)
unpacked into `tools/toolchain/`.

```sh
tools/build_from_iso.sh "path/to/Eternal Poison (USA).iso"   # -> build/Release/
```

The program icon is `assets/ep_icon.ico`, our own artwork ("EP" in the style
of the game's logo; `tools/make_icon.py` draws it from the font Pirata One,
SIL Open Font License, in `assets/fonts/`).

That one command takes the executable out of your ISO, recompiles it, builds
the program, and extracts the game files into `build/Release/data` (2.6 GB);
from then on the ISO is no longer needed. The executable must be the retail one
(PCSX2 CRC `2BE55519`).

**Undub:** "Eternal Poison (USA)(Undub v1.1a)" has the same executable; only
`DATA/SOUND.DAT` and `DATA/MOVIE.DAT` (and their `.HED` indexes) differ: the
Japanese voices and movie audio. Build from it the same way to play with Japanese
voices. With several images in `place_game_iso_here` the game takes the first by
name and logs which; `iso` in game.ini ([General]) chooses.

The steps separately: `tools/extract_disc.py <iso> build/disc --elf-only`,
`recomp/codegen.py build/disc/SLUS_217.79 generated --patches config/code_patches.txt`, `tools/build.sh`,
`tools/extract_iso.py <iso> build/Release/data`.

## How it works

- `recomp/`: the recompiler. `r5900.py` decodes instructions, `program.py`
  finds functions without symbols (call targets, pointers, tail calls, switch
  tables), `codegen.py` writes one C function per game function.
- `runtime/include/ps2cpu.h`: the EE register file and the primitives the
  generated code uses (memory, FPU with PS2 float rules, MMI, VU0 macro ops).
- `runtime/src/`: memory and hardware registers, the EE kernel, SIF, the IOP
  modules in high level (`iop_*.c`), audio, the IPU, settings, Direct3D 11.
- `runtime/src/gs/`: GIF, VIF1, VU1 (interpreter and recompiler), the GS in
  software and on the GPU.
- `tools/`: build and extraction scripts, `gsreplay` (replays PCSX2 GS dumps),
  VU1 recompiler, disassemblers, profilers.
- `docs/`: status, roadmap, the technical write-ups, test scripts;
  `PS2_PORT_PLAYBOOK.md`: everything learned, for porting other PS2 games the
  same way.

The design follows the same split as
[ico-pc](https://github.com/nathanialf/ico-pc) (game code compiled natively,
hardware and Sony libraries replaced underneath), except that the game code is
recompiled instead of decompiled.

## Legal

Eternal Poison is © 2008 Flight-Plan / Namco Bandai Games, published in North
America by Atlus USA. This project is not affiliated with them or with Sony
Interactive Entertainment. MPEG code tables in
`runtime/src/ipu_tables.h` partly come from pl_mpeg (MIT licence).
