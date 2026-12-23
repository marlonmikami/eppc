# Movies: the IPU (PS2 MPEG decoder)

How PS2 movies play in the port, what was needed besides the decoder, how it
was debugged, and how to reuse it. The IPU is the same in every PS2 game;
only the game's movie player around it differs.

Files: `runtime/src/ipu.c` (the IPU), `runtime/src/ipu_tables.h` (code
tables), `runtime/src/hw.c` (register/FIFO routing), `runtime/src/iop_ezmidi.c`
(the movie's audio stream status, game-specific).

## 1. What the IPU is

A hardware block next to the EE that decodes MPEG-1/2 video data. The game
feeds it a bit stream and gets pixels back:

| | address | |
| --- | --- | --- |
| IPU_CMD | 0x10002000 (64-bit) | write: command; read: result (FDEC/VDEC data), bit 63 busy |
| IPU_CTRL | 0x10002010 | IFC/OFC FIFO counts, ECD error, SCD start code, IDP, AS, IVF, QST, MP1, PCT, RST (bit 30), BUSY |
| IPU_BP | 0x10002020 | bit pointer and input FIFO count |
| IPU_TOP | 0x10002030 | the next 32 bits of the stream, bit 63 busy |
| in FIFO | 0x10007010 (128-bit write) | bit stream data (also tables for SETIQ/SETVQ) |
| out FIFO | 0x10007000 (128-bit read) | decoded data |
| DMA 4 (toIPU) | 0x1000B400 | memory -> in FIFO, normal or source-chain mode |
| DMA 3 (fromIPU) | 0x1000B000 | out FIFO -> memory |

Commands (bits 28-31 of IPU_CMD): 0 BCLR (clear input, set bit pointer),
1 IDEC (decode an intra picture to RGB), 2 BDEC (decode a macroblock to
YCbCr), 3 VDEC (one variable-length code), 4 FDEC (fixed bits), 5 SETIQ
(quantiser matrix), 6 SETVQ (colour table), 7 CSC (YCbCr -> RGB), 8 PACK,
9 SETTH (alpha thresholds).

## 2. Design

- **Input** is a byte queue with a bit offset. FIFO writes append to it;
  the toIPU DMA is read lazily: a command that needs bits pulls the next
  quadword from the DMA (walking source-chain tags: refe, cnt, next, ref,
  refs, call, ret, end; IRQ+TIE ends) and the DMA completes (interrupt) when
  its data has been consumed, as on hardware where it stalls on a full FIFO.
- **Output** is a queue drained into the fromIPU DMA's destination; the DMA
  completes when its quadword count is reached.
- **Commands run on their own Windows fiber.** If a command needs bits and
  none are queued or in a running DMA, the fiber switches back (IPU busy);
  a FIFO write or a new toIPU DMA continues it. Games that feed movies in
  chunks work without the decoder having to be restartable.
- Command completion raises INTC 8 (IPU).

## 3. IDEC (what movies use)

Per picture: skip FB bits; reset the DC predictors to 128 << IDP; then per
macroblock:

1. macroblock_address_increment (not before the first macroblock);
2. macroblock_type (`1` intra, `01` intra + quantiser), then dct_type (1 bit)
   if DTD is set in the command (field DCT: the four luma blocks interleave
   lines);
3. quantiser_scale_code (5 bits) if the type says so: **after** dct_type;
4. six blocks (4 Y, Cb, Cr): DC size (tables B.12/B.13, up to size 11) and
   differential, then AC run/level codes from table **B.14, or B.15 when
   IPU_CTRL.IVF is set**, escape = 6-bit run + 12-bit level (MPEG-1 style
   8/16-bit when MP1);
5. inverse quantisation `level * q * W[n] / 16` with W from SETIQ (stored in
   zigzag order, also when the coefficients use the alternate scan), q = 2 * code (QST 0) or the non-linear table (QST 1), DC
   times 8 >> IDP; MPEG-2 mismatch control (or MPEG-1 oddification when MP1);
   zigzag or alternate scan (AS);
6. inverse DCT (float, separable), clamp to 0..255;
7. colour conversion with the IPU's coefficients (Y 1.164, Cr->R 1.594,
   Cr->G -0.8125, Cb->G -0.391, Cb->B 2.016, in 1/64 units), alpha from the
   SETTH thresholds, and for RGB16 output (OFM) a 4x4 dither (DTE);
8. output the 16x16 macroblock (1 KB RGB32 or 512 B RGB16, row-major).

The picture ends when the next 23 bits are zero (a start code). **The IPU
then stands at the start code's `00 00 01` prefix**: the data before it is
padded with zero bytes to a byte boundary, and the game skips the start code
with `FDEC 32` before reading the next frame's header.

Tables: macroblock increments/types from pl_mpeg (MIT), DC sizes and DCT
coefficients (B.12-B.15) as standard data; decoded with 16-bit lookup tables.

## 4. Eternal Poison's movie player

Movies are `/movie/sNN/sNN.ipu` (video) + `sNN.ag` (audio, the same stereo
ADPCM stream format as the music) in MOVIE.DAT. The `.ipu` file is Sony's
"ipum" stream: `"ipum"`, size, width, height (640x480), frame count, then per
frame a header byte and an MPEG intra picture ending with a start code.

Per frame the game does: `FDEC 0` (peek), `FDEC 8` (consume the header byte),
`IPU_CTRL = header << 16` (the header carries IVF/QST, and bit 2 becomes the
command's DTD), `IDEC` (RGB16, dithered, quantiser 1) and a fromIPU DMA of
640x480x2 bytes, then `FDEC 32` over the start code. Set-up: reset, BCLR,
SETIQ x2 (intra and non-intra matrices through the FIFO), SETVQ, SETTH; the
file data comes through a toIPU DMA chain, refilled in ~290 KB chunks.

The picture's pace is timer 0's display lines, not the audio (docs/MOVIE_SUBTITLES.md
"Timing": 2.5 % too fast here until the code patch `movie_pace`). The player starts the `.ag` stream on slot 4
and polls the sound driver (EZMIDI):

- `0x205` "is the stream in slot N playing?" (event flag bit
  `0x01000000 << slot`, set by EZMIDI's stream thread when a stream starts,
  cleared when it ends): **1 while playing, 0 when done.** The port had this
  inverted (it happened to work for voice lines); the movie start-up waits
  until the stream plays and the stop path waits until it is done.
- `0x209` "has the stream buffered enough to start?" (bit 0 of the slot's own
  event flag, set after the prefill): returned in word 2 bit 0 of EZMIDI's
  status block. Our streams read the disc on demand: ready at once.
- EZMIDI answers every command with the same status block (word 0: 0x205
  result, word 1: 0x206, word 2: flags), now kept between calls.
- `0x208 {slot, 1|0}` plays / pauses the stream (event flag bit 4).
- `0x201`'s **+288 is the mode**: bit 1 set (3: music, 6: most voice lines)
  plays as soon as the stream is loaded; clear (0: movie sound, 4: an enemy's
  3D attack voices) loads and waits for 0x208, after the game has asked
  0x209. The port used to play everything at once: a 2048-byte clip played
  and ended before the game asked 0x209, so the answer stayed "not ready"
  and the prologue battle froze when the enemy attacked (2026-12-10). Such
  streams now load paused.
- `0x207 {slot or -1 for all, 1|2}` holds (1) or resumes (otherwise) a slot:
  a request bit EZMIDI's stream thread acts on (slot flags bits 8-9; held:
  bit 7). The enemy's 3D attack holds the field music on slot 4 and
  resumes it afterwards.
- `0x201` starts a stream (music, movie sound, voice clip) in the slot at
  **+284**; `0x202` **stops** the stream in the slot at +284 (the rest of its
  buffer is left over from the previous request). Skipping a movie sends
  0x202 for slot 4. The port used to guess slots and took 0x202 for a voice
  clip at the start of the archive (the "snorting"); see section 6.
- **Volume is per slot and persists**: the player sets slot 4 to full
  (command 2: volume 256, 0 frames) *before* starting the `.ag` stream. The
  port used to start every stream silent and wait for a fade-in (which the
  music always sends after starting), so movies had no sound.

## 5. How it was found (method)

1. New Game showed black; the thread dump (F12 / EP_EXIT_AFTER, docs/
   TEST_SCRIPTS.md) showed all threads waiting and nobody touching the IPU.
   A kernel-call trace (`EP_TRACE=1`) showed the main thread polling the IOP
   every 3 ms; `EP_TRACE_RPC=1` named the call (EZMIDI 0x205), and reading
   EZMIDI.IRX's handler (decoded with the recompiler's MIPS decoder) gave the
   flag semantics. (A detour: timer/alarm code looked suspicious; a trace of
   the timer 2 handler, `EP_TRACE_TIMER=1`, showed alarms were fine.)
2. With the audio question answered, `EP_TRACE_IPU=1` logged the exact
   command sequence; the decoder was written for what the game uses.
3. The first frame failed after 29 macroblocks. A ~100-line Python model of
   the decoder run on the file (black first frame: identical macroblocks, a
   42-bit period) showed the end-of-block code had to be `0110`: table B.15,
   i.e. IPU_CTRL.IVF, set from the frame header. Then a byte-alignment issue
   at the start code (second frame). Then all frames decoded.

## 6. Status and limits

- Eternal Poison: the opening movie (s04, 3618 frames) plays in real time
  with sound; the game continues to Character Select and the next movie.
- Not implemented: BDEC, VDEC, CSC, PACK (logged once when used). Games that
  decode with BDEC + CSC (MPEG-2 with P/B frames via sceMpeg) need BDEC
  (block decode to YCbCr, CBP, motion handled by the EE) and VDEC.
- IDCT is float; the PS2's is an exact integer IDCT. Differences are
  invisible but not bit-exact.
- Decoding runs on the EE thread at command time (a 640x480 frame is well
  under a millisecond of work in practice); move it to a worker if a game
  decodes larger or more frames.

## 7. Reusing it

Copy `ipu.c`, `ipu_tables.h`, the hw.c routing (IPU registers 0x10002000-3F
as 64-bit, FIFOs at 0x10007000/0x10007010, DMA handlers 3/4) and the docs.
Then trace the game's sequence with `EP_TRACE_IPU=1`. The commands are
generic; what differs per game is the player around them (audio sync,
file streaming), which usually lives in the game's sound/streaming driver.
