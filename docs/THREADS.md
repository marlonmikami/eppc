# Threads and the thread checker

The PS2 ran the game on one main processor, with the graphics and sound units
beside it. The port spreads that over several Windows threads. This page maps
them, says what each one may touch, and describes the checker that reports
code running on the wrong thread (Diag builds).

## The threads

| Thread | Role | Started in | Runs | Shares with |
| --- | --- | --- | --- | --- |
| EE (the main thread) | `TC_EE` (also `TC_GFX`, see below) | main.c | the recompiled game; the guest threads are fibers on it (kernel.c), so is the IPU decoder (ipu.c); IOP services, memory cards, pad; the window's messages; presenting | everything below |
| graphics feed | `TC_GFX` | gfx.c `feed_thread` (`[Video] graphics_thread`, on by default since 2026-12-07; off in lockstep unless `EP_FEED_IN_LOCKSTEP=1`) | VIF1, VU1, GIF, the GS front end, the GPU renderers' drawing (with the GS thread: VIF1 and VU1, and how much of each GIF transfer a path takes) | EE: the feed ring (one writer, one reader, no lock); `g_gpu_lock` (the Direct3D immediate context: the EE presents under it); GS privileged registers (EE writes, feed reads); GS CSR (atomic); delayed interrupts (`hw.c g_delayed_lock`) |
| GS | `TC_GFX` | gfx.c `gsq_thread` (`[Video] gs_thread`, on by default since 2026-12-24; needs the feed thread; not with `EP_GFX_RECORD` or the feed diagnosis modes) | the GIF, the GS front end, the GPU renderers' drawing, the display flip and display register calls, in the order the feed thread queued them | the feed thread: the GS queue (one writer, one reader, no lock; nothing comes back: gif.c follows the tags on both sides); `g_gpu_lock` (it, not the feed thread, holds it); `feed_drain` waits for both queues |
| GS workers | `TC_GSW` | gs.c `workers_start` (software renderer only; cores - 2, at most 8) | rasterizing jobs | the graphics thread: the job ring, display capture (`g_disp_lock`) |
| audio | `TC_AUDIO` | audio.c | the mixer: decodes and mixes, never reads the disc | EE: everything under `g_lock` (audio.c) |
| stream reader | `TC_AUDIO` | audio.c `stream_reader` | reads the next 3 chunk pairs (~2 s) of every playing stream, outside the lock | the mixer: the read-ahead ring (`g_ring`, head/tail under `g_lock`) |
| disc loader | `TC_JOB` | iop_ezmidi.c `loader_thread` (not in lockstep) | the sound driver's loads: reads into its own buffers | EE: the job list (`g_jlock`); the EE applies finished jobs (`ezmidi_poll`) after `kernel_host_event` |
| texture map | `TC_TEXMAP` | gs/texmap.c (`EP_TEXMAP` only) | matching uploads to files | the graphics thread and the file loader: its own locks |
| shader compile | `TC_SHADER` | shaders.c | building a shader preset on a deferred context | the presenting thread: `g_next_lock`, `g_lib_lock`, `g_feed_lock` |
| screenshot, picture feed, RAM save | `TC_JOB` | d3d.c, gfx.c | writing a PNG or a file from a copy | nothing (they get their own copy) |
| controller | `TC_JOB` | host_pad.c (first controller read, when SDL3.dll loads) | SDL 3: polls the controllers every 2 ms | the game thread and the menu: the controller state under `g_lock` (host_pad.c) |
| watchdog, profiler | `TC_WATCH` | watchdog.c, prof.c | reading counters; suspending threads for their stacks | reads only |

The graphics role moves:
- The EE thread has `TC_GFX` until the feed thread starts. It keeps it when there is no feed thread (lockstep, `[Video] graphics_thread = false`) or with `EP_FEED_INLINE`.
- With the feed thread, the EE does graphics work itself only after `gfx_borrow()`. That function waits until the feed thread has done everything queued, so the feed thread is idle until the EE queues more. The EE gives the role back with `gfx_return()`. Screenshots, GS dumps and `EP_DISPLAY_LOG` work this way.

## The checker

Code: `runtime/include/thread_check.h` and `runtime/src/thread_check.c`. It is on in Diag builds (`EP_DEBUG_STACK`); in other builds every check compiles to nothing. `EP_THREAD_CHECK=0` turns it off in a Diag run.

- `tc_thread(roles, name)`: each thread, at its start.
- `TC_ON(roles)`: this code runs only on a thread with one of those roles.
- `TC_GPU()`: the Direct3D immediate context is used by the graphics thread or by a thread holding `g_gpu_lock`. gfx.c takes that lock through `gpu_lock()`/`gpu_unlock()`, which record the holder.
- `TC_CHANGED(what)`: a queued call found that a value it reads changed after it was queued.

The first failure at each check is logged on channel `thread`. The log line gives:
- the check's place;
- the thread's name and roles;
- the host call stack as exe addresses;
- on the EE thread, the guest call stack (the next `stack` line).

Later failures at the same place are only counted. At exit, one `summary:` line per failed check gives its count, followed by the number of checks that failed.

    python tools/thread_report.py "build/Diag/Eternal Poison Recomp.exe" ep.log

That command prints the reports with function names in place of the addresses.

## Where the checks are

| Check | Places |
| --- | --- |
| `TC_ON(TC_EE)` | hardware register reads and writes (hw.c `hw_read*`, `hw_write*`, `hw_update`, `hw_set_intc`, `dma_complete`); syscalls and interrupt raising (kernel.c); GS privileged register writes, DMA kicks, the vblank (gfx.c) |
| `TC_ON(TC_GFX)` | gfx.c's item processing (`proc_vif1`, `proc_path3`, `proc_call`); `vif1_write`, `gif_transfer`, `vu1_run`, `vu1_xgkick`; the GS front end (`gs_write`, `gs_hwreg`, `gs_image`, `gs_flush`, `gs_frame_flip`, `gs_display_request`, `gs_display`, `gs_save_pcsx2_state`) |
| `TC_GPU()` | the GPU renderers' entry points (gs_gpu.c, gs_hw.c, gs_gpu_mem.c) and the Direct3D presenting functions (d3d.c) |

Not checked yet: the audio thread's data (all of it is behind one lock), the texture map, and the shader compile handover. VU1 memory is also not checked. The EE reaches it directly only after a drain (`mem_vu1_access_hook`).

## Races found

- **The display registers (PMODE, DISPFB, DISPLAY), fixed 2026-12-12.** The EE wrote them as the game does, and the display call read them when the graphics thread ran it, which can be later. With the GPU renderers the EE normally waits for that call (`feed_drain` in `present_body`). In fast forward, though, skipped frames return before the wait, and the software renderer never waits. A flip the game made in between was shown a vblank early.
  - Found by: a `TC_CHANGED` check in `display_cb`. Diag runs with `EP_LOCKSTEP=0` at 8x hit it 1-6 times in each of 5 of 8 runs, on both renderers. At normal speed it did not happen.
  - Fix: the EE keeps its own copy (`g_ee_priv` in gfx.c), and each display call carries the values it had when it was queued. The display call sets `g_gs_priv_regs` from them, so the GS side reads the registers as of that vblank, as the PS2's display does.
