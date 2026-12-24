# eppc - Eternal Poison PC

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

A native Windows port of **Eternal Poison** (PlayStation 2, Flight-Plan / Atlus USA, 2008), made by **static recompilation**: the game's own MIPS code is translated into C and compiled for x86-64, and a runtime stands in for the PS2's kernel and hardware. Over time, recompiled functions can be replaced with hand-written (decompiled) code.

This port is being developed with great care for accuracy, while also adding quality-of-life changes, fixing bugs in the original game, providing modern graphical features and making sure that it runs well even on modest hardware configurations.

> This project contains no game code or data. You need your own disc image of the North American release (**SLUS-21779**); the fan-made undub of it (Japanese voices, "Undub v1.1a") works too. The Japanese release (Poison Pink) is not supported. Everything derived from it is produced on your machine.

## Features

What the port does beyond running the game:

### Graphical

- **Runs natively at 60 fps**: game logic and rendering, with no emulator in between.
- **Two GPU renderers**: "GPU (fast)", the default, draws with the graphics card's own hardware and runs well on laptops and integrated graphics; "GPU (exact)" reproduces the PS2's drawing exactly and needs a stronger graphics card. The picture is the same to the eye. Choose in the settings menu (Video).
- **Higher internal resolution (WIP)**: with "GPU (fast)", the game can be drawn at 2x to 6x the PS2's resolution (up to about 4K), for sharper 3D, edges and effects (Video, "Internal resolution"; Native by default).
- **16:9 widescreen**: based on the PCSX2 widescreen patch by Arapapa.
- **Performance overlay**: press F3 (can be changed, also to a controller button) to cycle between off, the frames per second in the corner, and a detailed view with frame times and a graph, for when something feels off; also in fullscreen.
- **Button prompts for your controller**: the game shows Xbox, modern PlayStation or Nintendo buttons, picked automatically from the controller in use, or the original PS2 ones. Can also be set by hand.
- **CRT and other shaders**: five RetroArch shader presets come with the game, tuned for it: CRT Consumer, CRT Lottes, two Mega Bezel presets (best at 4K) and FSR sharp upscaling. F8 turns the shader off and on.
- **Background picture**: instead of black bars, a picture made from the game's own art can surround the game's image.
- **HDR** on HDR displays: the picture is expanded to HDR (whites at a set brightness, highlights up to the TV's peak), adjustable live in the settings menu.
- **Sharper picture**: the game's anti-flicker filter, which blends each line with the next to suit interlaced TVs and softens the picture on modern screens, is off by default (can be turned back on).

### Quality of life

- **A settings menu that fits the game**: drawn with the game's own art, font and sounds, read from your disc, and opening like the game's own menu screens. Remap the buttons and change the options without leaving the game.
- **Controllers**: Xbox, PlayStation (DualShock 4, DualSense) and Switch Pro controllers work without extra software, and so do many others. They vibrate where the game vibrates the PS2 controller, and briefly when you press Start on the title screen (can be turned off).
- **Quick start**: skips the company logos at startup (optional).
- **Fast forward**: speed up the game while music and voices keep their normal speed, at the press of a key, or while it is held (hotkey, speed and toggle or hold are configurable).
- **Readable conversation text**: fixes a bug in the original game that made dialogue text grey and hard to read.
- **Faster conversations**: you can mash through dialogue lines faster than before.
- **Dialogue log**: press triangle during a conversation to read back the lines so far, with who said them.
- **Monster info while targeting**: in battle, you are now able to press triangle while choosing the target of an attack, skill or combo to open that unit's status screen (previously only available from the free cursor).
- **Subtitles in the movies** (General > Movie subtitles).
- **Easier on the eyes at night**: the screen fades to black instead of flashing white when a 3D attack starts (General > Fade to black in battle).
- **Improved menuing**: the title's pages and the camp menus open and close without the long fades to black, the memory card's "Checking", "Loading" and "Creating save data" boxes are gone, every menu screen has the same header and button bar, Cross starts the game and Start chooses on the title menu (can be turned off if you prefer the game's default experience).
- **Jukebox**: a new title menu entry to listen to the game's music, listed by the soundtrack album's song titles. Play, pause and restart songs in a screen drawn in the game's own style (can be turned off).

## Status

This is a beta version, so expect some issues.

The game boots, plays its movies and is playable from the title screen through the story scenes and battles (moving, attacking, enemy turns, saving and loading), including the optional 3D attack animations. A full playthrough has not been completed yet.

## Running

You need 64-bit Windows 10 or 11 and a processor with SSE4.2 (Intel since about 2009, AMD since 2011).

1. Download the latest release and unzip it into a folder of your choice.

2. Run `Eternal Poison Recomp.exe`. On the first run, it looks for a disc image in the `place_game_iso_here` folder (or asks you to choose one) and builds the game from it. This takes a few minutes and needs about 4 GB of free space; afterwards, the image is no longer needed and can be deleted. The image can be an `.iso` or a `.chd` (made with chdman). Once the game is built, the same executable starts the game.

That's it!

Take some time to set up the game to your liking in the settings menu (F1 or Esc on the keyboard, Back + Start on a controller).

## Updating it

To update, unzip the new release over the old folder: your saves and settings are kept, and the game is rebuilt on the next start (no ISO needed).

## Building

Requirements: Windows 10/11 x64, Python 3.12+, CMake 3.25+, Ninja, and [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) 20260922 (ucrt, x86_64) unpacked into `tools/toolchain/`.

```
sh tools/build_from_iso.sh "path/to/Eternal Poison (USA).iso"   # -> build/Release/
```

That one command takes the executable out of your ISO, recompiles it, builds the program, and extracts the game files into `build/Release/data` (2.6 GB); from then on, the ISO is no longer needed.

The Xbox, PlayStation and Nintendo button prompts and the background pictures are made from the game's files by two separate scripts, which need [Pillow](https://pypi.org/project/pillow/) (`pip install pillow`):

```
python tools/prompt_paste.py config/prompt_layout.json config/prompts/xbox.json build/Release/data/DATA build/Release/mods/prompts
python tools/prompt_paste.py config/prompt_layout.json config/prompts/playstation.json build/Release/data/DATA build/Release/mods/prompts_playstation
python tools/prompt_paste.py config/prompt_layout.json config/prompts/nintendo.json build/Release/data/DATA build/Release/mods/prompts_nintendo
python tools/bezel_bg.py build/Release/data/DATA build/Release/shaders --all
```

**Undub:** "Eternal Poison (USA)(Undub v1.1a)" has the same executable; only `DATA/SOUND.DAT` and `DATA/MOVIE.DAT` (and their `.HED` indexes) differ: the Japanese voices and movie audio. Build from it the same way to play with Japanese voices. With several images in `place_game_iso_here`, the first by name is used.

## How it works

- `recomp/`: the recompiler. `r5900.py` decodes instructions, `program.py` finds functions without symbols (call targets, pointers, tail calls, switch tables), `codegen.py` writes one C function per game function.
- `runtime/include/ps2cpu.h`: the EE register file and the primitives the generated code uses (memory, FPU with PS2 float rules, MMI, VU0 macro ops).
- `runtime/src/`: memory and hardware registers, the EE kernel, SIF, the IOP modules in high level (`iop_*.c`), audio, the IPU, settings, Direct3D 11.
- `runtime/src/gs/`: GIF, VIF1, VU1 (interpreter and recompiler), the GS in software and on the GPU.
- `tools/`: build and extraction scripts, `gsreplay` (replays PCSX2 GS dumps), VU1 recompiler, disassemblers, profilers.
- `docs/`: status, roadmap, the technical write-ups, test scripts; `PS2_PORT_PLAYBOOK.md`: everything learned, for porting other PS2 games the same way.

## Legal

Eternal Poison is © 2008 Flight-Plan / Namco Bandai Games, published in North America by Atlus USA. This project is not affiliated with them or with Sony Interactive Entertainment. MPEG code tables in `runtime/src/ipu_tables.h` partly come from pl_mpeg (MIT licence).

Third-party work included (the full licence texts are in the release's `licenses` folder):

- Xbox and PlayStation button prompts: "UI Elements" by Mikkel 'Arks' Petersen ([Xbox Buttons](https://arks.itch.io/xbox-buttons), [PS4 Buttons](https://arks.itch.io/ps4-buttons)), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/); adapted to the game's textures when the game is built.
- Nintendo button prompts: "UI Elements" by Mikkel 'Arks' Petersen ([Switch Buttons](https://arks.itch.io/switch-buttons)), used with the author's permission; adapted to the game's textures when the game is built.
- Controller support: [SDL 3](https://github.com/libsdl-org/SDL) by Sam Lantinga and contributors (zlib licence).
- Settings menu: [Dear ImGui](https://github.com/ocornut/imgui) by Omar Cornut and contributors (MIT licence).
- Shaders: [librashader](https://github.com/SnowflakePowered/librashader) (MPL 2.0) running RetroArch slang shaders by their authors: Mega Bezel by HyperspaceMadness, CRT Lottes by Timothy Lottes, FSR by AMD, CRT Consumer, and the shaders they build on (licences in the `shaders` folder).
- 16:9 widescreen: based on the PCSX2 widescreen patch by Arapapa.
