# The texture map

Which sprites each screen ("page") of the game uses, and where each part of a
sprite sheet is used. Use it before changing a game texture (button prompts,
translations, any mod) to know what else the change touches.

- `runtime/src/gs/texmap.c`: `EP_TEXMAP=1` records, at each script `shot` step,
  where every drawn texture comes from: `texmap_shot_N.json` next to `shot_N.png`.
- `tools/texmap.py`: merges runs into `config/texture_map.json` and answers
  the questions below.
- `config/texture_map.json`: the map (game paths, rectangles, page names; no game
  pixels, safe to commit). Annotated screenshots go to `logs/texmap/` (game
  pixels: never committed).

## How the game draws sprites (Eternal Poison)

A sprite sheet is a TIM2 picture (`/status/sys040.tm2`) with a sprite table next to
it (`/status/sys040.uad`, big-endian 16-bit numbers): `UAD\0`, the rectangle count
at byte 4, the sprite count at 6, the sprite list offset at 8, the file size at 10;
rectangles of 32 bytes from byte 16 (x, y, w, h, anchor x, anchor y); then one
offset per sprite, each sprite a list of (rectangle, 6) pairs ending in ffff. The map
keys are rectangles: `sys040.tm2#9` is rectangle 9, the d-pad at (224,112, 32x32).
The game asks for **sprites** (sys040 sprite 6 = rectangle 9; texmap.py does not
decode the sprite list yet). At load f_001cc588 turns the table into an object
(+0 rectangles, +2 sprites, +4 the rectangle array). Textures are streamed: a menu's sheets are uploaded to GS
memory (mostly at 0x3200) as the screen needs them, again and again. Textures
without a table (3D map textures, the font `/system/eng.dat`, raw 4-bit pixels) are
listed by file and rectangle.

## Making or extending the map

    python tools/parallel_runs.py --runs 1 --label map -e EP_TEXMAP=1 --script tests/scripts/ws_town.txt \
        --saves tests/saves_ws --ff 4 --expect '' --keep --iso "place_game_iso_here/Eternal Poison (USA).iso"
    python tools/texmap.py collect logs/runs/map-<time>/run1 --label ws_town

`collect` sorts each shot into a known page or a new one and says what was not
seen before:

    ws_town shot 2: p003 (Twilight's Rest menu) (match 1.00), 30 sprites
    other_route shot 4: NEW page p016, 41 sprites (12 never seen before)
        new sprite /status/sys050.tm2#3

Name new pages (`texmap.py name p016 "Save"`); the annotated picture
`logs/texmap/p016.png` shows every sprite with its key. Any script with `shot`
steps works (owner recordings: F12 while recording adds shots). Pages are told
apart by their sprites (and the folders of their 3D textures): close enough
(Jaccard >= 0.6) is the same page, so a menu with another item highlighted, or
another conversation, stays one page. Mapped so far: the ws_town, ws_traviata, ws_rest and ws_newgame routes (17 pages; the Traviata House sub-menus are dialogs on its page; Save shares p012 with Load).
Not yet: battle, the gallery, tutorials.

## The three questions

**What does page X use?**

    python tools/texmap.py page "Twilight's Rest"
      /status/sys040.tm2
        sys040.tm2#9   sheet (224, 112, 32, 32)  screen [453, 416, 32, 32]  also on 2 other pages
        ...

**If I change this part of a sheet, what changes?**

    python tools/texmap.py uses sys040 224,112,32,32
    changing /status/sys040.tm2 at (224, 112, 32, 32) changes 3 mapped pages: p003, p004, p005

    python tools/texmap.py layout        # every place in config/prompt_layout.json

**I need a new sprite here: where can it go?**

    python tools/texmap.py free sys040 --size 32x32
    /status/sys040.tm2: 29 table entries; not seen on a mapped page yet (...): #17 ...
      free 32x32 places (transparent, in no table entry): 0,144, 184,176, ...

A new sprite needs room in a sheet (above), a table entry (a new entry at the end
of the .uad; the mods/ folder replaces the .uad like any file) and the game code
that asks for the old entry number on that page to ask for the new one: a code
patch at that call (config/code_patches.txt). The call is found per case: the
page and entry come from the map; the code that asks for it from a run with
`EP_WATCH_READS` on the rectangle (Diag build; docs/TOOLS.md): its stack shows the
drawing code and the sprite node. The first case (the Twilight's Rest d-pad,
docs/HISTORY.md, button prompts) found that a menu's bottom prompt row can be one node shared by
several pages: then the patch must know the page, a data patch is not enough.

## How the runtime side works

- Every file the game loads is kept (a queue: the loader never waits).
- Every upload is matched by content to a loaded file (any picture, any upload
  format; contiguous rows or rows of a wider picture) and recorded as a rectangle
  on the 8 KB GS memory pages it covers.
- A textured draw's first and last texel are looked up on their page: the newest
  upload whose rectangle holds that exact address (checked with the GS address
  functions) gives file, picture and pixel.
- A frame ends when the game draws to the other buffer of its frame buffer pair;
  a shot writes the last whole frame.
- **The hooks only copy into a queue; a worker thread does the rest.** The game's
  timing is unchanged, so routes replay the same with the map on (checked: all
  18 ws_town shots equal to a run without it, at 4x).
- The search for an upload in the files starts from the first byte of its row
  that differs from the row's first byte (a dark row searched from its start
  took minutes, 2026-12-08). Movie frames match no file and are each searched
  through every file: the first shot after a movie waits a few seconds for the
  worker ("waiting for the worker" in game.log; the worker's thread is in the
  hang report as "texture map"). A search over 200 Mcycles is logged.
- `EP_TEXMAP_TRACE=1` logs each new upload (matched file or "no file") and GS
  copies. Not together with `EP_GS_STUDY` (one hook set).
