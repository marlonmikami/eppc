# Graphics stream record / replay

Records everything the VIF1 / GIF / GS side receives, item by item, with a
small digest of its state after each item; `gfxreplay` replays a recording
offline through the same code, on one thread, deterministically, and compares
the digests.

What it answers in one step, for a graphics bug that is hard to catch live
(intermittent, timing-dependent, only with the graphics thread):

| replay result | meaning |
| --- | --- |
| the replay shows the problem too (VIF1 parser stuck, no FINISH, a runaway VU1 program) | the **input** is wrong: what the EE (game code, DMA chains) produced |
| the replay is fine, a digest differs at item N | the **processing** in the game was disturbed at item N (e.g. a race with another thread) |
| no difference, no problem | the graphics side is not the cause: look at the EE / kernel side |

And the replay repeats exactly, so a fix in VIF1/VU1/GS code can be tried on the
recording in seconds, without a game run.

Files: `runtime/src/gs/gfxrec.c/.h` (recorder + digest), `tools/gfxreplay.c`.

## Recording

```
EP_GFX_RECORD=gfx.bin "Eternal Poison Recomp.exe"        # from boot to exit
EP_GFX_RECORD_MEM=1                             # also hash VU1 data memory per item (slower)
```

Works the same with and without the graphics feed thread (`EP_ASYNC_GS`): the
recorder sits where items are *processed* (`proc_vif1`, `proc_path3`,
`proc_call` in gfx.c), on whichever thread does that, so items are in
processing order and there is one writer.

Item kinds: VIF1 data (DMA chain blocks and FIFO writes, stored with the 16
bytes that follow them: the unpacker may read that far), PATH3 data (GIF DMA),
and ordered calls (display flip, display capture). Size: roughly the VIF1 +
GIF traffic, a few hundred MB per minute of 3D. Keep recordings in `logs/`
(game data: never commit them).

Digest after each item: VU1 instruction steps, a hash of the VU1 registers,
optionally of VU1 data memory, a hash of the VIF1 state, the words the VIF1
parser holds (a command waiting for the rest of its data), GS FINISH/SIGNAL
counts, primitives in the current frame.

## Replaying

```
gfxreplay [-a] [-v] [-f] [-n items] gfx.bin
  -a   keep going after the first digest difference
  -v   one line per item;  -f  one line per frame (flip)
  -n   stop after N items
```

Ends with the item and frame counts, the VIF1 parser state and the final
digest. Exit code 3 when a digest differed. A recording is valid only for the
build that made it (state layouts, VU1 images); the tool checks the VU1 state
size.

Not replayed: the DMA chain walk itself (its data is), EE-side register
writes outside the stream (GS privileged registers, CSR), interrupts. The
software GS draws during the replay.

## Porting it

The recorder needs only the processing entry points of the graphics side and a
digest function over that side's state; the replayer links the same VIF/VU/GS
sources with stubs for the log and the clock.
