# Movie subtitles

English subtitles for the voiced movies (s02-s09), in the game's font inside the picture, timed
to the movie's sound (owner, 2026-12-21). Setting: F1 > General "Movie subtitles" (`[General]
movie_subtitles`, on, live). Code: runtime/src/movie.c; drawing: overlay.cpp `draw_subtitle`.

## The text ships locked to the game's movies

The dialogue is the game's writing, so the owner chose (2026-12-22) to publish it only locked:
each movie's lines are encrypted with a key made from the first 64 KB of that movie's own
picture file (/movie/sNN/sNN.ipu). Without the game the pack is noise; with the US disc the
game unlocks the lines in memory as the movie loads (nothing readable is written anywhere).

- `subtitles/movie_subtitles.txt` (git-ignored): the text, on the owner's PC.
- `subtitles/movie_subtitles.pack`: the locked text, in git (owner, 2026-12-22). The build makes it from the text when the
  text is newer (`pack_subtitles.py build`, run by CMake; locking needs the disc: dist/data/DATA
  or place_game_iso_here/Eternal Poison (USA).iso, or `--disc`), then builds it into
  `libep_runtime.a`. The pack alone is enough to build. The pack can be unlocked again with the
  disc (`pack_subtitles.py unlock <pack>`), so it is also a backup of the text.
- The lock: key = SHA-256("EP subtitles 1" + the .ipu's first 64 KB); the stream = SHA-256(key +
  block number) per 32 bytes, xored; a check of 8 bytes tells a wrong disc. The game gathers
  those bytes from its own reads of the file (runtime/src/movie.c `head_read`), and unlocks on
  the vblank thread when the movie plays. Its log: "subtitles: s04, 30 lines", or "none for
  this disc's movie" (the undub's and the Japanese disc's movies are different files).
- `tools/make_release.py` stops when there is no pack, when the text has mistakes, or when the
  pack does not unlock with the US disc; it locks the text again when it is newer.
- `mods/movie_subtitles.txt` (plain text) next to the program replaces the built-in lines
  (corrections without a build, translations). Read when the first movie starts.

Format (UTF-8), checked with `python tools/pack_subtitles.py --check <file>`:

    [s04 74023220]             a movie and the size of its .ipu in bytes
    12.30 15.80 Text|below     from, to (seconds of the sound), the text; | starts a second row
    # a comment

The .ipu's size keeps our lines off the undub's movies: they have subtitles drawn into the
picture (s02-s09), and their sound files are exactly as long as the US ones.

## Timing

- A line fades in over 10 frames and out over the last 6 before its end time (owner, 2026-12-21).
- A line shows by the samples of the movie's sound played so far (`audio_stream_seconds`), so
  the settings menu and the background pause need nothing: the sound stops, the line waits.
- **The picture ran ahead of the sound before:** the game's player decodes a picture when more
  than 511 display lines (timer 0) have passed. On the console the work after each vblank
  probably keeps it waiting until 525 (every second vblank, 29.97 a second); here it came every
  512 lines, 2.5 % too fast, 3 s ahead of the sound at the end of s04. The code patch
  `movie_pace` waits for 525, counted from when the last picture was due.
- **Fast forward waits until the movie is over**: it speeds up the picture, not the sound. Start
  skips a movie. Fast test runs (`parallel_runs.py --ff` above 1) set `EP_MOVIE_FF=1`: it goes on.
- `EP_MOVIE_LOG=1` logs each line with the sound's position, and every 2 s how far the picture is
  from the sound (0.1 s ahead all through: it is decoded that early).
- **Compare subtitle timing at normal speed only** (`--ff 0`). In a fast run the picture goes fast
  and the sound at its own pace, so which line a screenshot catches varies from build to build (a
  merge check once showed a line 3 s "late" in fast runs; at normal speed both builds agreed to the
  hundredth of a second, 2026-12-24).

## How the text was made

ffmpeg's `whisper` filter (model ggml-large-v3-turbo) on the English soundtracks: whole movies
at two block lengths, then short windows over the sparse lines; word times from `max_len=1`.
Names spelled as in the game's own text (Besek, Lenarshe, Olifen, Thage, Raki, Duphaston).
"Sandus" (s04) is by ear: the game's text does not have it.
