# Soundtrack: album tracks and the game's music files

Groundwork for a soundtrack player (goals.md: "A way to listen to the
soundtrack?"). The game has no song titles of its own; the names below come
from the album.

**Album:** Poison Pink Complete Soundtrack (FCCT-0071, Frontier Works,
2008-03-26), 3 discs, 78 tracks (34 + 28 + 16). Track list:
squareenixmusic.com. The owner's MP3s sit in dist/ost (never committed).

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

## Map (disc 1 done 2026-12-18)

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

The three not found have no stream anywhere on the disc (BGM, movies, ETC and
VOICE were all searched): probably album-only or cut. Discs 2 and 3 (44
tracks) are still to do; 45 music files are left for them.

## Every music file

Lengths measured from the files (intro, then the part that loops).

| File | Length | Album track | Note |
|---|---|---|---|
| bgm003 | 104.2 s loop | 1-03 Theme of POISON PINK | also in movie s15 |
| bgm005 | 56.0 s + 0.7 s loop |  |  |
| bgm006 | 56.0 s loop |  |  |
| bgm007 | 12.6 s + 69.5 s loop |  |  |
| bgm009 | 13.5 s + 134.8 s loop |  |  |
| bgm010 | 10.9 s + 117.3 s loop |  |  |
| bgm011 | 12.1 s + 66.0 s loop |  |  |
| bgm013 | 9.2 s + 182.9 s loop |  |  |
| bgm015 | 11.3 s + 11.3 s loop |  |  |
| bgm016 | 16.3 s + 64.0 s loop |  |  |
| bgm017 | 99.2 s loop |  |  |
| bgm018 | 11.8 s + 94.4 s loop |  |  |
| bgm019 | 16.3 s + 97.6 s loop |  |  |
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
| bgm059 | 6.9 s + 5.0 s loop |  |  |
| bgm060 | 23.2 s + 20.6 s loop |  |  |
| bgm061 | 36.2 s, plays once |  |  |
| bgm063 | 13.8 s + 79.4 s loop |  |  |
| bgm064 | 13.7 s + 109.7 s loop |  |  |
| bgm065 | 10.8 s + 92.7 s loop |  |  |
| bgm066 | 10.7 s + 101.3 s loop |  |  |
| bgm067 | 6.0 s + 87.0 s loop |  |  |
| bgm068 | 85.5 s loop |  |  |
| bgm069 | 10.9 s + 44.2 s loop |  |  |
| bgm070 | 10.9 s + 64.0 s loop |  |  |
| bgm071 | 9.4 s + 58.9 s loop |  |  |
| bgm072 | 35.6 s + 106.7 s loop |  |  |
| bgm073 | 29.4 s + 107.1 s loop |  |  |
| bgm074 | 65.8 s + 159.5 s loop |  |  |
| bgm075 | 10.2 s + 96.6 s loop |  |  |
| bgm076 | 10.2 s + 109.7 s loop |  |  |
| bgm077 | 19.8 s + 226.8 s loop |  |  |
| bgm078 | 24.4 s + 104.5 s loop |  |  |
| bgm079 | 15.0 s + 127.5 s loop |  |  |
| bgm080 | 115.8 s loop |  |  |
| bgm081 | 13.2 s + 160.4 s loop |  |  |
| bgm082 | 39.7 s + 252.4 s loop |  |  |
| bgm083 | 13.7 s + 27.3 s loop |  |  |
| bgm084 | 9.3 s + 7.4 s loop |  |  |
| bgm085 | 11.5 s + 7.7 s loop |  |  |
| bgm087 | 4.8 s, plays once |  |  |
| bgm088 | 2.9 s, plays once |  |  |
| bgm089 | 9.5 s + 0.7 s loop |  |  |
| bgm090 | 3.9 s, plays once |  |  |
| bgm094 | 16.0 s + 16.0 s loop |  |  |
| bgm095 | 25.8 s + 21.3 s loop |  |  |
| bgm096 | 18.2 s + 14.8 s loop |  |  |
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
  at about 1:1 with their colours brightened about 1.6x; ribbons 28.5 px apart, x 333; Final's
  slot is 15 px further left (x 318). The copyright text starts at y 394.

### Drawing the ribbon

From the player's own disc, never shipped: the empty bar is rebuilt from the four ribbons that
share it (per pixel, the value the letter-free ones agree on; the rest filled from the smooth
gradient); the word in Times New Roman (fitted: 22 px, 4.1 px extra spacing, no stretch);
lit: white letters over an amber glow (134, 74, 24) blurred 1.2 px; dark: white letters; the
letters are a layer over the bar, so tops and descenders leave it as in the originals. Checked
in the game through mods/dmap/title/tit_tx01.tm2. The prototype scripts are not in the repo yet.

### Still to do

- Where the layout files keep each part's position (to move ribbons and add a slot), or draw
  the sixth ribbon from the port.
- The code: one more item in the count, the new result before the caller's table, the player
  screen itself.

## Running the match again

Put the album MP3s in dist/ost, then:

    python tools/ost_match.py                    # BGM + movies
    python tools/ost_match.py --folders BGM,ETC,VOICE

It prints the three best game files per album track (about 25 s for disc 1
on 12 threads). Decoding: tools/towav.c (Windows Media Foundation for the
MP3s, a PS2 ADPCM decoder for the game files), built on first use into
build/ost_match. The temporary WAVs are deleted at the end.
