# Soundtrack: album tracks and the game's music files

Groundwork for a soundtrack player (goals.md: "A way to listen to the
soundtrack?"). The game has no song titles of its own; the names below come
from the album.

**Album:** Poison Pink Complete Soundtrack (FCCT-0071, Frontier Works,
2008-03-26), 3 discs, 78 tracks (34 + 28 + 16). Track list:
squareenixmusic.com. The owner's MP3s sit in inbox/ost (never committed).

## Where the music is

- **Music:** SOUND archive, `/sound/BGM/bgm003.ag` to `bgm101.ag`, 73 files,
  about 104 minutes. PS2 stereo ADPCM, 44100 Hz, 0x4000 interleave per
  channel. Sections (intro, loop body) are padded with all-zero blocks; a
  looping file loops back to the start of its last section. One-shot jingles
  end with block flag 1.
- **Movie soundtracks:** MOVIE archive, `/movie/sNN/sNN.ag` (s01-s15), same
  format. Some songs exist only here, some under dialogue.
- **Not music:** `/sound/ETC` holds sound-effect banks (.th/.bd, 200 KB at
  most); `/sound/VOICE/en` holds the spoken lines (.ags packs).
- **How the game plays it:** script commands `bgm_play` / `bgm_stop` /
  `turn_bgm_play`; a leftover developer sound test ("SOUND TEST MENU",
  "BGM%03d"). The hideout's musician band (`azito_musicwin`,
  `SELWIN::MusicSelWin`) plays a few unlockable songs, not a full jukebox.

## Map (all three discs done 2026-12-18)

Matched with tools/ost_match.py: a real match scores 0.98-1.00, the
next-best file never above 0.78.

| Album track | Game file | Score | Note |
|---|---|---|---|
| 1-01 Trailer | movie s01 | 0.99 | movie only |
| 1-02 Theme of Renarshe | bgm031 | 0.99 | title screen |
| 1-03 Theme of POISON PINK | bgm003 | 0.99 | also movie s15 |
| 1-04 Liber vesper | not found | 0.51 | |
| 1-05 Besec the Hell Prison | not found | 0.45 | |
| 1-06 Declaration | movie s04 | 0.73 | New Game movie, under dialogue |
| 1-07 Interplay | bgm100, bgm101 | 1.00 | two versions |
| 1-08 Theme of Thazi | bgm020 | 1.00 | also movie s05 |
| 1-09 Evening | not found | 0.81 | best is movie s06, too low to call |
| 1-10 Theme of St.Balde | bgm043 | 0.99 | also movie s07 |
| 1-11 Does Silence Float on Water | bgm021 | 1.00 | |
| 1-12 Dark in the Light | bgm035 | 1.00 | |
| 1-13 Threat | bgm038 | 1.00 | first battle |
| 1-14 Decay | bgm042 | 1.00 | |
| 1-15 Knights of St.Baldamian | bgm022 | 0.99 | |
| 1-16 Rain of Doubt | bgm029 | 1.00 | |
| 1-17 Area | bgm041 | 1.00 | |
| 1-18 King of Balde | bgm032 | 0.99 | |
| 1-19 Pathetic (for Violin & Piano) | bgm045 | 1.00 | |
| 1-20 Theme of Harshu | bgm024 | 0.99 | |
| 1-21 Another...... | bgm025 | 1.00 | |
| 1-22 Armor | bgm028 | 0.99 | |
| 1-23 Theme of St.Balde adagio | bgm049 | 1.00 | |
| 1-24 7 | bgm036 | 1.00 | |
| 1-25 Pathetic (for Chamber) | bgm046 | 1.00 | |
| 1-26 The One Who Knows the Truth | bgm039 | 0.99 | |
| 1-27 Snow of Lament | bgm048 | 1.00 | |
| 1-28 Friends | bgm023 | 1.00 | |
| 1-29 Squad Leader's Evidence | bgm034 | 0.98 | |
| 1-30 Mercenary | movie s08 | 0.95 | movie only |
| 1-31 Theme of Rondemion | bgm026 | 0.99 | |
| 1-32 Confession | bgm054 | 0.99 | |
| 1-33 Pathetic (for Soprano & Piano) | bgm044 | 1.00 | |
| 1-34 Liber aurora | not found | 0.58 | |
| 2-01 Besec flow | bgm095 | 1.00 |  |
| 2-02 Encount | bgm096 | 0.88 | party formation screen (booklet) |
| 2-03 Confront the hesitation | bgm063 | 1.00 |  |
| 2-04 To the edge | bgm069 | 0.98 |  |
| 2-05 Recalling the Confrontation | bgm065 | 0.95 |  |
| 2-06 Hostility | bgm070 | 1.00 | from the middle of 3-15 |
| 2-07 Door | bgm078 | 0.98 |  |
| 2-08 Liber | bgm084 | 0.99 |  |
| 2-09 Regeena | bgm064 | 0.99 |  |
| 2-10 Phosa | bgm068 | 1.00 |  |
| 2-11 Gergus | bgm066 | 1.00 |  |
| 2-12 OverKill | bgm083 | 0.98 |  |
| 2-13 LevelUp | bgm090 | 0.97 | 5 s: whole-length window |
| 2-14 Lumen | bgm067 | 1.00 |  |
| 2-15 Defeat | bgm061 | 0.99 | plays once |
| 2-16 Tenebrae | bgm079 | 1.00 |  |
| 2-17 Victory | bgm060 | 0.99 |  |
| 2-18 The Trial Past the Door | bgm085 | 0.99 |  |
| 2-19 Earth Fall | bgm080 | 0.99 |  |
| 2-20 Shapeshifter | bgm071 | 1.00 |  |
| 2-21 Super Spreader | bgm077 | 0.98 |  |
| 2-22 sister of Troy | bgm074 | 0.98 |  |
| 2-23 Ignis | bgm072 | 0.96 |  |
| 2-24 Breakers | bgm073 | 0.97 |  |
| 2-25 HardHit | bgm075 | 0.99 |  |
| 2-26 Liberation | bgm076 | 0.98 |  |
| 2-27 Reproduction | bgm081 | 0.99 |  |
| 2-28 Izat | bgm082 | 0.99 |  |
| 3-01 Re-Structure | movie s14 | 0.97 | ending theme; full length only in s14 (s12, s13: a 116 s cut) |
| 3-02 Equal-to-apostles | bgm007 | 0.98 |  |
| 3-03 La traviata | bgm015 | 0.99 |  |
| 3-04 Camelia | bgm094 | 0.99 |  |
| 3-05 Residence of Ikuyonezametei | bgm009 | 0.99 |  |
| 3-06 Uhh The Shop | bgm006, bgm005 | 0.98 | two versions (same length, samples differ) |
| 3-07 Corna | bgm010 | 0.90 |  |
| 3-08 Good Seaweed Song! | bgm016 | 0.96 |  |
| 3-09 A Tearful Song | bgm017 | 0.99 |  |
| 3-10 Funky!! | bgm018 | 0.99 |  |
| 3-11 Decide in a Cool Way | bgm019 | 0.99 |  |
| 3-12 Little Lisbon | bgm013 | 0.96 |  |
| 3-13 Kouk the Fire!! | bgm011 | 0.97 | booklet: unused in the game; the file is on the disc |
| 3-14 Perfect Perfume | not found | 0.42 | booklet: unused (a promotion video's guitar piece) |
| 3-15 Trailer ver.0 | not found | 0.83 | booklet: unused; its middle became 2-06 Hostility (bgm070) |
| 3-16 Re-Structure Remix | not found | 0.44 | booklet: unused |

The four disc 1 tracks not found have no stream anywhere on the disc (BGM,
movies, ETC and VOICE were all searched): probably album-only or cut. Disc 3
tracks 13-16 are, by the booklet, not used in the game; three of them are not
on the disc, but 3-13 is (bgm011). The booklet (inbox/ost info, the owner's
scans) says which scenes some tracks were written for: 1-04 Thazi and Raki's
entrance, 1-05 Besec's entrance, 1-07 character select, 2-02 party formation,
2-04 the allies' attacks, 2-06 the enemies' attacks, 2-05 / 2-09 / 2-10 / 2-11 /
2-14 / 2-16 the floors' battle areas, 2-08 demon capture, 2-12 double attacks
and special moves, 2-28 the last battle, 3-06 the shop.

**Titles** (owner, 2026-12-18): three MP3 names are loose translations of the Japanese; the
Jukebox shows closer ones. 3-05 幾夜寝覚邸 "Residence of Ikuyonezametei" (邸 already means
residence) shows as "Ikuyo Nezame Manor"; 3-08 「ノリのいい曲!」 "Good Seaweed Song!" (ノリ
here is "groove", not nori seaweed) as "An Upbeat Song!"; 3-11 「クールにキメてくれ」 "Decide
in a Cool Way" as "Make It Cool". The tables keep the MP3 names.

Four game files are on no album track: bgm059 (6.9 s + 5.0 s loop), bgm087,
bgm088 and bgm089: sound effects (fire and the like, owner 2026-12-18), not music. Every other music file is
matched. LevelUp is 5 s long, shorter than ost_match's 20 s window; it was
matched with a window as long as the shorter of the two.

## Every music file

Lengths measured from the files (intro, then the part that loops).

| File | Length | Album track | Note |
|---|---|---|---|
| bgm003 | 104.2 s loop | 1-03 Theme of POISON PINK | also in movie s15 |
| bgm005 | 56.0 s + 0.7 s loop | 3-06 Uhh The Shop (second version) |  |
| bgm006 | 56.0 s loop | 3-06 Uhh The Shop |  |
| bgm007 | 12.6 s + 69.5 s loop | 3-02 Equal-to-apostles |  |
| bgm009 | 13.5 s + 134.8 s loop | 3-05 Residence of Ikuyonezametei |  |
| bgm010 | 10.9 s + 117.3 s loop | 3-07 Corna |  |
| bgm011 | 12.1 s + 66.0 s loop | 3-13 Kouk the Fire!! |  |
| bgm013 | 9.2 s + 182.9 s loop | 3-12 Little Lisbon |  |
| bgm015 | 11.3 s + 11.3 s loop | 3-03 La traviata |  |
| bgm016 | 16.3 s + 64.0 s loop | 3-08 Good Seaweed Song! |  |
| bgm017 | 99.2 s loop | 3-09 A Tearful Song |  |
| bgm018 | 11.8 s + 94.4 s loop | 3-10 Funky!! |  |
| bgm019 | 16.3 s + 97.6 s loop | 3-11 Decide in a Cool Way |  |
| bgm020 | 13.4 s + 10.7 s loop | 1-08 Theme of Thazi | also in movie s05 |
| bgm021 | 12.0 s + 66.0 s loop | 1-11 Does Silence Float on Water |  |
| bgm022 | 10.3 s + 54.0 s loop | 1-15 Knights of St.Baldamian |  |
| bgm023 | 15.5 s + 49.0 s loop | 1-28 Friends |  |
| bgm024 | 12.0 s + 75.0 s loop | 1-20 Theme of Harshu |  |
| bgm025 | 9.6 s + 67.2 s loop | 1-21 Another...... |  |
| bgm026 | 16.0 s + 48.0 s loop | 1-31 Theme of Rondemion |  |
| bgm028 | 10.5 s + 32.0 s loop | 1-22 Armor |  |
| bgm029 | 15.3 s + 15.2 s loop | 1-16 Rain of Doubt |  |
| bgm031 | 24.5 s + 57.6 s loop | 1-02 Theme of Renarshe | title screen |
| bgm032 | 19.9 s + 50.5 s loop | 1-18 King of Balde |  |
| bgm034 | 20.2 s + 42.1 s loop | 1-29 Squad Leader's Evidence |  |
| bgm035 | 72.0 s loop | 1-12 Dark in the Light |  |
| bgm036 | 15.3 s + 15.3 s loop | 1-24 7 |  |
| bgm038 | 9.6 s + 25.6 s loop | 1-13 Threat | first battle |
| bgm039 | 17.5 s + 78.5 s loop | 1-26 The One Who Knows the Truth |  |
| bgm041 | 58.5 s loop | 1-17 Area |  |
| bgm042 | 33.7 s + 86.4 s loop | 1-14 Decay |  |
| bgm043 | 38.8 s + 65.3 s loop | 1-10 Theme of St.Balde | also in movie s07 |
| bgm044 | 16.0 s + 128.0 s loop | 1-33 Pathetic (for Soprano & Piano) |  |
| bgm045 | 40.1 s + 128.0 s loop | 1-19 Pathetic (for Violin & Piano) |  |
| bgm046 | 31.9 s + 64.1 s loop | 1-25 Pathetic (for Chamber) |  |
| bgm048 | 6.9 s + 82.3 s loop | 1-27 Snow of Lament |  |
| bgm049 | 56.5 s loop | 1-23 Theme of St.Balde adagio |  |
| bgm054 | 17.5 s + 80.3 s loop | 1-32 Confession |  |
| bgm059 | 6.9 s + 5.0 s loop |  | sound effect |
| bgm060 | 23.2 s + 20.6 s loop | 2-17 Victory |  |
| bgm061 | 36.2 s, plays once | 2-15 Defeat |  |
| bgm063 | 13.8 s + 79.4 s loop | 2-03 Confront the hesitation |  |
| bgm064 | 13.7 s + 109.7 s loop | 2-09 Regeena |  |
| bgm065 | 10.8 s + 92.7 s loop | 2-05 Recalling the Confrontation |  |
| bgm066 | 10.7 s + 101.3 s loop | 2-11 Gergus |  |
| bgm067 | 6.0 s + 87.0 s loop | 2-14 Lumen |  |
| bgm068 | 85.5 s loop | 2-10 Phosa |  |
| bgm069 | 10.9 s + 44.2 s loop | 2-04 To the edge |  |
| bgm070 | 10.9 s + 64.0 s loop | 2-06 Hostility |  |
| bgm071 | 9.4 s + 58.9 s loop | 2-20 Shapeshifter |  |
| bgm072 | 35.6 s + 106.7 s loop | 2-23 Ignis |  |
| bgm073 | 29.4 s + 107.1 s loop | 2-24 Breakers |  |
| bgm074 | 65.8 s + 159.5 s loop | 2-22 sister of Troy |  |
| bgm075 | 10.2 s + 96.6 s loop | 2-25 HardHit |  |
| bgm076 | 10.2 s + 109.7 s loop | 2-26 Liberation |  |
| bgm077 | 19.8 s + 226.8 s loop | 2-21 Super Spreader |  |
| bgm078 | 24.4 s + 104.5 s loop | 2-07 Door |  |
| bgm079 | 15.0 s + 127.5 s loop | 2-16 Tenebrae |  |
| bgm080 | 115.8 s loop | 2-19 Earth Fall |  |
| bgm081 | 13.2 s + 160.4 s loop | 2-27 Reproduction |  |
| bgm082 | 39.7 s + 252.4 s loop | 2-28 Izat |  |
| bgm083 | 13.7 s + 27.3 s loop | 2-12 OverKill |  |
| bgm084 | 9.3 s + 7.4 s loop | 2-08 Liber |  |
| bgm085 | 11.5 s + 7.7 s loop | 2-18 The Trial Past the Door |  |
| bgm087 | 4.8 s, plays once |  | sound effect |
| bgm088 | 2.9 s, plays once |  | sound effect |
| bgm089 | 9.5 s + 0.7 s loop |  | sound effect |
| bgm090 | 3.9 s, plays once | 2-13 LevelUp |  |
| bgm094 | 16.0 s + 16.0 s loop | 3-04 Camelia |  |
| bgm095 | 25.8 s + 21.3 s loop | 2-01 Besec flow |  |
| bgm096 | 18.2 s + 14.8 s loop | 2-02 Encount |  |
| bgm100 | 12.0 s + 12.0 s loop | 1-07 Interplay |  |
| bgm101 | 24.0 s + 0.7 s loop | 1-07 Interplay |  |

## The Jukebox entry on the title menu (owner's decisions, 2026-12-18)

- **Name:** "Jukebox" first (about the width of the ribbons above it); "Soundtrack" and
  "Audio" kept as alternatives.
- **When:** like Gallery, only once the prologue is done; never in the Prologue / Options menu.
- **Where:** after Gallery. With Final unlocked (six ribbons): New Game, Load Game, Options,
  Gallery, Jukebox, Final, 25 px apart instead of 28.5 (640x448), so Final stays clear of the
  copyright line.

### How the title menu works (f_00264b38, found 2026-12-18)

- Three layouts, seen in the game (build/title_test scripts; Final forced with a `poke` step):
  | When | Menu | Cursor starts on |
  |---|---|---|
  | word 0x556480 = 0 (no progress) | Prologue, Options | Prologue |
  | word 0x556480 = 1 (set by event script command 0x21c, the prologue's end) | New Game, Load Game, Options, Gallery | Load Game |
  | also bits 0-4 of byte 0x4dfde8 all set (one per story finished; set at 0x25a90c) | the four plus Final | Load Game |
- The menu is counted and built in the title's first state, as the title loads (before Press
  Start): f_0019f208(layout, part, value) shows each part; the count (4, or 5 with Final) goes
  to a generic cursor f_00269c48. Confirm returns the cursor position; the caller
  (0x00264394) jumps through a table at 0x5324dc: -1 (idle) scene 100, New Game 3000, Load
  2000, Options 4000, Gallery 5000, Final 3600, Prologue 3500.
- Final: the final chapter, script /dmap/script/ft_99.rtb, music bgm034.
- Ribbons: /dmap/title/tit_tx01.tm2 holds each entry lit and dark (512x256, alpha stored 0-255,
  not PS2 style); parts tx1_nwg ... tx6_prg, tx7_opt2 in title_std.upl / title_0*.upm. Drawn
  at about 1:1 with their colours brightened about 1.6x; ribbons 28.5 px apart, all in one
  column (Final too). The copyright text starts at y 394.

### The layout files (/dmap/title, 2026-12-18)

- title.ups names the layout and its motions: title_std.upl; title_000.upm, title_001.upm,
  title_002.upm (title_00.upl and title_0N.upm look unused).
- title_std.upl ("UPL1"): 13 parts, each a record that starts with its name as a C string,
  then 8 bytes, the part's index (u32), its bounding box (6 floats: x, y, z min then max),
  a vertex count and the vertices (x, y, z floats), normals, then per vertex a colour and
  u, v (v negative: row = (1 + v) * 256 on the 512x256 sheet). Fields are packed, not
  aligned. Parts 0-4: background, logo, wipe effect and others; 5 tx0_prs (Press START);
  6-10 tx1_nwg ... tx5_fnl; 11 tx6_prg (Prologue, in New Game's slot); 12 tx7_opt2 (the
  second Options, in Load Game's slot).
- Ribbon quads: x 58.6 to 286.1 for all; top edge y -12.48 - 28.5 n (slot n = 0..4), 32.5
  tall. On screen: 1 unit = 1 pixel at 640x448; the five slots are one column.
- title_001.upm: the same per-frame curve for every ribbon (the fade-in); title_002.upm one
  shared value per ribbon (-49.84; Press START -99.76). No per-ribbon positions in motions.
- title.ups ("UPS1") is a small bytecode script, run each frame, that reads 16 request
  slots in the layout object (f_0019f208(obj, k, v) sets slot k, at obj + 212 + 2k;
  f_0019f248 reads one and clears it). Opcodes seen: 71 81 kk 00 98 80 vv 00 + u32 skip
  (if request[kk] == vv, else skip that many bytes); 71 8b: the same on a frame counter;
  72 (end), 73 (stop), 10 kk 90 80 vv 00 (set request[kk] = vv), '9' + part name + 13 bytes
  (fade a part's colour and alpha), '2' (set a colour), 'i' + name + 23 bytes (texture
  offset: u 0.5 = the dark half of the sheet), 'F' (play a motion), 7f (end of section).
- The rebuild when coming back from a page (request 6 = 1, 2026-12-18): the script's first
  section fades the background in (9tit_bg00, speed 0.01: 100 frames) and scrolls tit_tx01's
  texture to u 0.6 over 90 frames (`i` + name, then 4 floats, mode u32 2, frames u32): that
  is the wipe that uncovers the characters. The return section then waits on frame counter 2
  (`71 8b 02 00 98 80 n 00`): at 40 the logo and ribbons fade in (0.03: 33 frames), at 50
  request 0 = 2, at 80 request 7 = 1. Seen on screen: about 6 frames of the copyright line
  alone, then 70 frames of the wipe and fades. Improved menuing makes all of these instant
  (runtime/src/menu_fade.c).
- In memory the script is not the file as loaded: its header is gone and its sections are
  moved apart (filler ff bytes between them); it is read every frame, so a change there acts
  at once. menu_fade.c finds it by its first fade, `9tit_bg00`.
- What the title code sets: request 5 = 1 for the Prologue / Options menu; request 3 = 1
  (Gallery), request 4 = 1 (Final); request 0 = 1 after Start; request 6 = 1 when coming
  back to the title; request 1 = which ribbon is lit (cursor + 1; 6 / 7 for Prologue /
  Options).
- The script, first section: after Start, if request 5 == 0 fade in te1, te2, te3, te4 if
  request 3, te5 if request 4; if request 5 == 1 fade in te6, te7 (the same again for the
  return to the title). Second section: every ribbon dark (u 0.5), then the one with
  request 1 == its number lit (u 0). te1..te7 are the materials of parts tx1..tx7.
- A Jukebox ribbon the game's way: part tx7 / material te7 (only used by the Prologue /
  Options menu) takes Jukebox's slot and texture row in the normal menu; the script fades it
  in with the normal menu; the title code lights it with request 1 = 7 when the cursor is on
  it, and its count and result include it. The 25 px spacing: the y of tx1..tx5 (and tx7) in
  title_std.upl.
- Files cannot grow: the game reads each with its size from the archive index (a 46-byte
  longer title.ups was cut off and crashed the interpreter). Same-size change used instead,
  in both branches: `if request[5] == 1 { fade te6; fade te7 }` becomes
  `if request[5] == 1 { fade te6 }` + `fade te7`, so part 7 fades in with either menu
  (Jukebox in the normal one; Options again in the Prologue one, once the port puts part 7
  back there for that menu).
- Test version (2026-12-18, mods/dmap/title: tit_tx01.tm2 with Jukebox in the sheet's empty
  strip at rows 222-252, title_std.upl, title.ups; built by a prototype script from the
  player's files): the game draws Jukebox in the fifth slot, and with Final at 25 px between
  Gallery and Final; with request 1 poked to 7 it lights up. Not yet: the title code (count,
  cursor to request 7, the result), and part 7 per menu.
- A switch (owner, 2026-12-18): some players want the port without additions, so Jukebox
  gets a setting, `[General] jukebox` in game.ini, shown in the General tab of the F1 menu.
  Off: the port leaves the three title files and the title code alone (the menu is the
  original). The title files are read when the title screen loads, so a change takes effect
  the next time it does.
- In the port (2026-12-18, runtime/src/jukebox.c; code patch set `jukebox`): the script and
  layout changes are made as the game loads title.ups and title_std.upl, decided at
  title.ups (the first of the three): setting on and the normal menu (the menu flag is
  already set then). The title code: the count +1; request 1 = 7 on Jukebox and 5 on Final
  after it; the result for Final after Jukebox is still the game's 4; confirm on Jukebox
  plays the confirm sound and the menu stays (the player screen is not there yet); a saved
  cursor entry beyond the count (the setting or Final changed) is brought within it.
  Checked in game: Jukebox reached and lit, confirm stays, up to Gallery; with Final:
  Jukebox, Final, and Final still starts the final chapter; setting off: the game's menu;
  no saves: the Prologue / Options menu untouched.
- The ribbon drawn by the port (2026-12-18) as tit_tx01.tm2 loads, from the player's own
  sheet: the bar, letter traces and the word's layer as in the prototype (below), each pixel
  then the nearest colour of the sheet's own palette (premultiplied; mean error under 1
  level of 255, so the palette and the other ribbons stay exactly the disc's: only the
  strip's bytes change). The word is the only shipped part: runtime/src/jukebox_word.h, its
  letters' coverage drawn by tools/jukebox_word.py in Times New Roman with the fit (our own
  drawing, no game data); drawn in place, not shifted (the prototype's shift cut the J's
  first column). About 30 ms at each title load. A sheet whose strip is not empty (a
  player's own in mods/) is left as it is. Checked against the prototype and in game
  (normal menu, with Final).

### Drawing the ribbon

From the player's own disc, never shipped: the empty bar is rebuilt from the four ribbons that
share it (per pixel, the value the letter-free ones agree on; the rest filled from the smooth
gradient); the word in Times New Roman (fitted: 22 px, 4.1 px extra spacing, no stretch);
lit: white letters over an amber glow (134, 74, 24) blurred 1.2 px; dark: white letters; the
letters are a layer over the bar, so tops and descenders leave it as in the originals. Checked
in the game through mods/dmap/title/tit_tx01.tm2. The prototype scripts are not in the repo yet.

### The Jukebox screen opens (2026-12-18)

Confirm on Jukebox opens the screen in the Options look (below); Circle or Esc closes it and
the title menu goes on where it was. The port draws it (overlay.cpp draw_jukebox) into the
picture over the title screen, which keeps running (its music; the game's sound system for
the player to come). While it is open the game gets no buttons (iop_pad.c asks
jukebox_page_pad each vsync), F1 and Back + Start open the settings menu over it (Esc
closes the screen; the press that closes the menu is not the screen's: jukebox_page_hold),
and the title's idle
countdown (title object +140, 3600 frames: at 0 the demo movie, found with a 70 s test) is
held at 3600. The art: ev107 from /dmap/ev (game_file_read follows the archive's folders
now), sys010 / sys009 as the settings menu reads them, the word drawn from the player's
OPTIONS sprite (jukebox.c, the letter shapes from tools/jukebox_header_word.py; the port's
word is within 0.6 levels on average of the prototype). Tests: build/title_test/jb_page.txt,
jb_idle.txt (not in the repository).

Header fix (2026-12-19, found on the Gallery's mock-up): the small shadow piece beside the word
(sys009 0,160, black fading downwards, at x 160-192 and mirrored) is drawn under the banner, as
the game's OPTIONS screen has it; drawn over it, it darkened the banner up to a visible edge left
of the word. The word's glow also fades out over its last 6 px (7-13 px from the letters)
instead of ending at once. The banner, corners and bottom border are one function for the
Jukebox and the Gallery now (overlay.cpp look_frame_top / look_frame_bottom; the Jukebox's
pictures identical before and after).

Fades and footer (owner, 2026-12-18): the game's screens fade to black before they open and
after they close (GS dumps: the title to black over 30 frames, black until frame 33, the
screen in from 34; back: the screen to black in 16 frames, the title rebuilding itself from
black over ~100 frames, here a 64-frame fade from black); the Jukebox screen does the same.
[General] fast_menu_transitions (off by default) made it instant; since 2026-12-19 that is
[General] improved_menus (on by default), which does the same for the game's own menu screens
(runtime/src/menu_fade.c). The footer rises 120 px with the banner's curve over
black, as on the OPTIONS screen, whose background goes to black between rows 392 and 408
(the prompts stand on black; ev107 is bright there). Test: build/title_test/jb_fades.txt.
No music on the screen (owner, 2026-12-18): the title music fades out with the fade to black
and back in as the title returns (audio.c audio_port_music, the port's own fade over the
music streams; the title's stream goes on silently underneath, so it comes back where it
would be, not from its start as after the game's own screens). Checked with EP_AUDIO_DUMP
(silent from the end of the fade to black until the closing press).

The song list (2026-12-18): the album's tracks the game has (album order, all three discs; 1-07
twice, bgm100 and bgm101; 3-06 twice, bgm006 and bgm005; the three movie-only ones from their
movies' soundtracks) (jukebox.c k_songs; 72 rows). The four files on no album track are
sound effects (fire and the like; owner, 2026-12-18) and are not listed. Titles are the owner's MP3 names, except three whose names were loose translations
(owner, 2026-12-18, see "Titles" below). Test: build/title_test/jb_discs.txt (Kouk the Fire!!
and Re-Structure played). Eight rows in the camp menus' dark window (sys024
sprite 0, its frame kept at the corners), the game's letters: each row the song's number in the
list (01-72, whatever its disc: owner, 2026-12-18; the album's own numbers do not map one to one
to the game's songs, k_songs keeps them), then its title 16 px after the width of "00" (test:
build/title_test/jb_numbers.txt; the longest title, 30 Pathetic (for Soprano & Piano), fits);
the Equip screen's cursor on the
chosen row (from the GS dump ws_rest_05: the blue bar sys020 sprite 7, the gold arrow sys024
sprite 5; normal alpha blending). Up / Down a row (round the ends; held: after 20 frames every
5), L1 / R1 a page, the game's cursor sound. Test: build/title_test/jb_list.txt.

Playing (2026-12-18): Cross plays the chosen row (again: from its start) on stream slot 7, the
port's stream player at the game's music volume, looping as the game loops it; the files by
their place on the disc (game_file_place: /sound/BGM/bgmNNN.ag, /movie/sNN/sNN.ag), started on
a thread of its own (the player reads the file's sections first). The row playing is in the
game's yellow. Closing the screen always stops it (faded out with the fade to black, then
stopped; at once with improved_menus). The port's title-music fade leaves slot 7 alone.
Test: build/title_test/jb_play.txt (with EP_AUDIO_DUMP: the music in, near silence after the
closing press, then the title's music back).

Pause, the prompt bar, the scrollbar (2026-12-18): Square pauses the song playing and plays
it on from there (audio_stream_play on slot 7; Cross on any row starts that one from its
start: the owner's "Restart"). The prompt bar reads Play, Pause, Back, Select: the settings
menu's bar (sys009, in the prompt style in use) with OK drawn as "Play" and a Square "Pause"
put in, spaced as the game's Circle Back (34 px of glow, the button 22 x 22, the word); the
words in the game's font as the painted ones (white, a solid red-brown edge: overlay.cpp
g_gprompt). All four buttons from sysicn (the game's icon sheet, as the Gallery and most
screens show them; read on each opening for the prompt style), not sys009's, which have a red
ring (owner, 2026-12-18): the strip's button columns (30-53, 129-152, 226-250) get its glow and
sysicn's Cross 26,2 / Square 74,2 / Circle 2,2 (20 x 20) / d-pad 2,50 over it, drawn 22 x 22.
Test with the original style: EP_PROMPTS=0. The scrollbar as the shop's Buy list draws it (texmap page
p014): sys020 sprite 4 the track along the rows, sprite 5 the gold handle, its length the
share of rows shown (only the track's solid rows 148-249 are stretched: its ends are clear, and
the handle would pass them). A song that plays once (bgm061, 090) ends and its row is no
longer marked; nothing follows. Tests: build/title_test/jb_pause.txt (with EP_AUDIO_DUMP:
silence while paused), jb_once.txt.

### Still to do

- Nothing open: the game's own menu screens' fades are quick with improved_menus (2026-12-19,
  runtime/src/menu_fade.c).

## Running the match again

Put the album MP3s in inbox/ost, then:

    python tools/ost_match.py                    # BGM + movies
    python tools/ost_match.py --folders BGM,ETC,VOICE

It prints the three best game files per album track (about 60 s for all 78
on 12 threads). Decoding: tools/towav.c (Windows Media Foundation for the
MP3s, a PS2 ADPCM decoder for the game files), built on first use into
build/ost_match. The temporary WAVs are deleted at the end.

## The Jukebox screen (study, 2026-12-18)

Background: ev107 (/dmap/ev/ev107.tm2, 640 x 448, 8-bit; the theatre stage), read from the
player's disc. Two looks tried (owner: model it on the Load / Save screens and on the Gallery):

- **Load / Save look** (built from pieces, animated). The banner: /status/sys026.tm2 (256 x 256:
  rows 0-80 the left half, 80-160 the right half, 160-240 the plates LOAD x 0-128 and SAVE
  x 128-256), drawn at y 14: left half x 0-256, the plate x 256-384, right half x 384-640. The
  corner ornaments: /status/sys025.tm2 (texels 128,96 40x144 / 168,144 64x80 / 168,96 80x48 at
  x 0 / 40 / 104, the same mirrored at x 600 / 536 / 456; a line 232,144 25x48 stretched to
  204 px at x 184), at y 0. The slide in, per vsync (60 Hz), from the GS dump of the Load
  screen opening: the banner from y -70.19 to 14 over 15 frames (-70.19 -60.50 -51.00 -41.81
  -33.00 -24.75 -17.12 -10.19 -4.00 1.38 5.81 9.38 11.94 13.44 14.00), then the ornaments from
  y -132.75 to 0 over 20 frames (-132.75 -121.50 -110.44 -99.56 -88.94 -78.69 -68.81 -59.38
  -50.50 -42.19 -34.56 -27.56 -21.25 -15.75 -11.00 -7.06 -4.00 -1.81 -0.50 0.00), all pieces
  together. Footer: the game's prompt bar (as the settings menu draws it).
- **Gallery look** (one picture, still). Each Gallery page is a whole 640 x 448 picture
  (/dmap/gallery/gathum01-09.tm2) with the header (the same banner art as sys026 at y 14,
  within ~9 levels; the word GALLERY brighter and softer than LOAD / SAVE, no corner
  ornaments) and the prompt footer baked in (the port's prompt styles replace these files).
  The band: rows 0-87 of a page (thumbnails start at row 88).
- The word: no header word has J, U, K or B. Each style is drawn from a table learned from
  the game's own words: for each (signed distance to the letter outline, height in the
  letters) the share of background kept and the colour added; outline, glow and gradient
  come with it. Geometry: Georgia for LOAD / SAVE (size ~35, the closest of ten serif faces,
  rms 22 levels; the game's letters are crisper than any fit), Times New Roman for GALLERY
  (size ~40, width x1.10, spacing ~6, rms 11).
- The banner without its word (both looks): a patch fill. The word, its outline and glow are
  masked (pixels redder than the clean banner's reddest in the same row, + 12, grown by 6 px)
  and filled from the edge inwards with 9 x 9 pieces of the same banner, only from the same
  rows (+-1; further near the band's edges), so dot rows and borders stay in line. A smear along
  the rows (the first try) left the old letters' tips and blobs around the new word. About 1 s
  in Python for the Gallery band; the scrollwork has no repeat to tile instead. The Gallery
  band loses the soft light behind its word (could be put back as a smooth brightening).
- **Options look** (built from pieces, animated; the F1 menu already draws these pieces still,
  runtime/src/overlay.cpp look_backdrop). The banner has no word: /status/sys010.tm2 sprite 0
  (texels 0,0 256 x 96) at x 320, mirrored at x 64, end pieces sprite 1 (0,96 64 x 96) at x 576
  and mirrored at x 0, all at y 0. The word OPTIONS is its own sprite (sys010 sprite 7, texels
  0,192 248 x 40, transparent around it) at x 193, y 26. The corners come from /status/sys009.tm2
  (56,0 96 x 88 at x 544; 32,160 64 x 48 at x 480; 104,88 48 x 32 at x 592; 0,160 32 x 48 at
  x 448; mirrored on the left). From the GS dump of the screen opening (60 Hz frames; the
  screen is black for 33 frames after the press): every sliding piece follows
  p = sin(90 deg x k / 15), k = 1..15 (matches the dump within 1/16 px), y = -d x (1 - p),
  alpha = 128 x p. The banner, its end pieces and the word: d = 96, frames 34-48. The small
  corner (0,160): d = 120, with the banner. The big corners (56,0 / 32,160 / 104,88): d = 144,
  10 frames later (frames 44-58). The line under the header (sys010 64,96 / 0,232 / 64,144)
  fades in over frames 44-58, linear; the rest of the screen fades in with the banner.
  Frames: logs/title/work/options_opening_frames.png.
- Mock-ups (logs/title/work/jukebox_two_looks.png, from scratch scripts): both read as the
  game's own; the choice is the owner's.

