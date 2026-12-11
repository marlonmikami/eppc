# Goals

The owner's list of features for the port. Tick an item when it is complete;
partial progress is noted on the item.

## Necessary

- [x] Single executable: simple on first run (iso finder, unless found in the specified folder), just runs the game after that
      (2026-12-09: "Eternal Poison Recomp.exe" at the package top, runtime/launcher: builds the game
      from the disc image on the first run and after updates, with a progress window, then Close Setup /
      Launch Game; afterwards it starts the game straight away. Updates: unzip over the old folder.)
- [x] Being fully portable (nothing goes into AppData or other external folders): settings, saves, caches,
      logs, screenshots and recordings all stay in the game's folder, wherever it is started from (2026-12-07).
      Outside our control: the graphics driver's own shader cache, Windows crash dumps.
- [x] Borderless fullscreen (F11 / Alt+Enter, and a setting to start in it)
- [x] Settings interface: remap buttons, choose ini options (owner confirmed 2026-12-07). In-game
      overlay (Dear ImGui): F1 / Esc / Back+Start (Select+Start) pause the game and open it; Controls
      page remaps the controller and keyboard per PS2 button, Video / Shader / Audio / General pages
      set the game.ini options (written at once; most live, the rest marked "after restart").
      Later (owner): trim the menus, fewer options. Progress 2026-12-09: Video and Shader pages
      grouped under headings, shader_area dropped (automatic), shader parameters behind
      "Show advanced".
- [x] Run at 60 fps at least (owner, 2026-12-07: battles, 3D attacks and the battle map hold 60;
      VU1 recompiler + the doubled battle-map frame fix)
- [x] Save location: the `saves` folder next to the program, no user choice (owner, 2026-12-07).
      Already how it works: saves\mc0 and saves\mc1 = memory card slots 1 and 2, one subfolder per
      save with the same files as on a real card. Open: drop the game.ini `saves` setting (keep
      EP_SAVES for the test runner); PCSX2 interchange: saves/mc0 works as a PCSX2 folder card (not yet tried by the owner); import from .ps2 cards planned.

## Bonus

- [ ] Renderer? (Vulkan? DirectX?) (moved from Necessary 2026-12-09; today: Direct3D 11, the GS on the GPU.
      2026-12-10: a third renderer that uses the GPU's drawing hardware is being built, "GPU (fast)",
      docs/HARDWARE_RENDERER.md. 2026-12-11: it draws everything the scripted routes show
      itself, within 3 shades of 255 of the exact renderer on the regression set, and holds 60 fps on
      the owner's laptop; not released yet. Left: the owner's new playthrough recordings as the
      final check (recorded 2026-12-11: dist/recordings 0-8; compared the same day: 40 dumps, largest
      difference 4 levels, none above 16); the default renderer since 2026-12-11 (owner).
      Next: textures from drawn surfaces, fewer target copies; polish in HARDWARE_RENDERER.md
      section 7)
- [ ] Tooltips for the game's many cryptic icons (find the game's manual for their meanings)
- [x] Skip logos: in the game's own logo sequence (2026-12-07; replaces the fast-forward hack)
- [x] 16:9 widescreen (2026-12-07, docs/WIDESCREEN.md): the PCSX2 patch (Arapapa) compiled in as code patches, [Video] widescreen live, movies 4:3. Checked with the owner's recordings.
- [ ] Widescreen for the menus the patch leaves stretched (menu windows and text, battle unit bar)
- [x] Shaders vs aspect: some CRT shaders expect the stretched full-window image and keep the aspect themselves, others scale with the game image; decide per shader
      (2026-12-09, owner: the five shipped presets decided; Mega Bezel draws the whole window, the
      others the 4:3 picture, chosen by the program, no setting)
- [x] Fast forward (don't mess with the music): Tab, music keeps its speed
- [x] 2x fast forward (without messing with the music): speed set in game.ini
- [ ] More than 60 fps (maybe?)
- [ ] Discord integration? On hold (owner, 2026-12-07: later, given the grey area). Route when wanted: Rich Presence over the local IPC pipe (no SDK), needs an application the owner registers in the Discord Developer Portal (its ID; name = what "Playing" shows); no-code option: Discord's Registered Games list.
- [ ] Look into running on Linux
- [x] CRT shaders (like RetroArch's: scanlines, shadow mask, curvature) (owner, 2026-12-07):
      any RetroArch slang preset through librashader, [Video] shader, F8 or the menu's
      "Shader: on/off" button, picked in the settings menu, compiled before the game starts
      (docs/SHADERS.md). [Video] scale = integer for even scanlines. Curated list decided
      2026-12-09: CRT Consumer, CRT Lottes (replaced CRT Royale the same day), two Mega Bezel presets, FSR, with the owner's settings
      as defaults (config/shader_list.txt; tools/shader_pack.py packs them, 9.9 MB). Also: a
      background picture from the game's art around the picture, with brightness and blur
      ([Video] background; Mega Bezel gets the same picture).
- [x] Readable conversation text (2026-12-07): it was grey because the game draws the message box over it (a bug in the game, PCSX2 too); a code patch draws the box first (a setting at first, always on since 2026-12-08). docs/STATUS.md
- [ ] Higher rendering resolution and PCSX2-like graphics options (after the hardware renderer, which makes it simpler).
      2026-12-11: started, up to 6x on "GPU (fast)"; design in docs/HIGH_RESOLUTION.md
- [ ] Sharper text: investigate how the game draws text (font textures vs text baked into images); with
      upscaling, glyphs from a high-resolution font or replaced font textures. The English font is found
      (logs/fonts/eng_font_ordered.png). Other text styles seen: the serif title menu, bold italic stat
      labels (ATK/STR...), outlined digits, vertical "ENTRY" on portraits, gradient text ("Starving"):
      map which come from the font and which from images (GS dumps of those screens: texture per sprite)
- [x] Xbox button prompts (2026-12-07; Nintendo dropped by the owner; setting [Video] button_prompts;
      open: the up/down d-pad places and a SELECT prompt in game, docs/STATUS.md): find the prompt textures (they come from the game's files, which
      the runtime loads itself, so replacements can be swapped in at load time); the owner provides the images.
      Found 2026-12-07: STATUS.DAT sysicn.tm2 (the icon sheet) and five menu images with icons baked
      in (sys027, sys009, sys040, sys021, sys004); see docs/STATUS.md. Converter and mods/ folder
      done; test sheet works in game. Route decided: ship only our own icon pictures + a layout
      file; the setup pastes them into the player's own textures (no game art distributed).
      2026-12-07: every texture with icons found (tools/icon_scan.py: 36 textures), Xbox A/B/X/Y
      pasted by layout (tools/prompt_paste.py), owner checked in game. Since done: shoulder buttons,
      START/SELECT (Menu/View), d-pad, borders removed, on/off setting (Xbox / the game's own).
      2026-12-09: the pack is CC BY 4.0, so the 12 pictures used ship with the package
      (config/prompts/xbox/, credited); the setup pastes them.
- [x] HDR on HDR displays (Windows Auto HDR did not pick the game up on the owner's OLED TV; an SDR-to-HDR
      expansion in the presenter, with brightness settings, like Auto HDR does). Built 2026-12-07
      (docs/HDR.md): [Video] hdr = auto switches to HDR10 when the display is in HDR mode;
      brightness / peak / saturation in the settings menu, live. Owner 2026-12-07: works without
      shaders and with most; Mega Bezel fixed (was taken for an HDR preset). Left open until the
      owner calls it done.
- [ ] Auto updater?
- [ ] Runs well on modest PCs (owner, 2026-12-10: 7 fps on the title on a Ryzen 7 5700U laptop with
      Vega 8 graphics. Fixed the same day: title and field run well; battles with 3D attacks ~30 fps,
      fine with battle animations off. Next: the hardware renderer, docs/HARDWARE_RENDERER.md.
      2026-12-11: with "GPU (fast)" (test build 1.0.0-beta.3-test.3) the laptop holds 60 fps
      everywhere tested, 3D attacks included (6.6-8.5 ms GPU per frame), and fast forward works
      well (owner). Done for players once "GPU (fast)" ships in a release)
- [ ] Targeted decomp: rewrite parts of the game as readable C where a feature needs it (function
      override + names file first; docs/STATUS.md)
- [ ] Import saves from PCSX2 memory cards (after the beta; for the README's planned features;
      docs/STATUS.md)
- [x] Supports the undubbed version ("Eternal Poison (USA)(Undub v1.1a)": Japanese voices and movie
      audio; same game executable, only the sound and movie archives differ; tested 2026-12-06)
