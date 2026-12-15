# EZMIDI: the game's sound driver, and the port's model of it

Study of 2026-12-11. The game plays every sound through EZMIDI.IRX, a driver module on the
IOP (the PS2's I/O processor) built on Sony's synth libraries (modhsyn, modsein, modsesq,
modmidi, libsd). The port does not run the IOP: runtime/src/iop_ezmidi.c answers the game's
calls to the driver and runtime/src/audio.c plays the sound. This file lists everything the
driver can be asked to do, what the port does with each request, and how runs report sound the
port cannot play.

## How it was studied

`tools/irx_study.py dist/data/MODULES/EZMIDI.IRX ...` (game data: never committed):

- `tables`: the driver's jump tables. The RPC dispatcher is the function at 0x00050:
  `switch (command & 0xFF00)`, then a jump table or compare chain per group.
- `dis`: the dispatcher (0x00050-0x00880) gives each command's handler and which words of
  the request it passes.
- `tree <depth> <handler>`: each handler's call tree, with the debug texts it prints
  ("PlayStreamReq", "SeSqStart", "ChgEffParam", ...) and its library calls. That names
  almost every command.
- `refs <address>`: who reads a driver variable (how the mixer volumes are used).

The driver was compiled without optimisation, so the code reads easily. Library calls are
numbered (`modhsyn#10`); Sony's synth modules are not documented in public, so their meaning
comes from how the driver uses them.

## Commands

A request is 308 bytes (`in` below, words +0, +4, ...). "Port" is what the port does.

| command | the driver | port |
| --- | --- | --- |
| 0x000 | binds the EE RPC server (start) | ignored: no effect on sound |
| 0x001 | **mixer**: +0 volume of synth port 0, +4 of ports 1-3, +8 master volume of one kind of stream, +12 of the other kind and of the battle voice lines (0x600), +16 stereo (1) or mono. 0x100 = full. | modelled (2026-12-11): +4 scales every SE, +8 the music slots (kind 0), +12 the voice clips (kind 1) and the battle voice lines. +0 is not used: SE banks are set on port 1. A change is reached over one 23 ms buffer. The game's usual mix is 0x100 / 0xff / 0x88 / 0xff (music at about half); the battle mix 0x100 / 0x88 / 0x48 / 0x88 |
| 0x002 | sub-command in +0: 0 stream volume {slot +4, volume 0-255 +8, fade frames +12}; 1, 2, 3 other stream controls (not studied); 4 nothing | 0 modelled; 1-3 reported as problems |
| 0x003 | **reverb** ("ChgEffParam"): +0 core, +4 mode, +8/+10 depth, +12, +16 | not modelled: the game only turns it off (mode 0; all 19 scripts and recordings 0-8, 2026-12-11). Any other mode is a sound problem with its values |
| 0x004, 0x005 | MIDI sequence load / control (modmidi) | problem if ever seen (never so far: music is streamed) |
| 0x006 | disc spin speed ("ChangeSpinReq") | ignored |
| 0x101, 0x102 | file loads into IOP memory (sound banks) | modelled (iop_ezmidi.c `file_request`) |
| 0x201 | play a stream or voice clip ("PlayStreamReq") | modelled |
| 0x202 | stop a stream ("StopStreamReq") | modelled |
| 0x203 | allocate a stream slot: +0 slot, +4 stereo (1) or mono, +8 rate, +20 its kind (which mixer volume, kept at +68 of the driver's slot) | the kind is kept (2026-12-11). The game makes slots 1, 2 mono kind 1 (voice clips) and 3, 4 stereo kind 0 (music) |
| 0x204 | free a stream slot | ignored (the port opens slots itself) |
| 0x205 | is a stream playing? | modelled |
| 0x206 | a slot's stream volume (answer word 1) | problem if seen (answered 0) |
| 0x207 | hold / resume streams ("PauseStream") | modelled |
| 0x208 | start / pause a loaded stream | modelled |
| 0x209 | is a stream ready? (answer flags bit 0) | modelled |
| 0x300, 0x301 | start the driver; its version | ignored |
| 0x302-0x304 | MIDI and synth control / reset / query | problem if seen |
| 0x401 | the per-frame SE list (below) | modelled in part |
| 0x402 | sets a synth flag (modhsyn#21, value 1); sent after SE bank loads | ignored (no audible role found) |
| 0x500-0x505 | **SE sequences** (modsesq): start {+16, +0, +4, +8, +28}, stop, stop all, save / restore voices, change | problem if seen (never so far) |
| 0x600 | **battle voice line** from EE memory: +0 two halves (not known), +4 address, +8 size of mono ADPCM, +12 rate, +16 volume left / right (0x100 = full) | modelled (2026-12-11) |
| 0x601 | nothing | ignored |
| 0x602, 0x603 | battle voice lines: set up / end ("KVoice", "TransVoice") | ignored |

Any other number: the driver prints "invalid RPC command"; the port reports a problem.

## The per-frame SE list (0x401)

The game sends a list of up to 127 entries of 10 words into IOP memory (0 or 0x1400, by +0
of 0x401); the driver's thread reads it each frame (function 0x0960c). Entry word 0 is the
type:

| type | the driver | port |
| --- | --- | --- |
| 1 | start a sound effect: +4 the game's handle for it (one more each sound), message 0xA0 \| bank (+8), program (+12), note 60, velocity (+16); +20 pan, +24 volume (repeated in the type 3 that follows) | modelled: velocity x the sample's volume (below) |
| 2 | stop the sound with handle +4 (velocity 0: the release) | modelled: the sample's release (below). The game stops every SE about 2 s after its start |
| 3 | set the controls of the sound with handle +4: +20 pan (0x40 = centre), +24 volume, scaled by a per-program value the driver looks up (`f0d858`), +28, +32, +36 flags | modelled: pan, and volume / 127 on top of the velocity. The per-program value comes from a table the game builds and sends at run time (RPC 0x8002); taken as full. Counted as a known gap when +24 is not 0x7f |
| 4 | stop all sounds of a port | modelled: every SE, with its release |

The banks themselves (read from the game's .th files, 2026-12-11): every program has volume
0x80, one tone and centre pan, so the level is in the sample entry (Smpl): +16 volume (0x64
or 0x80 of 0x80), +18 ADSR1 (0x80ff: instant attack, full sustain), +20 ADSR2 (0x5fc0,
some 0x5fc4 / 0x5fca: linear release at rate 0, 4 or 10 = about 0, 1 or 43 ms). So on the
PS2 a stop cuts a sound; the port fades over at least 3 ms (no click). About 15 SE samples
loop (end block flags 1|2, back to the last block flagged 4, inside the sample): they repeat
until stopped. Every other sample ends with flag 1, then a silent flag-7 block that is not
part of it (an earlier count took those for 168 more loops). On the scripted routes no SE is
longer than its stop and none loops, so stops are not heard there.

## The bank number (fixed 2026-12-11)

SE bank files (requests of kind 0x205 = .bd samples, 0x208 = .th table and HD header) carry
the bank number in the top half of +292. The port used to derive it from the request number,
which only matched the two banks loaded at start; the 3D attacks' own banks (e.g. mg08to10,
bank 3) were lost and their sounds silent. docs/HISTORY.md has the story.

## Sound health check

runtime/src/sound_check.c. Every request the port cannot carry out is reported:

- **problem**: a sound the game asked for that cannot play, or a command whose effect is
  unknown or not modelled. Logged as `sound] PROBLEM: <what>` the first time each distinct
  message occurs. Kinds: an SE whose bank or program is missing, a bank number out of range,
  a disc read that failed, data sent to the driver and not used, command 2 sub-commands 1-3,
  SE list entries of another type, and the commands marked "problem" above.
- **known gap**: something listed above as not modelled yet (SE volume changes without
  the per-program value, reverb). Only counted.
- At exit: `sound] check: N problems of K kinds; known gaps: ...`, then each kind with its
  count.

tools/parallel_runs.py counts the problem lines, prints the first five under the run, and
marks a run that would otherwise be ok **SOUND** (its log is kept). Checked 2026-12-11: with
the old bank-number bug put back, the owner's recording_0 replay came out SOUND with
"SE bank file ... for bank 260: out of range" and "SE bank 3 program 0: bank not loaded",
the bug exactly. With the fix: 0 problems on ws_battle, ws_town, prologue_combo and
recording_0.

## Loads in the background (2026-12-15)

File loads (group 1 and 2 requests) run on a loader thread unless the run is lockstep or
EP_SYNC_LOADS=1: the EE applies each finished load in request order (copy into EE memory,
SE bank data, a song or voice clip on its slot) and then wakes the thread named at +0x18.
Songs and voice clips name no thread (0xffffffff): while one is loading, 0x209 answers not
ready and 0x205 still playing for its slot, and a stop (0x202, or a volume stop through
command 2) cancels it. Music chunks are read ahead by audio.c's stream reader. Why and the
measurements: HISTORY.md, "Sound and picture snags from slow disc reads".

## Open

- Mixer, SE controls and stops were modelled on 2026-12-11 and wait for the owner's
  comparison with PCSX2. The doubtful part: velocity and the type 3 volume are both
  applied (the game sends the same value in both, so a sound at 0x45 plays at 0.30, not
  0.54). If quiet SEs (the most frequent, bank 0 program 1, uses 0x45) sound too soft, the
  synth applies only one of them.
- SE entry type 3: the per-program volume the driver multiplies by (`f0d858`'s table, sent
  by the game at run time).
- Reverb (0x003): not modelled; the game only sends mode 0 (off). A run that turns it on
  reports "reverb turned on (not modelled)" with the values.
