# Goals & Features

The owner's list of features for the port. Tick an item when it is complete;
partial progress is noted on the item.

## Necessary

- [x] Single executable: builds the game on first run (iso finder, unless found in the specified folder), just runs the game after that
- [x] Easy updates: Unzip over the old folder
- [x] Being fully portable: everything is saved in the same folder as the game. Shader cache has an option to save into AppData for better performance
- [x] Borderless fullscreen: F11 / Alt+Enter, and a setting to start in it
- [x] Settings interface: remap buttons, choose ini options, shader control and about page. (F1 or esc, select + start)
- [x] Performance: Run at 60 fps at least
- [x] Save location: the `saves` folder next to the program
- [x] Runs well on modest PCs
- [x] Controller support: Xbox, PS5, Others

## Bonus

### Technical

- [x] Supports the undubbed version
- [x] Detailed fps and performance overlay
- [x] Testing tools: a thread checker
- [x] Suggest graphical settings on first load
- [x] Rumble support
- [ ] Work with CHD file
- [ ] Mod loader? (translations, textures, ost?)
- [ ] Cheat options?
- [ ] Auto updater?
- [ ] Easy, copy/paste import PCSX2 memory cards
- [ ] Targeted decomp: rewrite parts of the game as readable C where a feature needs it (function override + names file first; docs/STATUS.md)
- [ ] Discord integration? On hold (owner, 2026-12-07: later, given the grey area). Route when wanted: Rich Presence over the local IPC pipe (no SDK), needs an application the owner registers in the Discord Developer Portal (its ID; name = what "Playing" shows); no-code option: Discord's Registered Games list.
- [ ] Renderer? (Vulkan? DirectX?)
- [ ] Look into running on Linux
- [ ] Look into running on Mac
- [ ] Testing tools: savestate-like snapshots
- [ ] Testing tools: a bug-report mode for players
- [ ] Testing tools: sound-to-image tool
- [ ] Can we use select as a hotkey button? Game doesn't use it
- [ ] Supports the Japanese version

### Performance

- ~~Skipping re-uploads of textures that haven't changed~~ (tried, not worth it)
- [ ] Splitting that graphics thread in two
- [ ] Running VU1 programs in parallel
- [ ] Reusing VU1 results when the inputs repeat
- [ ] VU1 on the GPU

### Quality of life / Gameplay

- [x] Skip logos: skips through the game's own logo sequence
- [x] Fast forward: speeds up the gameplay while the audio still plays at the correct speed (Toggle/Hold)
- [x] Faster loading of saves
- [x] Speed up dialog (being able to press X to skip sooner)
- [x] Being able to press Y to see an enemy's weakness while targeting with an attack
- [x] Make the menu look like it's a part of the game?
- [x] A way to listen to the soundtrack?
- [x] Quicker, consistent menus, improved menuing in general
    - [x] Pressing [CROSS] starts the game
    - [x] Pressing start selects item on main menu
    - [x] Consistent menu headers
    - [x] Faster menu transitions
    - [x] Gallery drawn in the same way as other pages
    - [x] Consistent prompts
    - [x] Hide all "reading memmory card" messages
    - [x] Bring the F1 menu up to standard
- [x] Dialogue history
- [ ] Fade to black before 3d animations?
- [ ] Automatic fast forward on enemy turns?
- [ ] Tooltips for the game's many cryptic icons (find the game's manual for their meanings)
- [ ] More save slots?

### Graphics

- [x] CRT shaders: CRT Consumer, CRT Lottes, two Mega Bezel presets and FSR are included. Some CRT shaders expect the stretched full-window image and keep the aspect themselves, others scale with the game image; decide per shader.
- [x] 16:9 widescreen (PCSX2 patch (Arapapa))
- [x] HDR support: an SDR-to-HDR expansion with brightness / peak / saturation in the settings menu
- [x] Button Prompts:
    - [x] Xbox
    - [x] PlayStation
    - [x] Nintendo
- [x] CRT border around the non Mega Bezel shaders
- [x] Support the community's HD texture pack
- [x] Upscaling the button prompts
- [ ] Controller prompts that follow remaps
- [-] Higher rendering resolution and PCSX2-like graphics options (The game doesn't benefit much from it)
- [-] Sharper text: work on having smoother text (turn off anti-flicker, lots of baked-in fonts)
- [ ] More than 60 fps (maybe? Game does not benefit much from that)
- [ ] Widescreen for the menus the patch leaves stretched (menu windows and text, battle unit bar) (maybe? Game is almost all 2D, doesn't benefit that much from being played in 16:9)
- [ ] Depth effects on the 3D maps? (very small gain)
- [ ] Make my own texture pack? (Distributed separately)

### Fixes from the original game

- [x] Readable conversation text: fix a bug in the original game that had the text during conversations almost unreadable
- [x] Texture issues
    - [x] Dialogue lace texture overlapping issue
    - [x] Uzaporium bottom texture had gaps in it
    - [x] Uzaporium rope texture had a dark shadow in it
    - [x] Some letters had odd visual artifacts beneath them

### Issues to look into

- [x] Slight choppiness when walking up and down the stairs
- [x] Lottes shader black border
- [x] Mega Bezel loads twice?
- [x] F1 menu with animations
- [ ] More than 60 fps: keep the game logic at a fixed 60 per second and draw extra frames that blend positions and the camera between the last two logic frames
- [ ] Don't send start to the game if I'm pressing select.
- [ ] Could we get subtitles?