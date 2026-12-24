# History: investigations and fixes, as they happened

Moved out of docs/STATUS.md on 2026-12-10 so that STATUS stays short. The notes are kept as
written at the time (dated): causes, methods, measurements and dead ends. Some details are
superseded by later entries or by the topic documents; STATUS has the current state.

## Resume notes and task lists, 2026-12-01 to 2026-12-09

Earlier resume notes (2026-12-01; items 1-4 are done: performance, shadows, halos; kept as
history):

1. **3D battle attack view performance** (battle animations ON), measured 2026-12-01 with the
   user's recording (dist/recording_1.txt; replay: EP_PAD_SCRIPT=<copy> + "+16:exit", saves copied
   from dist; screenshot steps distort timing, leave them out when measuring):
   - fixed: its VU1 microcode was interpreted (27% of the EE thread): tools/vu1_update.sh
     (3 new images, one from dist/vu1_images: run it after the user plays new content);
   - the profiler's DLL samples were labelled as the exe's last function (32% "sscanf"); most
     of them are the EE idle-waiting (wait_for_event spins on host_seconds / QPC in ntdll);
   - now: game logic 60 fps, no EE stalls, but drawn 41-57 fps for ~3-4 s at the end of the
     animation. The limit is **VU1 throughput**: ~71 M instruction pairs/s at ~35 host cycles per
     pair (2.5 G cycles/s; more than a core at the peak). EP_ASYNC_GS=1 (VU1 on the feed thread,
     now safe with the GPU GS thanks to g_d3d_lock) does not help for that reason.
   - done (2026-12-01): VU1 recompiler labels only jump targets (docs/VU1_RECOMPILER.md):
     VU1 21-22 host cycles per pair in normal scenes (was 27), 24-27 in the 3D view (was 28-30),
     plus ~8 per pair for XGKICK. EP_VU1_CHECK: 0 differences in 1,000,000 runs.
   - still: in the heaviest seconds a frame is ~15-16 ms of work (two GS passes, FINISH ~7.5 ms
     apart; VU1 ~12 ms of it); frames that tip over are "late" (the game skips its scene), drawn
     46-56 fps for ~3 s. Next: the per-pair timing model (stall maximum, Q/P checks) is most
     of the remaining cost: compute it at generation time within straight-line runs between
     labels; and XGKICK (~8 cycles per pair: gif_transfer / GS submission).
   - tools added: EP_PROF=from,to (window), DLL samples named, EP_CLOCK_CALLERS=1 (who reads
     the clock), "GPU GS waits" perf line (driver/GPU waits per kind).
2. **FIXED (2026-12-01): shadows in the 3D attack view** - cause: VU1 flags (MAC, status, clip)
   were visible at once; on hardware they reach the flag registers 4 cycles after the op that
   sets them (end of the FMAC pipeline). The shadow-volume microcode (image 3afbe39f..., uploaded
   per frame by MPG pairs 0x000-0x370 just before the shadow list) tests MAC flags in the same
   pair as the op that sets them (e.g. "maddw vf14 | fmand vi2, vi8"): it read the new flags
   and built the wrong shadow-volume triangles (vu1replay with V1_FLAG_LATENCY=0 on saved runs:
   up to twice as many per run), so the destination-alpha count was wrong. Fix: vu1_core.h queues flag updates
   (Vu1Time.fq, V1_FLAG_LATENCY 4), committed per pair on the cycle model, drained between
   programs. Verified: shadow matches PCSX2; EP_VU1_CHECK 0 differences in 600,000 runs; the dark
   halo around enemies was NOT this (the doubled battle-map frame, fixed 2026-12-07; see Visual issues).
   Detours worth remembering: the empty list was only the between-frames state; PCSX2's
   vu1MicroMem in a savestate is whatever image is loaded at that moment, not "the" program.
   History of the investigation: no shadow under our units, and dark
   "3D-looking" slivers around the wolf's legs. PCSX2 dump: logs/snaps/..._20261201120606.gs.zst
   (wolf howling). Findings so far:
   - our GS replays PCSX2's dump correctly (shadow present): the GS is not the cause.
   - the game draws projected shadows in a separate pass: 20 sprites clear an off-screen buffer
     at fb 0x3200, then ~550 triangles (type 3, tme 0, rgba 8 8 8, alpha 0221 then 2021, test
     00050000) go into it, then 10 sprites composite it onto the frame (tbp 0x3200, alpha 2011,
     test 0003000f). Address 0x3200 is also where model textures (PSMT8, tbp 03200/03600/03900)
     are uploaded later in the frame.
   - in our game the clears and the composite happen but **no triangle is drawn into 0x3200**,
     in the wolf frame and in an enemy frame alike: the composite then copies model texture data,
     and the texels passing its alpha test are the dark slivers. One cause for both symptoms.
     (The enemy's red blob shadow is a different, direct technique and is fine.)
   - 2026-12-01, traced further: the shadow triangles are VU1 output (PCSX2 dump: path 1, tag
     0x302240000000800c, regs A+D/RGBAQ/XYZ2: an ALPHA write per triangle, 0x68 / 0x62 =
     alpha 0221 / 2021, a shadow volume counted in destination alpha). In our frame the game
     uploads that template and ALPHA pair into VU1 memory (0x2d, 0x11c) and a shadow microcode
     (MPG at pairs 0x000-0x370), but never starts it: the frame's DMA chain has two list heads at
     EE 0xcbb0a0 / 0xcbb0c0 (reset each frame by f_1c9450 to "next -> following head"), packets
     are linked in by f_1c9520 (insert: a1 list, a2 start, a3 end; tail pointer at +16); only the
     second list gets a packet (the clears/composite at 0xced540), the first stays empty.
     Dead end checked: f_1c99b8 / f_1cbb78 / f_1e87b8 never run, but they draw the 3D
     tracking arrows (classes tracking_arrow_*_t), not shadows.
     Correction (savestates SS6/SS7 = wolf howling in PCSX2, logs/): the list IS filled in our
     game too, in some frames: our RAM at the same moment (script step "ram") has the same
     packet at 0xcf4690 as PCSX2 (cnt 22: UNPACK 9 qw to VU1 0x112, then per object: UNPACK 4 qw
     to 0x10e, call a 152-qw geometry block (identical bytes), FLUSH). EP_TRACE_TAG=cbb0a0 shows
     the VIF1 DMA passing the list with the packet linked (so not a DMA-timing race;
     EP_VIF1_DMA_DELAY_US was tried and did not help).
     VU1: the shadow program (pairs 0x000-0x370) is byte-identical in PCSX2's vu1MicroMem and our
     image dd55dc8b1f8b9c19; the control cells in VU1 data memory (0x1c, 0x4f, 0x50, 0x53-0x5f,
     0x11b-0x11e) are identical too (SS6 vu1Memory.bin vs our vu1_step_3.bin). Yet our runs of
     the shadow pass log programs 0x0000 / 0x0020 / 0x0090 only, no XGKICK, while in PCSX2 the
     pass kicks ~550 triangles (path 1, tag 0x302240000000800c).
     Next: trace the shadow image's own 0x0090 run (EP_VU1_TRACE picks the first run at that
     address in the frame, which was another image: make it select by image hash too), follow
     the jr vi6 dispatch (routine address from VU1 mem 92/93) to the kick at 0x0730 / 0x0ae0 /
     0x0eb8 and find the instruction whose result differs from the hardware (suspects: CLIPW +
     FCAND clip-flag tests at 0x0a38/0x0a60, 0x0e08/0x0e30, FMAND at 0x0e18 - flag semantics).
     Tools added: script steps "ram" (EE RAM + VU1 data memory: ram_step_N / vu1_step_N.bin),
     EP_TRACE_TAG=addr (log DMA passes of a tag), EP_TRACE_TAG_NEXT=addr (trace two frames the
     first time that tag links elsewhere), EP_VIF1_DMA_DELAY_US (experiment, off by default).
   - next (older note): find why the shadow triangles never reach the GS: does the EE issue the shadow pass
     (VIF/MSCAL after the 0x3200 clears) and does VU1 output nothing (all clipped: check the
     shadow projection matrix the EE uploads, VU0/FPU math) or does the EE skip the pass?
     Method: EP_GS_DEBUG_FRAME=<vblank> with the replay (frame = script seconds x 60; replay
     tests/scripts/replay_shots.txt: shot k at 67.2 + 0.5 k s), stderr = primitive list
     (parser: per group tme/alpha/test/rgba/fb), game.log = VIF/VU1 trace of that frame.
   - also: software and GPU GS differ slightly on this dump (no pixel by more than 8 levels):
     a small rounding difference to find later (bit-exactness).
3. **Flickering shadow around units inside an attack's range indicator** (FIXED 2026-12-07,
   owner confirmed: the doubled battle-map frame, see Visual issues) (battle map, user,
   2026-12-01): a slight flicker around enemies and allies standing in the highlighted range.
   Evidence to come (PCSX2 dump / video). Possibly the same family as item 2 (shadows), or
   depth/ordering of the range overlay vs the unit shadows.
4. Performance, next steps: done (VU1 1a-1d, graphics thread: 60 fps); the timing model and
   XGKICK cost were not needed.
5. (closed 2026-12-07, owner: "fast forward works wonders, nothing to fix") Fast forward smoothness: at 2x every other of 120 frames is shown; on a 120 Hz monitor show
   all, or pace the shown frames evenly. Also user saw fast forward switch off once at the end of
   a 3D animation (only Tab toggles it; the log says "fast forward on/off").
3. Done 2026-12-07: the logo skip is in the game's own logo sequence (runtime/src/logo_skip.c,
   "Logo skip" below); the 32x fast boot is removed entirely, so the "fast boot misbehaves
   with vsync on" report should be gone too (no report since).
4. Bonus goals (goals.md): brighter subtitle text (done: the dialog fix), upscaling + PCSX2-like
   graphics options (GPU_RENDERER.md section 12; open), CRT shaders (done), 16:9 (done).
5. Test scripts and anchors: docs/TEST_SCRIPTS.md. The load list preselects the NEWEST save; after
   loading the checkpoint save, X at the door opens the menu (SAVE = 7th entry); overwriting asks
   with "No" preselected (Right, X).

**Queued tasks (owner's list, 2026-12-01)**, in this order unless the owner changes it:
- [x] GS dump writer: tested (state identical to a screenshot; shadow pass structure matches
      PCSX2's). The declaration stays in `gs.h` (moving it would cost another 10-minute rebuild).
- [x] Settings renamed to `game.ini` (the old file is taken over at start, checked).
      Leftover: the comment in `runtime.h`, with the next change that touches that header.
- [x] Pad scripts timed in game frames (display flips): the old recording replays at 4x (26 s)
      and 8x (18 s). The owner re-recorded the attack route: `dist/recording_2.txt` (new clock) is
      the reference route; at 8x it reaches the 3D attack in ~21 s (then `+0:ff` for 1x).
- [x] (closed 2026-12-07: tests only; VU1 1a-1d and the graphics thread made the game much
      faster since; not re-measured) Black frames in very fast replays (4x-8x): the game cannot keep up and draws its
      "late" black frames; the hold-the-previous-picture rule covers at most 4 in a row. Harmless
      to play (Tab 2x keeps up); for tests, drop to 1x with an `ff` step before screenshots.
- [x] (done 2026-12-07: chunked images, ~30-45 s; see Testing tools below) Build time
      (2026-12-02): the 7 recompiled VU1 images took ~10 min (one giant function each;
      the slowest file sets the pace). Next: measure one image at -O3/-O2/-O1 (compile time and
      cycles per pair); a build option for test builds with only the images a scene uses; later,
      split images into chunks at jump targets (smaller functions, many parallel files).
- [x] (superseded 2026-12-07: VU1 1a-1d, 10.3 cycles per pair, flag skips on again)
      **VU1 speed after the flag fix** (2026-12-02), 3D attack, host cycles per pair without
      XGKICK: before the flag fix 22-27; flag pipeline (eager) 36-47; bookkeeping only for
      flag-setting pairs 29-45; flags committed only where read (lazy, ring buffer) **31-37 = now**
      (EP_VU1_CHECK 0 differences / 380,000 runs; screenshots correct). A generation-time
      "skip updates nobody sees" analysis (vu1gen `flag_skips`, off; EP_VU1GEN_FLAG_SKIPS=1 turns
      it on) broke the 3D scenes even after fixing the clip-only case: needs a per-run test of
      the generated code against the interpreter before it can come back (vu1replay can only
      run the interpreter path today). Attack still dips to ~45 fps for ~3 s.
- [x] **EP_ASYNC_GS hang fixed** (2026-12-02): the game relies on the console's guarantee that a
      frame's graphics work is done by the next vblank (it checks FINISH right after the vblank);
      with the feed thread the work could still be queued, the game took a path it never takes on
      hardware (kicked a half-built chain: a REFE tag at 012556f0 reading 004f1fd0, inside the
      program image) and the stream turned to garbage. Fix: at each vblank the EE waits until the
      feed thread has done everything queued (vblank_sync_hook = feed_drain). 18/18 runs ok
      (tools/parallel_runs.py); was 0/10. Found with the watchdog reports, the feed sequence
      check and EP_TRACE_DMA_SRC. Also fixed on the way: CSR races, VIF1 trailing bytes, IMR latch.
- [x] (goal reached 2026-12-07: 3D attack locked at 60 fps, 60 even on one core; 2a optional)
      **Performance plan** (owner, 2026-12-02: "why is this slow with so much more power than a
      PS2?"). The cost is VU1 (~70 M pairs/s in the 3D attack, ~40 host cycles each) and running
      the PS2's parallel units in sequence; the game's own code is ~1 ms per frame. In order, each
      measured with the frame profiler + EP_FPS and verified with EP_VU1_CHECK / vu1replay /
      gfxreplay / parallel runs (correctness before speed):
  - [x] **1a. Flag skips** (2026-12-02): updates nobody can see skip the flag pipeline (~1000
        pairs per 3D image). The core bug that broke them the first time is fixed
        (docs/VU1_RECOMPILER.md). EP_VU1_CHECK (now compares what the next run sees, and lists
        every differing part): 0 differences in 2 x 560,000 runs through the 3D attack.
        VU1 in the attack's heavy part: 30-34 host cycles per pair without XGKICK (was 38-40);
        slow frames VU1 10.6 ms (was 11.7), VIF1 2.3 (2.8). Drawn fps in the heavy part
        unchanged (44-48): a peak game frame still needs more than a frame of work.
  - [x] **1a fix 2** (2026-12-06): the reset of the newest flag values also ran on the pairs
        after a skipped one (clip history entry lost, 2 runs in ~560,000, in 3 of 4 runs); now
        only after FCSET/FSSET (identical without skips). Found by checking a batch, not 2 runs.
  - [x] **1b. Timing model at generation time** (2026-12-06): tools/vu1gen.py keeps only the stall
        checks and ready-time stores that can matter (a read can only stall on a write in the
        previous 3 straight-line pairs; ~10% of checks and ~30% of stores remain;
        vu1_step_ft's tm mask). EP_VU1_CHECK: 0 differences in 6 x ~540,000 runs through the
        3D attack. With 1a: 26-28 host cycles per pair in the heavy part (38-40 before 1a),
        VU1 9.6 ms per slow frame (11.7), slow frames 15% (22%); heavy stretch ~4 s at 45 fps
        (was ~6 s at 44-48). Still to do for 60 fps there: 1c, 2a.
  - [x] **1c. SIMD** (2026-12-07): the FMAC arithmetic, the PS2 float rules (input clamping,
        result fix-up) and the MAC flags as branchless 4-lane SSE code, in the recompiled images
        only (V1_SIMD); the interpreter stays scalar as the independent reference. Bit-identical:
        vu1replay -c 0/2800, EP_VU1_CHECK 0 in 6 x ~540,000 runs. 24.0 -> 16.4 host cycles per
        pair (vu1replay -b). 3D attack: min 53-57 fps (was 44-45), 1 s below 58 (5-6), mean
        59.3-59.7 (~56). In dist.
  - [x] **Graphics thread after 1a-1c** (2026-12-07): with VU1 cheaper, EP_ASYNC_GS=1 (graphics
        work beside the EE, done by each vblank) holds the 3D attack at a locked 60 fps: min 60,
        0 s below 58, in 3 of 3 runs (without it: min 56-57, 1 s below 58). 12/12 runs of the
        full route ok; EP_VU1_CHECK 0 differences in 6 x ~1.15 M runs. **On by default** since
        2026-12-07 (owner): `[Video] graphics_thread = true` (EP_ASYNC_GS=0/1 overrides); default
        build: 12/12 ok, attack min 58-60 fps. Overview of the work: docs/PERFORMANCE.md.
  - [x] **Fast forward through the attack** (2026-12-07, owner's request): tops out at ~2x mean,
        ~1x at the peak, for any setting 2x-8x (docs/PERFORMANCE.md); limit: VU1 work per game
        frame. Idea noted: skip graphics work of frames never shown (needs proof: VU1 state).
  - [x] **1d. Per-pair overhead** (2026-12-07; for slower PCs): vu1replay -p found the hot code
        (one 18-pair vertex-transform loop = half of the busiest image). Static masks (sm): what
        a pair can need is known at generation time (Q/P commit only where Q/P are read, branch
        and end checks only after branches / E bits, vf0 reset only where vf0 can be written,
        the image's "flags used" as a constant): 16.4 -> 11.4 cycles per pair. 4-lane ITOF/FTOI,
        LQ/SQ and MOVE/MR32 (16-byte register traffic: 4-byte stores followed by a 16-byte load
        stall the CPU; ITOF/FTOI alone was slower until loads/stores followed): -> 10.3.
        EP_VU1_CHECK (now commits pending Q/P like the run's end does): 0 differences in 6 x
        ~1.2 M runs (graphics thread) and 6 x ~0.57 M (one core); 12/12 robust. Attack at 60 fps
        even on one core (graphics_thread off: min 60, was 56-57). Fast forward through the
        attack: 8x setting -> 2.9x mean / 2.0x min (was 2.2 / 1.6). In dist. Keeping VU1 registers
        in host registers was not needed after this; revisit if a profile points there.
  - [ ] **2a. Split the graphics thread**: VIF1+VU1 on one, GS submission (XGKICK packets,
        PATH3, GPU) on another, as VU1 and the GS run side by side on the console (~2-4 ms at
        the peak).
  - [ ] **2b. VU1 runs in parallel** (research; largest lever on 6+ cores): from the generated
        code, know which VU1 memory and registers a program reads before writing; when a run does
        not depend on the previous run's outputs, run it on another core and merge results in
        order. Prove with EP_VU1_CHECK-style comparison against sequential runs.
  - [ ] **3a. Reuse VU1 results**: same program + same inputs (static map geometry, still camera,
        UI) = same XGKICK output; cache by input hash and skip the run. Helps the battle map more
        than the moving-camera attack. Memory: plenty.
  - [ ] **3b. Use modern memory for quality**: upscaled rendering and larger GPU texture caches
        (with the upscaling goal); optional disc image in RAM (instant loads).
  - [ ] **4. VU1 on the GPU** (owner: "could change everything for these ports"; LATER, when the
        rest is settled): recompile VU1 microcode to GPU compute shaders, vertices processed in
        parallel the way GPUs are built for. Hard parts: exact float rules, flags, branches, keeping
        XGKICK packet order. Not known to be done by any emulator; a flagship for the
        ps2-recomp-template. Start with a feasibility study on captured runs (vu1replay data).
- [x] (superseded 2026-12-07: VU1 1a-1d + graphics thread, locked 60 fps)
      **Graphics work per frame is the limit, not overlap** (2026-12-02, frame profiler +
      EP_FPS): with the feed thread correct, the 3D attack's heavy part is still 37-49 fps
      (normal mode 43-49). At the peak the graphics work alone is ~23 ms per frame (VU1 17.5,
      VIF1 3.8, GS kick 2) and the EE ~1 ms, so overlap cannot help. Next, in order:
      1. VU1 speed: per-pair cost is 38-44 host cycles in the attack (22-27 before the flag fix):
         flag/timing bookkeeping at generation time, verified with vu1replay, gfxreplay and
         parallel runs (correctness before speed);
      2. split the feed: VIF1/VU1 on one thread, GS submission (XGKICK, PATH3, GPU) on another.
      EP_ASYNC_GS stays opt-in until it brings a gain.
- [x] (done 2026-12-07: [Video] graphics_thread, on by default, VIF1/VU1/GS beside the EE)
      **Run the PS2's parallel units in parallel** (2026-12-02, from the frame profiler,
      docs/FRAME_PROFILER.md): in the 3D attack's slow frames the game's own code is 0.5 ms,
      while VIF1 + VU1 + GS kick take ~16.5 ms in sequence on the main thread, and a missed
      vblank adds ~10 ms of waiting. Design VIF1/VU1 (and GS submission) on their own thread(s)
      beside the EE, like the console (and PCSX2's MTVU). The old feed thread (EP_ASYNC_GS) is a
      starting point; its earlier failure: VU1 alone was over budget at the peak, so VU1 speed
      still matters, but parallelism comes first. Also explain the waiting (which event the
      EE waits for in a slow frame) with a per-frame event timeline.
- [x] (not needed for now, 2026-12-07: 60 fps on one core) Remaining VU1 performance steps:
      timing model at generation time, XGKICK cost (item 1).
- [x] Owner confirmed (2026-12-02): 3D shadows correct.
- [x] **Halo / dark shapes around units in the attack range: FIXED, owner confirmed in dist
      (2026-12-07)** (owner, 2026-12-02; it flickers). Not the flag bug.
      ROOT CAUSE (2026-12-07): our DMA never wrote TADR/MADR back after a chain. Each vblank the
      game restarts VIF1 DMA at 001db1f8 (CHCR 0x145) without setting TADR ("continue the chain"),
      then sets TADR to the new list and kicks it (001db244). On hardware/PCSX2 TADR is still on
      the previous chain's END tag, so the restart moves nothing; ours re-sent the whole previous
      list: every battle-map frame was drawn twice (13,901 prims per vblank vs PCSX2's 6,951), the
      extra copy into the buffer the game had not cleared. Its stale destination alpha (0x86) made
      the unit's soft-edge pass (DATE, DATM 0) fail, so the dark copy underneath showed as the
      outline. Fix: dma_run_chain returns TADR/MADR as the hardware leaves them (vif.h), both DMA
      kicks write them back. After: one scene per clear, 0 into an uncleared buffer, no outline at
      1x (frame-by-frame GS dump of the targeting moment), ~6,900 prims on the map, route2_battle
      8/8 ok, attack scene 60 fps. The notes below are the investigation. (The dark block cutting into the green tiles in the owner's
      screenshot is level geometry in front of them: correct, not this bug.)
      (The investigation's dumps, logs/halo/, were deleted 2026-12-07 after the fix.)
      2026-12-07: the dark soft ellipse is the game's blob shadow (SYSTEM.DAT cir_sdw/sdw_000.tm2,
      128x64 grey ellipse with alpha), drawn under every unit and visible on the bright range
      tiles. Our GS matches PCSX2 on the owner's battle-map dump; our software and GPU renderers
      agree on our attack-range dump (logs/halo/). Open: whether the PS2 shows it on range tiles,
      and the flicker (shadow and tile at the same depth?). Waiting for the owner's PCSX2 test
      (savestate SS5_During_Battle_Attack_Area; maybe a PCSX2 setting removes it).
      2026-12-07 later: the owner's screenshots (targeted enemy on range tiles) show a crisp black
      outline around the sprite in ours, none in PCSX2. Reproduced in the test build (not a dist
      difference): it appears only in some frames (the flicker); single screenshots usually caught
      good frames. A 24-vblank GS dump of the targeting moment (logs/halo/ours_target_24frames.gs,
      EP_GS_DUMP_FRAMES=24) replays it: frame 14 has the outline, 3 and 12 not
      (logs/halo/ours_target_frames.png); software and GPU renderers agree. GS_PROBE on an outline
      pixel: a darkened semi-transparent copy of the unit (vertex colour 16,15,15, alpha 62) passes
      or fails the depth test (GEQUAL) depending on the depth left at that pixel by earlier passes;
      every frame ends with a full-screen half-pixel softening pass that writes z 0x7f00. Next:
      the owner plays our dump in PCSX2's GS dump player (frame 14): outline there too -> the game's
      data differs (EE/VU1 side, e.g. a depth clear or draw order); none -> our GS (depth rules).
      Side finding: screenshot steps every frame often gave black pictures (both thread modes).
      Same cause, fixed with it: a 25-shot battle script gives 6/25 (graphics thread) and 22/25
      (without) black shots with the old exe, 0/25 in both with the fix. Both frame buffers were
      really black then (shot_N_fb0/1), so the screenshot code itself was fine.
      Method: GS dump of that moment (gsdump step in a route), compare with a PCSX2 dump of the
      same scene; the range overlay vs the units' shadow/silhouette passes.
- [x] **Battle map below 60 fps** (fixed by the VU1 work, owner 2026-12-07; see the entry below) (owner, 2026-12-02: 48 fps in a screenshot, "feels worse after
      returning from the 3D scene"). Part of it is the flag-pipeline cost being removed now; then
      measure the map before and after a 3D attack (leak? growing lists? VU1 image churn?).
- [x] **Settings menu / button remapping** (done, owner confirmed 2026-12-07 with a controller, Back+Start opens it; later: fewer options). In-game overlay
      with Dear ImGui 1.93.1 (runtime/third_party/imgui, MIT; Win32 + DX11 backends, built as the
      ep_imgui static library; the exe links -static so no C++ runtime DLL). runtime/src/overlay.cpp
      (the only C++ file; C interface overlay.h): F1, Esc or Back+Start open it; gfx.c
      gfx_overlay_loop is a modal loop inside vsync(): the game thread stops there, clock_pause
      freezes host_seconds (not clock speed 0: kernel.c divides by it), audio_pause silences the
      mixer, the last picture is redrawn under the menu; on close g_pad_hold_off keeps the closing
      buttons from the game. Pages: Controls (controls.c: 14 PS2 buttons, controller button and key
      each, [Controls] in game.ini; capture with 5 s timeout, Esc cancels, controller must be
      released first; L3/R3 fast forward is off when LS/RS is mapped), Video / Audio / General
      (config_count / config_info / config_set: set in place, comments kept, missing keys added;
      hint table for lists / sliders / live options; shader list from shaders/crt, shaders/hdr and
      the Mega Bezel presets). Font Segoe UI at window height / 26. Tested with the pad script
      "menu" step (tour of the pages as present_shot_10N.png, then cross -> RB written to game.ini):
      all pages drawn, game resumes. Note: config_set rewrites game.ini with LF line ends.
      Owner's first try (2026-12-07): Quit and the dropdowns did nothing, the controller could not
      enter the page. Cause: SetNextWindowFocus every frame (focusing the window closes popups and
      pulls navigation out), and the page child window needed ImGuiChildFlags_NavFlattened. Fixed;
      Quit now posts WM_CLOSE (gfx.c exits outside its locks). The tour checks it with injected
      keyboard navigation (dropdown open, quit question shown).
      Open: in-game remap effect is only checked by hand.
      Owner's additions (2026-12-07): "Shader: on/off" button (shaders_toggle, shown when a
      preset is loaded: F8 for the controller) and "Restart game" (confirmation; CreateProcessW
      with the same command line and environment plus EP_RESTART_WAIT=<old pid>: main.c waits up
      to 10 s for the old copy to close before opening game.log / the memory cards; checked: a
      10 s wait held the start). [General] skip_logos_speed removed (placeholder until a real
      logo skip): fixed 32x.
      Restart opened behind the console and taskbar (owner): the old copy now starts the new one
      suspended, AllowSetForegroundWindow(its pid), resumes it; window_show calls
      SetForegroundWindow. No console any more (owner, 2026-12-07): linked -mwindows (GUI
      subsystem); game.log has everything; ep_fatal and the crash filter show a message box
      (ep_error_box; never in scripted runs or with EP_NO_DIALOGS).
- [x] **HDR** (built 2026-12-07, docs/HDR.md; owner confirmed on the OLED TV, 2026-12-07: works fine). [Video] hdr = auto /
      off / on, hdr_brightness 200, hdr_peak 600, hdr_saturation 1 (live in the menu). HDR10 swap
      chain when the window's display is in HDR mode; picture into an RGBA16F texture, our pass
      expands and PQ-encodes; HDR presets write HDR10 themselves; the menu laid over at paper
      white. Checked with EP_HDR=on (forced) and present_shot's HDR decode. Open: real-TV look,
      default levels, the Megatron parameters. Owner 2026-12-07: fine without shaders and with most;
      Mega Bezel oversaturated, settings ignored -> it was taken for an HDR preset (float output);
      fixed (HDRMode check). CRT scanline bands -> new [Video] scale = integer; still banded
      on the owner's 4K TV: the real cause was no DPI awareness (Windows scaling 150%: 2560x1440
      virtual screen stretched to 4K); now per-monitor DPI-aware. Restart still opened behind the
      taskbar (the old copy's foreground permission ends when it exits): after a restart only, a
      synthetic Alt press lets the new window take the foreground (log line "after restart"). Original plan: Owner: like RetroArch's
      own HDR setting, applied regardless of the shader. Plan: RetroArch's video drivers do it as a
      final pass after the shader chain (inverse tone map of the SDR picture, Rec.709 -> Rec.2020
      optionally, PQ encode; settings paper white, peak nits, contrast, expand gamut). Ours: an HDR10
      swap chain (R10G10B10A2 + DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) when the display is in
      HDR mode (IDXGIOutput6 colour space), the shader chain into an SDR texture, then our own final
      HDR pass; presets that do HDR themselves (shaders/hdr: Sony Megatron, crt-adamant,
      hdr_inverse_tonemap) get librashader's color_space = HDR10 and skip our pass. RetroArch is
      GPL: read for the approach and default values, write our own. Estimate 1-2 days + the
      owner's eyes on an HDR TV.
- [x] **CRT / post-processing shaders** (done, owner confirmed 2026-12-07; docs/SHADERS.md) (owner, 2026-12-07: 4:3 first, maybe art in the side bars
      for 16:9 later). runtime/src/shaders.c: RetroArch slang presets (.slangp) through librashader
      0.12.0 (C API headers in runtime/third_party/librashader, MIT; librashader.dll, MPL-2.0,
      official build, loaded at run time only when [Video] shader is set; a missing DLL or a bad
      preset logs the reason and draws as before). d3d.c hands it the picture and the 4:3 area of
      the back buffer. Its shader cache is off (it would go to AppData); compile at start 0.2-0.9 s
      (zfast-crt, crt-lottes, crt-royale). F8 on/off. Checked with present_shot_N.png on the battle
      map. Open: the owner picks the presets worth shipping (the collection is 129 MB, mixed
      licences per shader), a preset list/cycle key or settings UI, 448-line source vs presets
      that expect 240p (interlace detection), HDR presets with the HDR goal.
      [Video] shader_area = window (owner, 2026-12-07): the preset gets the whole window, for
      bezel presets that keep the shape themselves (Mega Bezel MBZ__5__POTATO checked).
      (Replaced 2026-12-09: no setting, Mega Bezel presets get the window automatically.)
      Heavy presets compiled on the first presented frame showed nothing for seconds while the
      game ran (menu music on a black screen, owner). Now compiled on a thread from d3d_init
      (librashader's deferred creation: its GPU set-up recorded on a deferred context, submitted
      on the first frame after); the plain picture shows until then. Mega Bezel POTATO is ready
      ~1.5 s after start, before the title.
      Owner: rather black than the game without its shader: while it compiles the presenter shows
      a black screen with "Compiling shader..." (GDI text in a texture, d3d.c). Owner: the title
      music then played behind it: main.c now waits (gfx_wait_shader) before loading and starting
      the game, window alive, until the preset is ready (Mega Bezel POTATO: 1.2 s); the game clock
      and the logo skip start after.
- [x] **Logo skip in the game's code** (2026-12-07, owner asked; "Logo skip" section): replaces
      the 32x fast boot, which is removed (main.c g_fast_boot, its black-screen present and
      60 s safety net in gfx.c; skip_logos_done is now title_reached). Owner: works.
- [x] **Grey conversation text** (2026-12-07, owner found it via 16:9; a bug in the game: PCSX2
      shows it too). The text was drawn first and the message box (a dark gradient from y 312,
      meant to sit behind it) over it: grey, second line hidden. Found with the owner's recording
      (tests/scripts/dialog_grey.txt) and a GS dump (text: VIF DIRECT; box: VU1 sprites, later in
      the same stream), then in a Diag build EP_WATCH_WRITES + EP_WATCH_VALUE=500000c4 (the
      text's DIRECT code: the writer's guest stack) and EP_BREAK_TRACE on both functions: the
      conversation loop f_00268ef8 runs the event script (f_00218638 -> f_0024b490 ->
      f_00267808, the text) before queuing the box (f_00267880). Code patch set dialog_text
      queues the box before the event script; [Video] dialog_text_fix (default on; the setting
      was dropped 2026-12-08, always on). The
      widescreen patch's three text box words (a workaround: box lowered) dropped. Checked:
      the dialog in 4:3 and 16:9, ws_town / ws_battle (conversations, menus, battle box).
      codegen: a code patch on a jump now replaces the jump with its delay slot.
      Owner confirmed in game (2026-12-07): fixed.
- [x] **16:9 widescreen** (2026-12-07, owner asked; docs/WIDESCREEN.md). The owner's PCSX2 pnach
      (Arapapa): 6 data words + 5 code hooks; the hooks jump to added code, useless for a
      recompiled game, so each became a compiled-in alternative instruction (codegen --patches,
      config/code_patches.txt), switched live. 16:9 picture, movies 4:3 (IPU activity). Checked
      with two owner recordings replayed 4:3 / 16:9 (tests/scripts/ws_town.txt, ws_battle.txt,
      saves tests/saves_ws): covered screens correct, menus stretched as on PCSX2. Open: menus;
      shaders with 16:9 (owner).
      Recorder fixes found on the way (docs/INPUT_RECORDING.md): sticks were not recorded (a town
      route went elsewhere), now positions ("lstick=x;y"); a press re-pressed while waiting behind
      a hold overwrote the earlier one (two identical lines); a short press during a long one got
      the long one's length; F12 shots jumped ahead of held presses; times now 1 ms, replays accept
      half a frame. Round-trip test tests/pad_record_test.c (CMake target pad_record_test).
      F12's RAM dump is written on a thread (one F12 on a loading screen held the game 6.6 s).
- [x] **No white window at start** (owner, 2026-12-07): the window was shown at creation, before
      Direct3D drew, with no background brush. Now a black class brush, created hidden, shown in
      window_show after a black frame is presented (and fullscreen applied).
- [ ] **DMA register state after a transfer: remaining gaps** (from the doubled-frame fix,
      2026-12-07; no known symptom in EP, matters for other games; owner 2026-12-07: do it only
      with a game that reads these registers, so it can be tested). VIF1/GIF (vif.c) and SPR
      (hw.c) now leave MADR/TADR/QWC as the DMAC does. Still missing: CHCR bits 16-31 (TAG, the
      last tag's upper 16 bits; some games read the tag ID there to see how a chain ended); IPU
      chain refe should leave TADR past the tag (ipu.c keeps it on the tag); channels "completing
      at once" (hw.c dma_start: not modelled) leave MADR/TADR untouched.
- [ ] **Testing tools** (owner, 2026-12-02: "let's do all of these"), from the EP_ASYNC_GS hang
      hunt, where each run replayed ~60 s of boot/menus and intermittent bugs needed many runs:
  - [x] **Graphics stream record/replay** (docs/GFX_RECORD.md): replays 32 M items with 0
        differences; showed the EP_ASYNC_GS hang is not in the graphics processing.
  - [ ] **Snapshots** (savestate-like: EE RAM, VU, GS, kernel/IOP state) to start a test at the
        interesting spot in seconds; also a player feature.
  - [x] **Stuck detection, test version** (docs/WATCHDOG.md, owner's design choices 2026-12-02:
        exit + report in tests): watchdog thread, verdicts HOST_HUNG / NO_FRAMES /
        SCRIPT_STALLED / GFX_ERRORS (exit codes 20-23), report with game thread states, host
        stacks, flight recorder (last 65536 events incl. kernel calls, interrupts, DMA, GS events).
        Later: picture-based rules (frozen / black picture while a script presses buttons).
  - [ ] **Bug-report mode for players** (owner: "would be great, later"): the watchdog without
        exiting, writing a report file to attach; with the settings interface.
  - [ ] **Thread-ownership checker** (Diag builds): mark shared structures with their owning
        thread, log the first access from another one (no ThreadSanitizer for this toolchain).
  - [x] **Parallel test runs** (tools/parallel_runs.py, docs/TEST_SCRIPTS.md): N runs at once,
        own folder and saves copy each, muted (EP_VOLUME), verdict per run incl. the watchdog's.
  - [x] **Build time** (2026-12-07): VU1 images are one shared object library for the game and
        tools, and each image is split into ~8 chunk functions in separate files (cut where no
        loop spans the cut; a dispatcher calls the chunk holding the current pair). All images:
        ~30-45 s instead of ~10 min, same speed (vu1replay -b). docs/VU1_RECOMPILER.md.
  - [x] **Offline VU1 check and benchmark** (2026-12-07): vu1replay -c / -b runs captured runs
        (EP_VU1_SAVE_RUNS + _FROM / _EVERY) through the recompiled images and the interpreter:
        every part compared, host cycles per pair per image (best of N, one core), interpreter
        fallbacks counted. Bench set: logs/vu1bench (2800 runs of the 3D attack, game data).
        Check of 2800 runs: 0.7 s; benchmark: ~1 s. Baseline: 23.9-24.1 cycles per pair.
  - [x] **Frame-rate summary** (2026-12-07): tools/parallel_runs.py --fps (EP_FPS per run, one
        run at a time). 3D attack route baseline: min 44-45 fps, 5-6 s below 58, mean ~56.
- [x] **Stuck detection for test runs**: done as the watchdog (testing tools above, docs/WATCHDOG.md); the
      brainstorm notes below stay for the later rules.
  **Stuck detection for test runs** (owner, 2026-12-02; tooling, not the game; brainstorm with
      the owner first). Scripted runs have hung several times without anything noticing: e.g. an
      EP_ASYNC_GS run where the game stopped drawing at the field map (clock and music running,
      0 primitives, waiting on a GS FINISH) and sat there for an hour. "Stuck" takes many forms:
      no new frames/primitives, frames but a static picture, a script step that never happens
      (its anchor event missing), threads all waiting on the same thing, the host process hung or
      deadlocked, a crash dialog, a soft lock in a menu loop. Ideas to discuss: a watchdog with
      several signals (flips, primitives, picture hash, script progress, guest thread states),
      a deadline per script step, an automatic report at detection (thread dump, last events,
      screenshot, GS dump) and exit with a distinct code; reusable for other ports.
- [ ] Clean old test output in `build/Diag` and `build/` if the owner wants.
- [ ] Game-independence (from the game.ini rename discussion):
  - [x] one per-game definitions file: `runtime/src/game_info.h` (title, port name, serial, ELF
        name and SHA-1, CRC, window class); the scripts read it via `tools/game_info.py`;
  - [x] log file `ep.log` -> `game.log` (code, docs, .gitignore; the comment in runtime.h with the
        next change to that header);
  - [ ] later, when a second game starts: the `EP_` prefix of the debug switches (e.g. `PORT_`);
  - keep game-named: the exe (now `Eternal Poison Recomp.exe`, owner 2026-12-07), repository, README (what players see).
- [x] Agent guide (docs/AGENT_GUIDE_DRAFT.md): grows with lessons; became CLAUDE.md on 2026-12-18.
- [ ] Fonts (2026-12-02, for sharper text): the English font is `/system/eng.dat` in DATA/SYSTEM.DAT
      (sector 0x1e8, 36864 bytes): a 256x288 4-bit image holding two 2-bit fonts (low 2 bits =
      even codes, high 2 bits = odd codes), 24x24 cells, 10 per row; widths in `eng_pro.dat`
      (224 bytes, codes 0x20-0xFF). Extracted and reordered for the owner in `logs/fonts/`
      (eng_font_ordered.png + README). `kanji.dat`/`kantable.dat` not decoded yet. Putting
      upscaled glyphs back needs higher-resolution text rendering (upscaling, or the runtime
      drawing text glyphs from a replacement texture).
- [x] **Fully portable** (2026-12-07, owner's goal): the program switches to its own folder at
      start (main.c output_dir_init), so game.log, F12 screenshots/dumps, F9 recordings, profiles and
      watchdog reports land next to the exe however it is started; EP_OUTPUT_DIR overrides (the test
      runner: per-run folders). Relative paths in EP_ switches now resolve from the game's folder.
- [x] **Battle map at 60 fps** (owner, 2026-12-07: "runs super fast now", after the VU1 work).
- [x] **L3 / R3 toggle fast forward** (owner's request, 2026-12-07): clicking either stick acts like
      Tab; L3/R3 are no longer passed to the game (it does not use them). iop_pad.c.
- [x] **Reference route flaky in the menus at 8x** (2026-12-07): 9 of 48 runs went off course
      (options left late, the wrong save loaded, an empty slot, a Status screen) and the watchdog
      stopped them (SCRIPT_STALLED). Not lost input: the game reads the pad once per frame on its
      main thread (f_0020b850 from 0010083c; "just pressed" = held & ~previous read), and every
      press reached it. The recorded presses came as soon as each menu appeared; memory-card scans
      and file loads finish on host time, so some runs needed a few more frames before the menu
      took input, and the press was ignored. Fix: 0.5 s more before the first press of each menu
      in the route2_* scripts (the replay* scripts already had it): 48 of 48 runs ok. Found with
      the new tools: watchdog_shot.png (the screen a stopped run was on), the "script release"
      log line (each press's length in vblanks and game frames), EP_BREAK_TRACE (Diag).
- [x] **Button prompts (owner's Xbox icons)** (done 2026-12-07; two owner follow-ups open at
      the end of this entry) (found 2026-12-07; tools/dat_extract.py lists and
      extracts the DATA/*.DAT archives, tools/tim2png.py converts their TIM2 textures). All in
      DATA/STATUS.DAT, 8-bit images with one 256-colour palette:
      `sysicn.tm2` 128x128, the icon sheet (circle, cross, triangle, square, L/R, L1 R1 L2 R2,
      d-pad plain and lit, START, SELECT); menu images with icons baked in: `sys027.tm2` (save/load
      "X OK / O Back / d-pad"), `sys009.tm2` (same row), `sys040.tm2` (main menu), `sys021.tm2`
      (small icons by SKILL), `sys004.tm2` (an "R1" badge). PNGs and editing rules for the owner:
      logs/prompts/ (keep size and positions, transparency, <= 256 colours). BATTLE/DMAP hold
      nested archives not scanned yet.
      Done 2026-12-07: tools/png2tim2.py (edited PNG -> TIM2: any whole-number scale, --bg for a
      flat background, unedited pixels keep their palette entries exactly) and mods/<game path>
      next to the program, loaded instead of the archive copy (iop_ezmidi.c). The owner's test
      sheet (B/A/Y/X face buttons) works in game; the game draws prompts from several images, the
      owner is listing every place that needs changing.
      **DECIDED route for distributing prompts** (owner, 2026-12-07): never ship edited game
      images (they contain the game's own art). Ship only our own icon pictures (B, A, Y, X,
      LB/RB, LT/RT, View/Menu, d-pad, ...; drawn by the owner or from a free-to-use prompt set)
      plus a layout file: for each game texture (archive path, e.g. /status/sysicn.tm2) which
      icon goes where (rectangle, scaling, anchor). At setup (the launcher, decided option A) the
      player's own copy of each texture is taken from their disc, our icons are pasted in, the
      result converted (png2tim2) into the player's mods/ folder. No game pixels leave the
      player's machine. Prompt styles (Xbox / Nintendo / PS) = icon sets with the same layout.
      To build when the owner's list of places is complete: the layout format, the paste step
      (tools/, reusable for other ports), a style setting (goals.md: button prompt style).
      2026-12-07 later: built. tools/icon_scan.py found every texture with the icons (all
      archives; real hits score <= 57, false >= 61): STATUS sysicn, sys004 (R1 only), sys009,
      sys021, sys027, sys040, sys042 (screen position menu); DMAP gallery/gathum01-09 (OK, Back,
      L1 R1); DMAP ev/ev136-161 (tutorial and help screens, some Japanese leftovers). BATTLE:
      none. Baked-in pictures only use circle and cross (plus d-pad, START, L1/R1); triangle and
      square only appear in the sheet. config/prompt_layout.json = 36 textures (38 later, see below), 64 face-button
      places; tools/prompt_paste.py builds mods/ from it. Owner's test (Arks' Xbox pack, first
      variant of A/B/X/Y; mapping cross A, circle B, square X, triangle Y) written to dist/mods;
      the game loads them (mods log lines). The owner's earlier sysicn test is kept in
      logs/prompts/owner_test_sysicn.tm2. The pack's README asks for credit ("UI Elements" by
      Mikkel Julian 'Arks' Petersen / Arks @ScissorMarks, https://arks.itch.io/xbox-buttons)
      wherever it ships. Next: owner checks in game, points out missed places (prompts drawn
      as text or from other sheets would not be found by the scan); then shoulder buttons,
      START/SELECT, d-pad; the style setting.
      Owner (2026-12-07): options menu icons had wrong colours (grey A, orange B): sys009/sys042
      use all 256 palette entries, so png2tim2 mapped the new icons to the nearest old colours.
      Fixed in png2tim2: merge the closest existing colours to free up to 32 entries (unedited
      pixels move <= 14 levels); all 36 textures regenerated, icons within ~2 levels of the
      intended picture.
      Owner (2026-12-07): A/B look square-edged. Cause: the icons are 20 px on the 640x448
      picture and the owner plays with [Video] smooth = false (sharp ~4x): every small circle is
      blocky (the PS icons too; the Xbox icons' bright 1 px ring shows it more). Fixed what is
      ours: prompt_paste.py resized with Lanczos, whose ringing left faint pixels (alpha 2-6) at
      the corners of each icon's square; now BOX (area average). Real smoothness needs a higher
      internal resolution (after v1.0; sysicn is sampled with normalized STQ, so a 2x sheet
      would then just work) or smooth = true.
      Icon set option "remove_outline" (prompt_paste.py): the pack's bright outer ring made
      transparent (flood fill from the outside through light pixels, stops at the dark
      outline, never reaches a white letter); without it the steps hardly show
      (logs/prompts/compare_no_ring.png). Owner chose no ring, variant 1 (2026-12-07):
      logs/prompts/xbox/iconset.json has remove_outline; dist/mods rebuilt, checked in game.
      Owner (2026-12-07): Load (red) and Twilight's Rest (black) showed a border around the new
      icons, the Lexicon (sysicn, erase clear) none. The baked-in menu pictures keep the old
      icon's opaque outline ~2 px outside the pasted rectangle, on a faint glow (alpha 4-24).
      New erase mode "outline" (prompt_paste.py erase_outline): the old icon's opaque pixels
      connected to the rectangle (up to 3 px outside) are filled from the glow around them,
      all erasing before any pasting (sys021's two icons touch). Used for sys009, sys021,
      sys027, sys040, sys042; the dmap tutorial/gallery pictures have opaque backgrounds and
      keep "none". Checked in game: Twilight's Rest, Load, Lexicon alike.
      D-pad (owner, 2026-12-07): the sheet has three d-pad cells (plain 0,48; up/down lit
      0,72; left/right lit 24,72), the menu pictures six plain ones (sys009, sys021, sys027,
      sys040, sys042, dmap ev161; icon_scan only matched the plain one). Icons "dpad",
      "dpad_ud", "dpad_lr" from the pack's xboxone_dpad_light set: plain = lighter of light_1
      and light_3 (icon set entry {"lighter": [...]}: each cleaned and cropped first, the
      arrows shift the body), ud = light_6, lr = light_5 (pressed arms darker, as the owner
      asked); remove_outline takes off the white ring and the arrows. Layout "inset" (erase
      the whole cell, paste 2 px smaller). Checked in game: Move, Select (Load), Type, deploy.
      (2026-12-08, owner: every d-pad prompt is now the plain one, see the d-pad list below;
      "dpad_ud" / "dpad_lr" stay in the icon set, unused.)
      Owner (2026-12-07): gallery d-pad and the whole New Game story select ("Character Select",
      Details page) unchanged; L1/R1 wanted (pack's bumper_dark_1 = LB, dark_2 = RB, ring
      removed, the game's red border dropped). Story select icons live in
      /status/chr_cel/csl_bg1.tm2 (512 wide, drawn 640 wide: icons 18x22 in the texture);
      layout "aspect": 1.25 pastes them that much narrower, round on screen. L1/R1 places:
      gathum01-09, ev158-161 (bottom row on black, ev159's arrows with a red box, ev161's
      list), sys004 (R1, red glow: erase outline), sysicn cells 0,26 / 24,26. Opaque
      pictures with a red ring around the old icon: new erase mode "fill" (the rectangle
      inpainted from the pixels around it, all fill rectangles of a texture at once so L1 and
      R1, which touch, are not filled from each other); the gallery's cross/circle moved to it
      too (their red ring is gone as well). 38 textures. Checked in game: story select +
      Details, gallery. The pack's dark bumpers are dark on dark rows, their LB/RB label small.
      Owner chose bumper_light_1/2, as large as the game's own L1/R1 and with bigger letters
      (2026-12-07): icon set entries {"path", "stretch": true, "label": "LB"}: stretched to
      the place's rectangle (sizes now the originals' grey box + its 1 px edge), the pack's
      lettering erased (unlabel: lighter pixels inside the face, the face's box from rows and
      columns at least half face colour) and redrawn after scaling in Verdana Bold, one size
      for LB and RB (the largest both fit). Checked in game: gallery.
      START / SELECT (owner, 2026-12-07): pack's menu_1 / view_1, ring removed. The game's
      pictures are a symbol (flag / small key) over the word; no game text names the buttons
      (searched /system/us/*.db: plain ASCII, no START/SELECT), so the words live only in
      the pictures. Icon set "caption": the symbol replaced by the Xbox button, the word
      redrawn under it as MENU / VIEW (white, dark 1 px outline, unsmoothed, one size for
      both). Places: sysicn START 27,47 / SELECT 73,47 (clear), ev158-161 bottom START,
      ev161 list START, sys042 START (fill). Owner (2026-12-07, deploy screen, recording_7):
      the symbol too small to read and no other prompt has a word, so the words are dropped:
      start/select are plain icons in the whole block, inset 2 (about the A/B size). Checked
      in game: deploy screen ("MENU Formation"). The caption option stays in the tool.
      Owner: the button stood far from "Formation" (the old block is ~40 px wide): layout
      "align": "right" for sysicn START/SELECT puts it at the block's right edge, next to
      the word like the other prompts. Checked in game: deploy screen.
      Setting [Video] button_prompts (owner, 2026-12-07; default on, live; EP_PROMPTS): the prompt
      textures moved to mods/prompts/ (prompt_paste.py writes there), loaded after mods/<path>
      only while it is on; a change shows on the next screen the game loads. Checked: deploy
      screen with 0 / 1 (PlayStation / Xbox prompts).
  - [x] (owner, 2026-12-08) **Every d-pad prompt is the neutral d-pad** (Xbox prompts): the
      owner's decision after the findings below; a per-page d-pad needs a page-aware code
      patch (half a day to a day per shared sheet) for a minor gain, and some of the
      original's d-pads are not right either. prompt_layout.json has no dpad_ud / dpad_lr
      left (the sysicn up/down and left/right cells get the neutral picture too). Kept for
      reference, the earlier list and what was found:
      - (owner, 2026-12-08) **The owner's d-pad list** (their judgement, not the original's):
          neutral: Options, Gallery, Items, Equip, the Uzaporium; up/down: Save, Load, Character
          Select, Twilight's Rest, Lexicon, Traviata House (a sub-menu, not mapped yet); left/right:
          Status, Refugees. By the texture map already right: Options, Gallery, Save/Load,
          Character Select, Status and Lexicon (both are the game's own sysicn cells). Open:
          - Twilight's Rest (up/down) vs Items/Equip (neutral): sys040 sprite 6 (rectangle 9).
            Found with the Diag tools: the bottom prompt row is created once from static data at
            0x00535B00 (three 32-byte entries, sprites 5, 4, 6; the 6 at 0x00535B44) by f_002bd420
            (called from f_002bd110) -> f_00314e10 -> f_00314db8 -> f_0020c800 -> f_001ce810, which
            stores the sprite number at +88 of the sprite node. ONE node (+76 the sys040 table
            object, +80 the rectangle, +84 the rectangle number, +88 the sprite) stays on screen
            for the menu, Items and Equip: its sprite never changes. So a data patch cannot tell
            the pages apart; it needs a patch that knows the page (switch the node's sprite when
            the sub-page changes, or choose at draw time in f_001ce8e8 from a "current sub-page"
            variable, still to find). Drawn every frame by f_001ce8e8 -> f_001ce7e0 -> f_001ccda0
            from a recursive UI tree walk (f_00315078 / f_00313150 / f_003133e8). The sprite
            table: rectangles (x, y, w, h, anchor; big-endian integers) and a list of sprites,
            each a list of (rectangle, 6) pairs ending in ffff; f_001cc588 converts it at load
            (count of rectangles +0, sprites +2, rectangle array +4 of its object).
          - Refugees (left/right) vs the Uzaporium (neutral): sys021 sprite 2 (rectangle 22);
            not traced yet (the rectangle is read only twice, through f_002f6728 / f_002bb460: this
            screen draws differently). The left/right icon is in the working copy's
            prompt_layout.json only (not committed), so the Uzaporium shows it too for now.
      - (owner, 2026-12-08) Refugees d-pad left/right (sys021, in the working copy, not
          committed): the texture map shows sys021's d-pad is also on the Uzaporium menu and Buy.
          The sys040 d-pad (up/down) is shared by the Twilight's Rest menu, Items and Equip; the
          owner wants Items / Equip plain: a second d-pad in sys040 (free 32x32 at 184,176), a new
          .uad entry and a code patch where the Twilight's Rest menu asks for entry 9
          (docs/TEXTURE_MAP.md, "I need a new sprite"). Waiting on the owner (deterministic runs
          first or not).
  - [x] (superseded the same day: all neutral) places where only up/down work showed dpad_ud: Save and Load
      (sys027), Twilight's Rest menus "Move" (sys040, also Items / Equip), Character Select
      (csl_bg1). Options' "Select" (sys009) left plain (not on the owner's list; left/right
      change values there); Lexicon "Type" (sys021) plain. Checked in game (ws_town).
  - [x] (2026-12-12: never shown, docs/STATUS.md) a SELECT prompt in game has not been seen yet; check the View
      icon there when it turns up (sysicn 73,47 is the only SELECT picture found).
- [x] **Saves usable in PCSX2 as they are** (owner, 2026-12-07): saves/mc0 has the layout of a
      PCSX2 "folder" memory card (one subfolder per save). PCSX2 (MemoryCardFolder.cpp) also
      needs _pcsx2_superblock: block 0 of a formatted card, 0x2000 bytes, formatted when byte
      0x16 is 0x6F. iop_mc.c writes it into mc0 when missing (the format fields of a real
      formatted card: "Sony PS2 Memory Card Format 1.2.0.0", 512-byte pages, 2 per cluster, 16
      per block, 8192 clusters, data 41-8135, indirect FAT cluster 8; the rest 0xFF). PCSX2's
      own files (_pcsx2_index, _pcsx2_meta, _pcsx2_deleted_*) are hidden from the game and
      deleted with a save, so a card copied back from PCSX2 works too. PCSX2 filters folder
      cards by serial: SLUS-21779 is in BASLUS-21779. Not yet tried in PCSX2 (owner).
      tools/mcd.py still reads .ps2 image cards (the other direction).
- [ ] (future; owner 2026-12-09: after the beta, list it in the README's planned features)
      **Import saves from PCSX2**: copy the game's saves from a PCSX2 .ps2 card image (tools/mcd.py
      reads them) or folder card into saves/mc0, from the settings menu or the launcher.
      Findings (2026-12-16; not started, the owner may want it later):
      - The save files are the same as PCSX2's, only the container differs: no conversion, and
        no change to our saves. The owner's .ps2 card against dist/saves/mc0: the same 13 files,
        names and sizes; 11 byte-identical, the other two (BASLUS-21779-01 and BASLUS-21779)
        written by the port since.
      - Folder card: copying its BASLUS-21779 folder into saves/mc0 should work today (not tried
        with a real one). .ps2 image (8 MB, all games, ECC): the save must be extracted first;
        tools/mcd.py does it, the port would need the same reader in C.
      - BASLUS-21779 (3732 bytes, no number) looks like an index of all slots (not decoded): so
        replace the whole save folder, never single slots.
      Proposed design:
      - The player puts the .ps2 file into the saves folder and starts the game; only the
        BASLUS-21779 folder is copied out; the .ps2 file is only read. Remember a card already
        answered for, so the question does not come back at every start.
      - No saves yet: import directly. Saves present: ask "Replace your current saves with the
        ones from this card?", default No; nothing changes before the answer.
      - Before replacing, always make a backup of its own, outside the normal rotation
        (save_backups can be 0 and keeps the last 10 by default).
      - Extract to a temporary folder, check it (all files there, sizes right), then swap: a
        damaged or unformatted card (all 0xFF) must leave the saves untouched.
      - Do it at start, before the game reads the card (iop_mc.c init_roots). Test on copies only.
- [ ] (future, after 1.0; owner 2026-12-17; goals.md "Controller prompts that follow remaps")
      **Prompts that follow the bindings.** Today the prompts follow the controller type only: with
      Cross moved from A to X the game still shows A. Each prompt place stands for one PS2 button
      (config/prompt_layout.json: 127 places in 38 textures; cross, circle, triangle, square, L1,
      R1, start, select, dpad; no L2 / R2), and [Controls] says what each is bound to.
      Design (owner's idea, refined): one matching sheet per controller, the style setting picks
      the sheet, and "the picture for <PS2 button>" is looked up from the binding when drawn.
      - Where: in the renderer, not in the game's code. 94 of the 127 places are painted inside
        larger pictures (erase fill / none) and the bottom prompt row comes from static data, so
        there is no game call per icon to replace. The sharp prompts (HIGH_RESOLUTION.md 4.9,
        prompt_hi.c, gs_hw.hlsl prompt_texel) already know every place in a loaded sheet and draw
        another picture there: choose that picture from the binding instead of the style alone.
        Drawn at screen resolution, so upscaling comes with it; nothing baked at setup; a change
        shows at once. A targeted recomp helps find places not mapped yet, not to draw them.
      - Open: 1x and the Software renderer (the same swap, or the setup's pasted pictures as a
        fallback); pictures for LT, RT, LS, RS; the d-pad is one prompt for four bindings (keep the
        d-pad picture unless all four moved); a wide picture in a place made for a round one
        needs a rule per place; check every screen.
      - Keyboard (maybe; few play with one): the same system with key pictures. Owner: Backspace
        is an arrow; PgUp / PgDn (or P + arrow), Ins and ScrLk are the longest labels; rare keys
        such as the modifiers could be refused as bindings. The switch between keyboard and
        controller prompts follows the device used last.
      - Packs looked at: "Mr. Breakfast's Free Prompts"
        (https://github.com/mr-breakfast/mrbreakfasts_free_prompts), CC0 1.0 (checked
        2026-12-17: free for any use, credit not required, trademarks not covered; 461 SVG and
        PNG pictures, keyboard and mouse, Steam Deck included). Owner: not for controllers (one
        generic d-pad for every controller); a candidate for keyboard keys.
- [x] **Memory card screens** (owner asked, 2026-12-07: shorter?). Measured (Load, game time):
      "Checking the memory card" ~1.4 s, "Loading from the memory card" ~1 s for one 40 KB file.
      The card itself answers at once; the time is the game's: the Load menu shows the message
      through f_0020b0f8(ctx, message) and waits until it reports the box done (~56 frames)
      before it issues the next card job (request word 0x004b5fd8: 0x100 check, 0x300 list,
      0x600 ...; card task f_00207fb8, polled every 2 frames, getinfo = 0x0032f678, sync =
      0x0032f558); then the list job does one step per frame (open, read, close, next: 4
      frames per save, 11 files ~0.7 s).
      Done (owner said yes): code patch set fast_memory_card, setting [General] fast_memory_card
      (default on, live; EP_FAST_MC). The wait is the message box f_002f0cd0 (the card menus'
      callback at 0x004cabb8 -> 0x002f0360): a new message starts a 60-frame timer and counts as
      shown only at 0 (messages 28 and 33: under 50); now 10 frames. The card task's three
      callers (0x002095cc, 0x00209fbc, 0x0020a7b4) run it until its job word is 0 (at most 64
      steps); that helps less than hoped, as the menus take every other step of a job (states
      303/305 are written by the menu, one per frame): 3 frames per save instead of 4.
      Checked (shots every 0.2 s): "Checking" ~1.6 s -> ~0.6 s, "Loading" ~1 s -> ~0.2 s, the
      save loads (deploy screen); saving from the deploy menu: overwrite question, "Creating
      save data" ~0.2 s, "Save successful." waits for a button as before, both files written.
      Further: the menus' per-frame steps would need the menu loop itself run several times.
- [x] **Undub disc** (2026-12-06, owner's "Eternal Poison (USA)(Undub v1.1a).iso"): same file
      system, 46 of 50 files identical, including the game's executable: the recompiled code fits.
      Different: DATA/SOUND.DAT/.HED (voices: Japanese recordings under the same VOICE/en names)
      and DATA/MOVIE.DAT/.HED (movie audio). The original's extra 1.6 GB is padding. The reference
      route plays identically on it (2 runs; its own voice clips load). dist reads the extracted
      dist/data (from the original disc): to play the undub there, extract a data folder from it
      (tools/extract_disc.py) or remove data/ and set [General] iso. With several images in
      place_game_iso_here the game takes the first by name (the undub) and now says so in its
      log; tests pin the disc (tools/parallel_runs.py --iso).
- [ ] (future) **Player package and launcher: DECIDED 2026-12-06, option A** (owner: "the most
      legally clear, let's go with that; implement later"). The player's PC builds the game: the
      download has a launcher, the recompiler and a C toolchain, never game code or data. First run:
      pick / verify the ISO (hash), recompile, compile, extract the data; afterwards the launcher
      just starts the game (the "single executable" goal), everything inside its folder (the
      "fully portable" goal). Release zip made by a release script from the repository (nothing
      from the workshop leaks in); published on GitHub Releases with a checksum; the launcher can
      later check there for updates (the auto-updater goal). Rejected: shipping the compiled exe
      (B) or an exe encrypted with a key from the player's ISO (C): both distribute code derived
      from the game. Size idea for later: a recompiler that emits machine code directly would
      drop the C toolchain from the download (large project).
      Owner's decisions 2026-12-07: launcher = a plain Windows dialog (ISO found: just a progress
      bar; not found: ask for the file); extract the data (the ISO can be deleted afterwards,
      faster loads); a 200-300 MB download (bundled compiler) is fine; VU1 programs: find them on
      the disc at setup and compile them in the same build (no slow first battles); button
      prompts: the README links the icon pack, the player supplies it (setup pastes if present).
      **Changed 2026-12-09 (owner):** the icons are shipped (Arks' pack is CC BY 4.0: credit,
      licence link, changes noted): 12 PNGs unchanged in config/prompts/xbox/ with LICENSE.txt;
      the setup pastes them (tools/prompt_paste.py, conversions in parallel: 83 -> 19 s) and makes
      the backgrounds (tools/bezel_bg.py, 4 s), not fatal, then writes game/port_version.txt.
      Pillow: llvm-mingw's Python is a MinGW build and cannot load Pillow's wheels, so the package
      runs the setup with python.org's embeddable Python 3.14.11 + the Pillow 13.0.0 wheel
      unpacked into it (setup/python, 38 MB; llvm-mingw's Python dropped; package 349 MB).
      **Updates** (owner: saves and configs must survive): extract the new zip over the old
      folder; the zip holds no player files. The setup, run again, takes the ELF from game/data
      (SHA-1 checked) when data/disc_index.txt shows a complete copy: no ISO needed (tested: 148 s
      incl. the old 83 s prompts; the exe equal but for the PE timestamp). **Delete setup/
      after a successful setup** (owner agreed): the launcher's job (the setup's Python runs
      from setup/ and cannot delete itself); setup/ present again = an update to build.
      **Launcher done 2026-12-09** (runtime/launcher/launcher.c, CMake target `launcher`,
      GAME_LAUNCHER_EXE "Eternal Poison Recomp.exe" like the game it builds (owner: one executable; CMake puts it in <build>/launcher/), 190 KB, only Windows DLLs; the
      package's top). Plain Win32: built = game/GAME_EXE exists and game/port_version.txt
      equals setup/'s GAME_PORT_VERSION -> delete setup/ if left, start the game (cwd game/,
      arguments passed on). Else the setup in a window (heading, status line, progress bar,
      Cancel with a question): the image = first .iso in place_game_iso_here, else a message
      and a file dialog; none needed when game/data is complete. Setup output -> game/setup.log;
      @error shown in a message box; setup and its children in a job object (closing kills
      them), below-normal priority. Checks: folder writable (not Program Files), free space
      (4 GB first run, 1 GB rebuild), one setup at a time (mutex). Per-monitor DPI manifest,
      visual styles. Tested from a package in build/: first run with the ISO 85 s -> setup/
      deleted -> game to the title; update (beta.2 setup copied over, ISO removed) 71 s, game.ini
      and saves unchanged, version stamp beta.2, game to the title.
      Owner's test 2026-12-09: a wrong image (another game) left in place_game_iso_here made
      every start fail the same way. Now setup.py marks image problems (@error-image) and the
      launcher says why, names the file and offers "Choose another disc image?" (file dialog,
      setup again). After a successful setup the window offers Close Setup / Launch Game
      (owner). Also: [Video] fullscreen on by default; Shader cache shows "(Recommended ON)".
      Tested without clicks (tools/dialog_probe.ps1): wrong image -> No / Yes -> picker;
      real image -> 70 s -> Launch Game -> title; update -> Close Setup -> no game, beta.2.
      Since done (2026-12-09): the licenses folder, the player README (the owner's). Still to do:
      the release script, a clean-PC test.
      Compile time is unavoidable under option A (only the game-derived code; the runtime can
      ship prebuilt as our own library).
      Step 1 done (2026-12-07): the VU1 programs are in the executable's .vutext section
      (17 programs as MPG upload chains); tools/vu1gen.py --elf compiles them all, the runtime
      matches programs instead of whole images (leftovers beyond a program do not matter),
      jump targets found statically (docs/VU1_RECOMPILER.md "Programs from the disc").
      Checked with no saved images: battle route + 3D attack, EP_VU1_CHECK 860,000 runs 0
      differences, nothing interpreted, 60 fps. build_from_iso.sh uses it.
      Step 2 done (2026-12-07): the runtime is a static library (CMake ep_runtime, linked whole
      archive; no generated headers), so the package ships it prebuilt (libep_runtime.a,
      libep_gs.a, libep_imgui.a, 2 MB) and the player's PC compiles only the code made from the
      disc. tools/setup.py: ELF from the image, SHA-1 check, codegen + vu1gen --elf, compile on
      all cores (largest files first), link, data extraction in parallel (resumable); progress
      as "@progress N text", errors "@error text"; the program is written last (its presence =
      setup complete); the work folder is deleted. tools/make_package.py: setup/ (recomp,
      scripts, code_patches.txt, headers, lib/, toolchain/: llvm-mingw trimmed to x86_64 C + lld
      + its Python 3.14 without tests/IDLE/Tk/pip/lldb: 312 MB unpacked, the package 321 MB),
      game/ (librashader.dll/.txt), place_game_iso_here/. Tested from D:\eptest with an empty
      environment (PATH = System32 only): setup 46 s on 12 threads (compile and the 2.6 GB copy
      side by side); the built program ran the battle route with the 3D attack from its own data
      folder, 60 fps, nothing interpreted (first start: shader cache compile stutters once).
      (2026-12-08: FSR 1.0 upscaling needs no code: the slang collection's
      edge-smoothing/fsr preset through librashader; fsr-no-grain.slangp (film grain off) made
      in dist/shaders for the curated list, docs/SHADERS.md; now
      config/shaders/eternal-poison/fsr.slangp.)
      (2026-12-08, owner: **texture map** (docs/TEXTURE_MAP.md): EP_TEXMAP=1 records the file and
      rectangle of every drawn texture at each script shot; tools/texmap.py builds
      config/texture_map.json: sprites per page, pages per sheet area (side effects of a texture
      edit), free room for new sprites, known / new pages per run. ws_town mapped: 15 pages, 357
      sprites, 52 sheets. Found on the way: the town route only went off course with the map on
      (the map slowed the game thread, the game drew fewer frames, timed holds walked further);
      the map's work now runs on a worker thread and all 18 shots equal a run without it.
      Owner's question: make scripted runs independent of host timing: studied,
      docs/DETERMINISTIC_RUNS.md (a virtual clock for test runs, EP_LOCKSTEP; not built yet).
      Later the same day: owner recordings ws_traviata (Traviata House and its sub-menus),
      ws_rest (every Twilight's Rest sub-page, Save) and ws_newgame (title, Character Select)
      added: 17 pages, 413 sprites; every screen with a d-pad prompt is mapped; not yet:
      battle, the gallery, tutorials. ws_newgame hung the game at the shot after the movie:
      the map's upload search, anchored on a dark row's first byte, never finished (fixed:
      anchored on the first differing byte; the worker is in hang reports as "texture map").
      Owner's point: new saves move the load list's default slot and would break replays;
      F9 now copies the saves to recording_N_saves/, the runner uses <script>_saves/
      (docs/INPUT_RECORDING.md). The older ws_* scripts use tests/saves_ws (pass --saves).)
      (2026-12-08, owner: the dialog text fix is no longer a setting (always on; the old
      game.ini line is ignored quietly; EP_DIALOG_FIX=0 still shows the game's order for
      comparisons). New [Video] flicker_filter (default true = the game's look): false skips the
      game's anti-flicker pass (gs.c is_deflicker_pass: full-screen sprite of the frame buffer
      onto itself, a line lower, (Cs-Cd)*As+Cd at alpha 48, colour only), a visibly sharper
      picture (text, frame edges); town and battle routes with it off look right.
      tools/shader_pack.py + config/shader_list.txt (draft list) kept for the release: they copy
      the owner's curated presets out of the slang collection (13 drafts = 14 MB, checked; the
      list was decided 2026-12-09: five presets, 9.9 MB).)
      (2026-12-08, owner: features for 1.0, done: save backups at start ([General] save_backups,
      saves\backups\<date time>, only when changed, newest 10 kept); a crash dump next to game.log
      with the crash message; window title "Eternal Poison Recomp 1.0" (since 2026-12-09 the title is the name only; the version, 1.0.0-beta.1, is on the About page and in game.log) (GAME_PORT_VERSION in
      game_info.h; EP_TITLE_STATS=1 for the old numbers); an About page (version, credits,
      open the screenshots / saves folder); F12 = player screenshot (as shown, no bars or overlay,
      compressed PNG via WIC, screenshots\), Shift+F12 = the old developer dump; [General]
      in_background = pause (default) / mute / run; the mouse pointer hidden over the picture
      (fullscreen always, windowed after 2 s still). Script steps playershot, away/<s>, crash;
      the menu tour also shows the About page and puts cross back afterwards (it had left
      cross = RB in the shared build/Release/game.ini). Not done, owner: separate volumes (the game
      has its own), PlayStation controllers (nothing to test with yet).)
      (2026-12-08: study of real higher-resolution rendering done, docs/UPSCALING_STUDY.md, with
      the EP_GS_STUDY=1 instrument. The game draws into two 640x448 CT32 frame buffers, one
      Z16S buffer and a CT16S shadow mask over the texture area; no copies, read-backs, CLUTs
      from rendered pages or format reinterpretation. Two 1:1 effects: shadow volumes and a
      vertical flicker filter. GPU GS 1 ms per vblank (2.6 ms in the 3D attack). Plan: N x N
      sample planes, plane 0 stays exact; 2x fits, 4x does not; 6-9 working days. Owner: deferred
      until after the 1.0 release; resume from docs/UPSCALING_STUDY.md (open question there:
      start with 2x; the flicker filter setting is done, [Video] flicker_filter).)
      (2026-12-08, owner: widescreen only at the next start (not every screen took a live
      change well; a pad script "toggle" still switches it); the menu label "Xbox button
      prompts"; fast forward is a row in the Controls grid ([Controls] fast_forward = LS,
      key_fast_forward = Tab; replaces the fixed L3/R3 and Tab).)
      (Also 2026-12-07, owner: an FPS counter visible in fullscreen: [Video] show_fps, live,
      off by default; overlay.cpp draws it with ImGui when the menu is closed, HDR path too;
      frames shown per second from gfx.c fps_counter; white / yellow < 58 / red < 45.)
      Icon done (2026-12-07, owner: "looks great", no game-art icon needed later): our own
      gothic "EP" in the style of the game's logo (assets/ep_icon.ico, tools/make_icon.py,
      font Pirata One, OFL); the package carries it as setup/lib/icon.o.
      Open for the package (owner working on the first three): the player README, the shader
      selection, the button prompt list (tools/prompt_paste.py needs Pillow, which the
      toolchain's Python lacks); zip size. (All settled 2026-12-09: see above.)
      Plan: 1. VU1 programs from the disc; 2. setup pipeline from a clean folder with only
      bundled tools (embedded Python, trimmed llvm-mingw); 3. launcher dialog; 4. release
      script; 5. test on a clean folder / clean Windows.
      Earlier notes:
      The game's code
      cannot be shipped (it is derived from the game), so players build it from their own disc.
      Recommendation (2026-12-02): one launcher at the top of the player folder,
      `EternalPoisonPC.exe`: first run = setup (find + verify the ISO, recompile, build, extract
      the data into `game\`), later = settings (controls, video, sound: the settings-interface goal)
      and Play. Layout: `EternalPoisonPC.exe`, `place_game_iso_here\`, `game\` (exe, data, game.ini,
      saves), `tools\` (recompiler + compiler, setup only). The repository stays the development
      setup (`dist` = test build); a release script makes the player package. Decisions needed:
      package size (bundled compiler, a few hundred MB), Python (embedded vs recompiler in C),
      launcher look (plain dialog vs styled).
      The package must include librashader.dll, librashader.txt and the chosen shaders/
      (docs/SHADERS.md: licences).
      Owner's goals added 2026-12-06 (goals.md, "necessary"): **a single executable**, simple on
      first run (setup unless the game is already built in the given folder), and afterwards it
      just runs the game; **fully portable**: nothing in AppData or other folders outside the
      game's own (decides the saves question: portable; today ini, saves, shader cache and
      vu1_images already live next to the exe). Bonus: an **auto updater** (maybe).
- [ ] (future) **A `ps2-recomp-template` repository**, made from this one: clone it, put an ISO
      in `place_game_iso_here/`, open the folder in VS Code and tell the agent "CLAUDE.md guides
      you; the ISO, docs and scripts get you started". Needs, roughly in order:
  - a clean folder structure that separates the game-independent parts (recompiler, runtime,
    GS/VU1/IPU, tools, docs, playbook) from the game-specific ones (definitions file, the game's
    own IOP module HLE, game patches, STATUS);
  - the per-game definitions file and the `EP_` prefix rename (game-independence items above);
  - the agent guide as `CLAUDE.md`, game-neutral (it is already written that way);
  - a "first steps" document: the phase plan from the playbook as a checklist the agent follows
    for a new game (extract, recompile, boot, IOP, graphics, sound, movies, input), and what to
    ask the owner for (PCSX2 captures, savestates, recordings);
  - scripts that work for any ISO (find the ELF from SYSTEM.CNF, checksums recorded, not fixed).
- [ ] Later (owner's goals): upscaling, Vulkan (docs/GPU_RENDERER.md section 12). Done: CRT shaders,
      16:9, brighter subtitles (the dialog fix), the real logo skip (2026-12-07).


## Memory card read at the PC's speed (2026-12-19)

Owner: the slots should be there while Load Game's banner slides in, as Options' rows are; the
way must scale (an idea of 99 save slots), and saves need extra care. Measured (vblanks from
the first card request, 3 runs each, identical): the reading took 38 frames, one card request
per frame (11 save files x open / read / close, the card status, the folder, 2 icon checks);
the slides end at +30, the slots at +41. The game's card task (f_00207fb8) already ran in a loop
(fast_memory_card, 2026-12-07) but each reply came 0.2 ms after its request (sif.c IOP_LATENCY,
handed over at the next hardware update), and the loop is faster than that: each step waited
for the next frame. Now, while the job is a reading one (0x1xx check, 0x3xx list) and no
request that could change the card came (iop_mc.c g_mc_changes: writes, deletes, files opened
to write), the port hands the reply over at once (sif_reply_now + kernel_interrupts_now) and
the task steps on: the list in 2-3 frames (24 requests in one), the slots 5 frames after the
reading starts (were 41). Saving keeps the game's pace. Checked: loading changes no save byte;
saving, two runs each with the fast reading and at the game's pace (EP_CARD_PACE=1): all
untouched files identical, the system file identical, the new save identical within a mode and
19 bytes apart between modes (checksum, the play time one second apart, per-character memory
addresses the game stores, all 96 bytes higher: the game's memory laid out a little apart after
a different number of frames; the starting save holds such addresses too and loads fine); the
fast build's new save loads (Twilight's Rest); the no-card message still shows; recordings and
Jukebox scripts as before. (Recordings 2 and 13 looked like failures, with or without the
change: 2 passes alone, at 8x and at 1x; with 8 runs at once its real-time intro movie took
it past its time cap. 13 is the owner's recording from before Monster info while targeting
(rec13_target_info): triangle now opens STATUS, so the replay goes elsewhere, as intended.)
The setting fast_memory_card is gone (owner): the
reading is always fast, the short message boxes are part of improved_menus.

## Title pages: quick slot slide, Back at one moment (2026-12-19)

Owner: Load's slots appearing at once felt jarring; slide them, faster (a third, then "slightly
faster": a quarter of the game's timing, the cursor's 50-frame wait scaled with it; menu_fade.c
QUICK). Then: why can the Jukebox be left at once and Load only late? Measured with one Circle
per frame (scripts, lockstep, frames after the Cross): Jukebox 10, Gallery 19, Options 34, Load
47 (its cursor's pop-in, f_002f4118, docs/GAME_NAMES.md "When a page takes Back"). Leaving Load
early is safe once its card reading is done (the list state comes only after it). Owner: all at
Options' moment. menu_page_opened (the title's page fade, the Jukebox's choice) starts the
count; the pad driver reports no buttons before frame 34 (a button held over it stays released
until let go); Load's busy answer is cleared from then. Load reads the pad block itself, a frame
sooner than the others, so its mask lasts one frame more. Result: 34 on all four (13 frames
around it, each page); improved menuing off: the game's own moments. Checked: Back on frame 34
on Load, Load again, a save loaded and saved to a new slot; the no-card message; recordings
and Jukebox scripts as before (2 alone, 13 the known divergence).

## The Gallery in the OPTIONS look (2026-12-19)

Owner: the Gallery should look like the other pages, with the animations and the corners; then
"keep it consistent": everything as the Jukebox (the OPTIONS look), on the Gallery's stone. The
Gallery's pages are whole pictures (header, thumbnails, prompts painted in; GALLERY exists only
there), so the port draws over them (overlay.cpp draw_gallery): the stone (sbg000) again over the
painted header, black under the prompts as OPTIONS has it, the banner and corners shared with
the Jukebox, GALLERY made as JUKEBOX is (tools/jukebox_header_word.py --word GALLERY --name galh),
the prompt bar with L1 R1 Turn Page from sysicn. A still mock-up first (EP_GALLERY_MOCK, gone
now); the owner's eye found an edge left of the word, on the Jukebox too: the small shadow piece
drawn over the banner (SOUNDTRACK.md "Header fix"). When: the Gallery object's update is hooked
(0x002cd6b0, gallery.c gallery_tick; states in GAME_NAMES.md "The Gallery"). The frame shows
from the opening's step 3 (the first page on screen: at step 6 the frame came 3 frames late and
the painted header showed; at step 0 the stone stood on black), slides in as OPTIONS does with
the page fading in under it, and is hidden while a picture is up. The game's fades to and from a
picture: measured the page's brightness on the game's own shots every 2 frames against the
fade's value per update: the page is black from alpha 0.5 (2 x alpha), and the picture on
screen is the state of two updates before the newest. The frame is tinted by that (an opacity
let the darkened stone show through: too bright part-way), and follows the update of the
picture on screen (gfx.c gfx_shown_vblank, a history of 64 updates, EP_GALLERY_SYNC = -3);
the prompt words' glyphs carry their colours, so they fade by opacity. Checked: page against
header and prompt bar through both fades (0.46-0.47 / 0.47 / 0.48); every frame of the opening
and leaving at 1x; improved menuing off: the game's own Gallery; the Jukebox's shots identical;
recordings and Jukebox scripts as before. Test scripts: build/menu_test/gallery_frames.txt,
gallery_edges.txt, gallery_sync.txt (not in the repository).

Leaving, fixed the same day (owner: "odd warping" around GALLERY and the prompts when backing
out): the leave is state 9000, steps 0-5; the game draws its page to step 4, then black, then the
title. The frame stopped at 9000's first update, so the game's own painted header and prompt bar
showed for 4 frames. Now it stays to step 4, and nothing is drawn once the shown vblank is past
the Gallery's last update (before, the last answer was held, which put the frame over the title
for a frame). Checked frame by frame at 1x in 6 runs: framed page, one black frame, the title.
Page turns too (owner: the original header and footer showed under the frame): L1 / R1 is state
200 (a cross-fade of the two page pictures, about 40 frames), which the frame did not count as
the page; it does now, and its stone and black hide the painted header and prompt bar throughout
(checked frame by frame at 1x). Test script: build/menu_test/gallery_turn.txt.

OPTIONS redrawn (owner: the new JUKEBOX and GALLERY headers looked better than the game's
OPTIONS, improved menuing only). The game's word is a sprite in /status/sys010.tm2 (8-bit, one
256-colour palette for the whole sheet) with grey smoke blotches at its ends and a glow that
stops at the sprite's edge. As the game loads the sheet (jukebox_title_file, before EE memory),
jukebox.c options_word_file learns the style from that same OPTIONS, draws it again with the
letter map the word tool already writes for it (jbh_opt: the game's letter positions) and the
same glow fade, and writes it over 0,192 248 x 40, each texel the palette's nearest colour
(premultiplied): 6 ms per load, no visible banding. The game draws its own screen as before.
Off: the file untouched; the Jukebox still learns from the original (it reads sys010 itself),
its shots identical.

The Load / save header (owner: "do the same to the save and load pages", then "draw the header
the port's way, like the Gallery"). The OPTIONS route did not fit: the screen's word is not a
sprite of its own but a 128 x 80 slice of banner with LOAD or SAVE painted on (sys026 sprites 2
and 3, drawn at the banner's centre with nothing under it: a test with the slices cleared
showed a hole), and in the OPTIONS lettering LOAD is 132 px of ink before its glow. So the port
draws the whole header, as for the Gallery: gallery.c follows the screen (its update f_002f0a20
each frame from opening to close; the banner's slides from 0x002f2624 in, 0x002f25c0 out, via
menu_fade.c's slide hook) with the same per-vblank history (the code shared, Track); overlay.cpp
draw_card_header draws the OPTIONS banner, corners and the word (load_header_word.h,
save_header_word.h from tools/jukebox_header_word.py). The game's banner, word slices and
corner ornaments (sys025 sprites 4-7) are made clear as the sheets load (jukebox.c clear_rects);
in all 14 recordings the two sheets are loaded only at a Load / save visit. LOAD or SAVE as the
game's banner maker f_002f2428 picks it (0x002f2448: the object at 0x55652c with +24 clear:
LOAD). The slide: the game's banner and the port's measured per frame against the settled
banner, the same curve (96 px, a quarter sine over 15 frames) within a frame. Checked: the
title's Load (LOAD), the camp's Save (SAVE) through a save; improved menuing off: the game's
header; the Gallery's edges and page turns, the Jukebox (identical), the recordings to their
ends. Test scripts: build/menu_test/card_load.txt, card_save.txt (rec4 saves), card_edges.txt.

Start chooses on the title's menu (2026-12-19; owner's goal "pressing Start selects on the main
menu"). The menu tests the new presses against the confirm entry of the button table
(0x004df5c8, Cross), read at 0x00264e80 (the menu, state 200) and 0x00265060 (the menu after
the prologue, 300; same code, not reached with the test saves); both now add Start, in the
title_cross patch set, which widescreen.c switches with improved menuing, live (Cross at Press
Start was already there; the patch file's "always on" note was stale). Start at Press Start does
not choose too: the menu holds its cursor 40 frames after it shows. Checked: improved menuing
on, Start on Options opens it; off, Start does nothing on the menu and Cross nothing at Press
Start; rec0, rec1, rec4 with improved menuing to their ends (build/menu_test/start_menu_on.txt,
start_menu_off.txt, cross_off.txt).

The memory card's reading and writing boxes hidden (2026-12-19; owner's goal "hide all reading
memory card messages"). Each message of the card menu logged once with its table entry (the
Japanese texts, decoded as Shift-JIS) along the title's load and the camp's save, improved
menuing on and off: besides 2 (checking, already hidden) the boxes that stand while the card
is used are 36 "Loading from the memory card" (about a second with improved menuing off, 10
frames on) and 30 "Creating save data" (the same); both now reported shown without the box, as
2 (menu_fade.c menu_card_message_skip). Kept: the prompts (33, 28), questions, errors, and 32
"Save successful." (it stays until a button, owner). The start-up check also showed "Checking
the memory card (PS2) in MEMORY CARD slot 1" for a few frames (owner: "right as the game is
starting"; a first boot test with a shot every 0.5 s missed it, one every 0.1 s caught it). That
check, f_0020a788, has its own path: the message number at its object's +36 (read at 0x0020a828
and, on the first frame, in the delay slot at 0x0020aa68: the second found with EP_WATCH_READS
after patching only the first left the text), and a box made and shown by a callback
(0x002f0648) whether or not there is text: holding the text back left an empty box opening and
closing. Now with improved menuing the box is not made until an error is to be shown; an error
comes as a question (Yes / No through 0x002f07e8, which needs the box: made just before it, patch
at 0x0020acf8) or as another message number (its text a frame later). Checked at normal speed,
a shot per frame: a normal boot black until the title (which comes about 0.5 s sooner); no card
(EP_TEST_MC_NOCARD=0) and a damaged system file (bytes flipped in a copy): the question shows as
before, without the checking box, and Yes reaches the title; improved menuing off unchanged.
Checked
frame by frame at normal speed (build/menu_test/load_frames.txt, save_frames.txt and their
_off copies, rec4 saves): no box, no empty frame; the new save listed after it; the recordings
to their ends.

One prompt bar (2026-12-19; owner: "the prompts without any red outline around the buttons",
two text styles tried, the red-brown edge of the game's bar and the plain white of the New Game
screen's, then "go with the plain style"). With improved menuing the Options, Load / save,
Gallery and Jukebox screens show the port's bar: overlay.cpp look_prompt_bar, the buttons
sysicn's (no red ring) in the prompt style in use, each made from its large picture
(sharp.bin) at 1.1x its place, 22 px as the game's bar has them, and N times that at larger
pictures (bar_icons, prompt_hi_picture_size); first they were the sheet's 20 px buttons
stretched 1.1x, which doubled a row and a column: a bump at the top of the ring (owner: "a bit
of a bump at the top"). sys009's own 22 px buttons were tried and dropped: they are pasted over
the bar's dark band, which came along as a square. The Original style has no large pictures:
first sysicn texel for texel (20 px), where its ring's flat top row (6 texels, then 10) read as
a bump too (owner); now the bar's buttons are made from the sheet's texels resampled bicubic to
the same 1.1x (k_bar_rects, a texel of margin: the d-pad's ink is 22 px), chosen offline against
bilinear, Lanczos and nearest. The words
in the game's font, white with its own dark edge (k_font_prompt_plain). The game's bars are made
clear as their sheets load (jukebox.c: sys027 sprites 0 and 2 for Load / save, sys009 sprites 8
and 9 for Options; sys009 is loaded by the Options screen only, the port's menus read their own
copy). Options is followed like the Load / save screen: its update f_0028a998 (patched at its
first instruction) each frame with its object (+4 state, +8 step), the bar's slide in from the
call at 0x0028c288 (mode 2; which of the screen's four slides was the bar: each made instant in
turn, an env switch on menu_fade.c's hook, shots mid-opening). Measured per frame against the
game's own bar (a run with both drawn, and one with only the game's: the OK icon's top row per
shot): the same curve, the port's a frame late and a pixel high at first (fixed: the start one
vblank earlier, Options' bar at 405), and the page gone from the close's step 5. Title and camp
Options alike (camp: the same frames, open and close). Improved menuing off: the game's bar.
The 15 recordings ran to their ends as recorded; rec10 with improved menuing forced on stalls
at the title's Load flow, the same with the committed build (the recording expects the game's
flow). Test scripts: build/menu_test/opt_open30.txt, opt_close.txt, camp_opt.txt (rec4 saves).

The settings menu (F1) like the game's pages (2026-12-19; owner: "prompts, header titles and the
animations"). Each page's name (CONTROLS, VIDEO, AUDIO, GENERAL, ABOUT) in the OPTIONS lettering:
letter maps from tools/jukebox_header_word.py (runtime/src/f1_*_header_word.h), coloured from
the game's OPTIONS sprite like LOAD and SAVE (jukebox.c f1_header_word_rgba, menu_art.c
menu_art_f1); the Shader page keeps its side panel. The prompt bar is the port's
(look_prompt_bar: OK, Back, Select, LB RB Page) in place of sys009's red-edged one. Opening and
closing as the Options screen's: the banner comes down, the bottom border and the bar rise, the
corners follow 10 frames later, over 15 frames (look_menu_frame with look_frame_top /
look_frame_bottom); the page (background and rows) fades in over the game picture. Closing runs
the same backwards with input ignored, then the menu closes for real (overlay_set_open; the
first start's question and the plain look close at once). Three things on the way: ImGui's clock
stands while the menu is closed (its first frame jumped to the end: no opening), the game's
clock (host_seconds) stands while it is open (nothing moved), so the animation has its own
real-time clock; and style alpha missed the rows, which draw much of themselves in their own
colours, so the fade scales every vertex's alpha after ImGui::Render, the frame's vertices left
out. Checked with shots: the tour (build/menu_test/f1_tour.txt), every frame of an opening and a
closing (EP_TOUR_ANIM=1, improved menuing on and off: the look does not depend on it), the first
start's question (EP_FIRST_START=no, a placeholder shader file in build/Release for one run).

The Nintendo prompts' d-pad (2026-12-19; owner: the Nintendo style will mostly mean a Switch Pro
controller, while the pack's d-pad is the Joy-Con's four separate buttons). The d-pad is now the
Xbox set's one-piece cross: an icon in a set may name its own "sheet" (another set's, here
xbox.bin; prompt_paste.py load_icons, prompt_sheet.py skips it when building, make_package.py
ships every sheet a set names). The old set is kept as config/prompts/nintendo_joycon.json (not
used by the setup, not shipped). Checked: sysicn old against new (only the d-pad differs), the
F1 bar at 1x and 4x and the title's Options with EP_PROMPTS=nintendo; dist's mods/prompts_nintendo
made again (the setup does the same for players).

## Title copyright lines drawn smooth (2026-12-09)

Owner: the copyright lines at the bottom of the title screen had stray pixels beside some
letters. The texture (/dmap/title/title_1.tm2) is clean; the game draws its 513x64 strip
600x64 (17% wider) with nearest sampling (TEX1 0x00000fce00000000: no filtering, so a PS2
shows the same, hidden by a TV's blur), doubling every sixth or seventh texel column. gs.c
is_title_copyright matches that one sprite by its exact shape and draws it bilinear; GPU and
software renderers give identical pixels. A general "smooth every stretched sprite" was
turned down (other UI could blur or bleed).

## Logo skip (2026-12-07)

The logos (atlus/bnglogo/fplogo.tm2) cannot be skipped with buttons. [General] skip_logos skips
them in the game's own logo scene (runtime/src/logo_skip.c, addresses in its header): the scene's
state machine (f_00311760; per logo 100 start, 101 fade in, 102 hold, 103 fade out, then
9000-9002 free the textures and the title loads) is moved, when the first logo starts fading in,
to "third logo, hold ends next frame". The game then starts the title music, fades and ends the
scene itself. The third logo's sprite entry gets a null texture pointer (+16), which the sprite
draw skips: without that Flight Plan showed for a frame and through the fade (the hold draws no
fade; the closing fade starts clear). Title (and "title reached") ~0.02 s after the skip, 3.8 s
after start (all logos: 16 s). Checked with the hold stretched to 90 frames: black throughout.
`EP_SKIP_LOGOS=0/1` overrides the setting. "title reached" (main.c title_reached, called by
the first BGM stream in iop_ezmidi.c) is logged on every run; test scripts anchor on it or on
file loads such as `title_002.upm"`.
History: until 2026-12-07 the logos were "skipped" by running the game clock at 32x behind a
black screen until the title music (the fast boot; misbehaved with vsync on). Removed; scripts
in older notes that say `EP_SKIP_LOGOS=8` were timed with it (all scripts in tests/scripts
anchor on events and still work).

## Movies (IPU): working (2026-11-30)

New Game plays the opening movie (s04) with sound, then Character Select and the next movie.
The IPU is emulated (runtime/src/ipu.c, docs/IPU.md); the movie player also needed EZMIDI 0x205
fixed (1 = stream playing, was inverted) and 0x209 (stream ready). EZMIDI stream commands are now
modelled from the driver: 0x201 starts a stream in slot +284, 0x202 stops it (the "2 KB filler
clips" / snorting were 0x202 stops read as clips), 0x208 play/pause, slot volume persists.

## Music loops (2026-12-01)

Stream files are sections (intro, loop body) each padded to the 0x4000 interleave with all-zero
ADPCM blocks (header byte 0, no data). audio.c finds them at stream start (last block of each
chunk), skips the padding and loops to the start of the last section: seamless, intro once.
Before: whole file looped, with ~280 ms of padding audible at each section end.
User-confirmed seamless (2026-12-01).

One-shot streams (2026-12-01): jingles (bgm090, level up / victory) are streams too. Music marks
every ADPCM block "repeat" (flag 2); a jingle ends with flag 1 ("end", no repeat) and a flag-7
stop block. stream_sections looks for flag 1 in the last two chunks; such a stream stops there
(and 0x205 then reports it done). Before: the chime looped over the battle music.

## "Failed to save" message, but the save worked (fixed 2026-12-01)

libmc writes with an unaligned head: up to 16 bytes travel in the request (+32), then `size`
bytes from the EE buffer. The total is head + size and the game compares the returned count with
it. iop_mc.c treated `size` as including the head: the system file (8 + 0xe8c = 3732 bytes) got
3724 bytes written and returned, so the game showed the error; the file looked right only because
it is opened without truncation and kept its old last 8 bytes. Reproduced and verified with a
script ("Save successful."): load the newest save (it is preselected in the list), X at the door
opens the menu, SAVE is the 7th entry; saving over an existing slot asks to overwrite with "No"
preselected (Right, then X).

## Window scaling (2026-12-01)

[Video] scale = 1x | 2x | 4x | 8x | stretch (default). Integer modes show the 640x448 picture at
that multiple, centred, square pixels (so ~7% wider than a TV's 4:3; the largest multiple that
fits when the window is smaller). stretch fills the window at 4:3 with black bars. d3d.c sets a
centred viewport (d3d_present_srv now gets the picture size). (2026-12-08, owner: only three
modes now, the ones that matter for shaders: stretch, stretch_aspect, integer; old values
count as integer.) Replaces the short-lived
`aspect` option. User saw tearing with the 4:3 stretch, mostly walking in the checkpoint area:
it was real tearing (a line in motion, not always): Present(0, ALLOW_TEARING). The user's G-Sync
(was off) hides it. Fix: [Video] vsync = true (default): Present(0, DO_NOT_WAIT) without
ALLOW_TEARING. Windows then changes the picture only at a refresh; DO_NOT_WAIT matters: without
it Present blocks when the queue is full, and with the window hidden behind others the game
crawled (300 vblanks in 20 s). With it a frame is dropped instead; the emulation never waits for
the monitor (user's monitor: 120 Hz, each frame shown twice).
Later: 16:9 without stretching (goals.md), and CRT shaders must decide whether they get the
picture or the whole window.

## Playtest notes (2026-12-01)

- Battle animations ON now work (3D attack view), but performance is poor: profile next.
- Fast forward does not feel fully smooth in battle (every other frame of 120 shown; revisit,
  maybe pacing of the shown frames).
- Fast forward seemed to switch itself off at the end of a 3D animation. Only Tab toggles it
  (logged as "fast forward on/off"); check the log if it happens again.

## Fast forward (2026-12-01)

Tab toggles it ([General] fast_forward_speed, default 1.5 since 2026-12-08, was 2). The game clock runs N x (as the fast
boot does: vsync, timers, alarms and IOP latency all follow it), the window shows ~60 of the N x 60
frames, audio streams and voices stay real time (the mixer pulls them). Measured: 120 vblanks/s, every frame
drawn, in the first battle. EP_FAST_FORWARD=1 starts with it on (test scripts).

## Crash after the first battle's closing dialogue (fixed 2026-12-01)

`call to 0x00304f48: no recompiled function` from a task thread (entry 0x21afd0, calls a function
pointer). The target is a thunk: `addiu sp,-16; sd ra; ld ra; j 0x304e88; addiu sp,16`. Its
address is built in code (lui+addiu) and passed the terminator check, but the "crossing" filter
dropped it: its own `j` back to 0x304e88 (an earlier function's start) looked like control flow
crossing the seed. program.py now treats a `j` to an instruction opening a stack frame as a tail
call. 43 more functions found (14,533 -> 14,576), the same pattern; 0x2f21d0 (found earlier at
run time) was one of them. Note: the runtime appends missed addresses to config/extra_functions.txt
relative to the working directory, so a run from dist/ cannot record them (the message says so).

## Battle freeze (2026-11-30; not seen since 2026-12-01, closed)

- User: battle (after loading the save) froze after dealing lethal damage to an enemy (not the
  first). Log: no more GIF DMAs from game ~497 s, after voice v_94 (2 KB filler clips) and loads of
  /status/sys041/044 (popup icons); no unmodelled command logged. Needs the thread dump that F12
  now writes into game.log. User retest 2026-12-01: whole first battle, several kills, no freeze
  (likely fixed by the 0x205/0x202 changes).

Automated test scripts with event anchors: docs/TEST_SCRIPTS.md.

## Open gameplay bugs (user playtest 2026-11-30)

1. **Fixed (user confirmed): no attack/skill range, enemies idle, auto-turn right after moving.** The range gatherer
   (0x10f7c0, shared by the player cursor and the AI at 0x118f00) filters cells by height
   around the unit's own cell; that height comes from a max search (0x113ec0) seeded with
   0xFFFFFFFF, which is -3.4e38 on the PS2 FPU but NaN on x86, so no cell was ever found, the
   unit's height read 0 and every neighbour (height 240) failed the +-180 filter. FPU/VU
   operands with exponent 255 now read as +-FLT_MAX (`fpu_in`). The same fix cured the
   character turning right on its own after a move.
1b. **Battle 3D attack view (Options toggle) -> white screen, hangs.** With the toggle off,
   attacks work (user confirmed enemies attack now). (Its F12 dumps, logs/battle_3d_view/, were
   deleted 2026-12-07: fixed since.) Deferred by the user; likely new data loads,
   VU1 images or IPU. The user wants this view to load faster than on the PS2.
2. Fixed (user confirmed): no sound on START at "Press START". The EE maps its SE numbers
   to (bank, id) through a table it builds from the start of each .th (the 1 KB SEINTBL), which
   EZMIDI copies to the EE address in the load request (+296, size +300; EE 0x602028) before
   the completion callback (0x190488). We never copied it, so the map kept its defaults and SE 0
   (START) became "bank 1 id 127". The map now matches PCSX2 byte for byte.
   SE command list (0x401): 10-word entries from word 0 until command 0, then word 0 cleared;
   1 = SE on {1, slot, bank, id, velocity, ...}, 2 = stop slot, 3 = volume/pan, 4 = all off.
   `EP_DUMP_BANKS=1` writes the loaded .th/.bd (game data, keep out of the repo).
3. Voices: 22.05 kHz and 32 kHz sounded too deep; now 44.1 kHz (confirm by ear).
4. Fixed: snorting after dialogue (2 KB filler voice entries), SE repeats, voice status (0x205).

## Flicker / frame pacing

Cause found: the game draws a frame's scene only if the previous frame's GS FINISH interrupt
set flag `gp-21756` (handler `0x1b3560`; `f_001b3500` clears it right after the DMA kick;
the check is right after `sceGsSyncV`). Whenever the EE thread is late (it used to wait for the
GS at every present and every upload) the next frame is drawn empty (clears only) = black
flicker. Fixed so far: present captures the display asynchronously in GS queue order
(`gs_display_request`), uploads/CLUT loads/hazards are queue jobs, bulk IMAGE path, 1 ms
timer resolution for idle waits. Logos: 0 black frames, 60 fps.
Profiling the EE (`EP_PROF=1` + `EP_EXIT_AFTER=s`, then `tools/profres.py
"build/Release/Eternal Poison Recomp.exe" eeprof.txt`) showed VU1 is cheap (~2%); the GS workers are the
bottleneck (title ~15 ms/frame, battle ~17-22 ms with 8 workers). Frame skipping now drops
primitives for a vblank interval when the GS is a frame behind (`EP_NO_FRAMESKIP=1` disables);
the window never shows a half-drawn frame. Result: 60 fps, no black frames on the title, ~20%
of title primitives skipped. (Since done: the GPU renderer, default from 2026-11-30.) One unexplained slow stretch: 300 vsyncs took 8.7 s around
30-38 s after boot in one run.
Measure with `EP_COUNT_BLACK=1` (perf line "presented N frames, M black"; note mostly-black
screens such as the copyright count as black), `EP_TIMELINE=from,to` (vblank / FINISH /
GS handler times), `EP_DISPLAY_LOG` (perturbs timing: it drains the GS every vsync).

## Future goals

The user keeps `goals.md` (ISO picker, button remap and prompt styles, save location,
GPU renderer, skip logos, 16:9, fast forward, Discord, Linux). Priority is still running
correctly; when touching related code, keep these in mind (e.g. settings in game.ini).

## How the title bugs were found (method worth reusing)

- `EP_GS_DEBUG_FRAME=N` lists primitives (with vertices); VU1 output with all XY at the
  XYOFFSET and Q = FLT_MAX meant a zero transform matrix.
- `EP_VU1_DUMP=1` + `tools/vudis.py` disassembled the VU1 program; `EP_VU1_TRACE=1` showed the
  matrix rows it loaded; the VIF trace (on during debug frames) showed the EE sent zeros.
- `EP_DUMP_RAM=4` vs the user's SS2 savestate `eeMemory.bin` at the camera matrices pinned it to
  the look-at function; reading its VU0 macro code found vf0 and OPMSUB.
- lldb hardware watchpoints on guest RAM: `watchpoint set expression -w write -s 4 --
  (*(char **)&g_ram) + 0xADDR` (break on `kernel_run_main` first) name the recompiled function
  that writes a guest address; `-w read` finds readers (that is how the pad bug was found).

## Low-end performance and the hardware renderer direction (2026-12-10)

- **Low-end performance (owner, 2026-12-10): 7 fps on the title screen** on a laptop with a
  Ryzen 7 5700U (8 cores, Radeon Vega 8 integrated graphics). The title is 2D, so the VU1 work
  is small: suspect the GPU GS (bit-exact D3D11 compute) on the integrated GPU, or its
  read-backs ("display read" waits in the perf lines). First: the laptop's game.log (adapter
  name, perf lines every 300 vsyncs) and a run with [Video] renderer = software (CPU, 8 cores):
  if that is much faster, the GPU GS is the limit there. Then a min-spec target and a test.
  **Measured (laptop logs, 2026-12-10):** software GS ~20 fps (8 workers saturated, 40% of
  frames skipped); GPU GS 88-240 ms of GPU time per vblank (EP_GS_STUDY), against 0.3-1.2 ms
  on the RTX 5070 Ti: ~10x worse than the hardware gap. **Cause:** the `static const` column
  tables col8/col4 in gs_gpu.hlsl; compiled without optimization they became indexable temps
  (`dcl_indexableTemp x0[256], x1[512]`, 128 temps), so every thread of every kernel wrote 768
  entries to scratch memory before drawing. **Fixed:** the tables are a structured buffer
  (t5, `coltab`) filled from gs_mem.c; cs_draw now 19 temps, no scratch; RTX title 0.45 ms
  (was 0.5-1.2); gsreplay GS_GPU=2 on the 5 dumps: same 0-86 pixel differences as before.
  dist updated. **Waiting:** the owner's laptop test of the new exe.
  EP_GS_GPU_CHECK=1 hangs at vblank ~44 (watchdog HOST_HUNG), also with the released exe:
  an older problem, not looked into.
- **Laptop battle, o3 shader test (2026-12-10):** cs_draw compiled with fxc o3 (9k vs 30k
  instruction slots, ~15% faster on the RTX, same gsreplay output) gave **no measurable gain on
  the Vega 8**: field 10-11 ms GS busy (as before), battle 13-20 ms, up to 56 ms with effects
  (present waits 10-47 ms: GPU-bound). The AMD driver re-optimizes the DXBC itself, so it is not
  worth an 86 s build-time compile. Not shipped.
- **Next direction (owner: "take note", 2026-12-10): a hardware GS renderer** (real draw calls:
  rasterizer, ROP blending, depth) specific to this game's GS usage, with the compute GS kept as
  reference and fallback and gsreplay comparing the two. **Design: docs/HARDWARE_RENDERER.md**
  (proposed, awaiting the owner's review; no code yet). Patterns to cover (gsstudy tables):
  targets 00000 / 01400 C32 + Z16S 02800, 03200 C16S (64x448 strips drawn then read 1:1, and
  shadow triangles with fixed-alpha blending), the full-screen feedback afterimage, ~39k uploads
  per minute over rendered pages in 03200+ (textures reuse the scratch area: uploads must
  invalidate the rendered copy), C16 movie frames; none of format reinterpretation, copies,
  CLUT from render targets, read-backs. Targeted decomp is not the route to this (it changes the
  CPU side, not the GS stream) but can say what an effect is for. Step 2 of the compute plan
  (per-tile triangle rejection) is optional now.
  **Coverage check (2026-12-10):** EP_GS_STUDY on ws_town, ws_battle, ws_newgame (opening movie,
  character select), ws_rest, ws_traviata, route2_battle (~73 M draws): exactly the same patterns,
  nothing new. Only triangles and sprites; textures T8 / T4 (palettes), C32, C16 (movies), C16S
  (the strips); a handful of blend modes (0101 normal, 0201 add, 2011, 2001, 0000; C16S with
  fix 128 add 0221 / subtract 2021); alpha tests GEQUAL 1 and NOTEQUAL 0; frame masks
  ff000000 (keep alpha), ffffffff (depth only), none. The C16S pass looks like **shadow
  volumes**: 64x448 strips clear it, triangles add / subtract into it, then the screen reads it
  1:1 with NOTEQUAL 0 to darken: on PC hardware that is the stencil buffer.
- **Performance plan (owner: "take note", 2026-12-10)**, after measuring the low end:
  measure on limited cores (affinity 1-2) with the frame profiler; integrated GPUs (the laptop
  above); then 2a split graphics thread, 3a reuse VU1 results (battle map), GPU GS batching for
  weak GPUs, 2b VU1 in parallel, 4 VU1 on the GPU (see "Performance plan" below).

## "GPU (fast)" brought to the exact renderer's picture (2026-12-11)

The owner asked for proof that the hardware renderer is correct before more features. Four
steps, each measured with tools/gs_compare.py against the exact renderer: exact triangle
values from the shared integer set-up, an edge check (`GS_HW_BBOX`), long dumps with a drift
figure, truncating blends and a CPU-side shadow of texture alpha. The regression set went
from ~18,300 pixels > 2 levels and 188 > 16 to 187 and 0. The work fixed two real faults: the
Victory screen's too-bright fade (blend rounding) and the 3D attack's too-faint damage splash
(texture alpha above 128, wrong since step 3). The owner's laptop holds 60 fps on fast
throughout. Method, numbers and lessons: docs/HARDWARE_RENDERER.md section 13.

## Silent 3D attack hit and battle voice lines (fixed 2026-12-11)

The owner heard no hit sound when the wolf's skill (3D attack view) struck, in the prologue
battle; PCSX2 plays one. Found by replaying the owner's recording with `EP_TRACE_SE=1` and
`EP_DUMP_SEBLK=1`: the game played SE bank 3 program 0, and the trace said "not found". The
attack's bank (/sound/ETC/mg08to10.bd/.th) had been loaded, but filed as "bank 260": the bank
index was taken as (request number - 1) / 2, which only matched the two banks loaded at start
(requests 1-4 -> banks 0 and 1). The bank number is the top half of request word +292. Banks
now go up to 16 (the SE message is 0xA0 | bank), and replacing a bank stops any of its sounds
still playing (their samples are freed).

The same trace showed EZMIDI command 0x600 "not modelled", 5 times in the recording: the
characters' battle voice lines, played from the kvN/*.ags data the game keeps in EE memory
(+4 address, +8 size of mono ADPCM, +12 rate 22050, +16 volume per side, 0x100 = full; +0 not
known). Now decoded and played like a sound effect. Owner: "Sounds correct now."

## Crash at the end of the game of skill: C++ exceptions (fixed 2026-12-11)

The owner's recording_7 (pub, barista, game of skill) crashed at the end of the mini game.
The replay died with "syscall 0x56 not implemented" inside the SDK's `InitTLB`. That syscall
(`SetTLBEntry`) was a red herring: making it a no-op only changed the end to `Exit(6)`. A
scan of the guest stack for code addresses, then a Diag run with `EP_BREAK` on `__cxa_throw`
and `_Unwind_RaiseException`, showed the real chain: the script code (0x24aaa0, loader
thread) throws an exception carrying a line of dialogue and catches it in the same
function. The recompiled unwinder found the handler, but its `__builtin_eh_return` became
a plain C return into `__cxa_throw`, then `std::terminate`, `abort`, and `Exit`, which
rebuilds the TLB first. The game's own tables (read with what became recomp/ehtables.py)
confirmed the landing pad at 0x24ae54 for that call site.

Fix: landing pads as entry points, a resume record in each function with landing pads, and
a jump back to it from the unwinder's exits (docs/CPP_EXCEPTIONS.md). The first version
crashed silently after the jump: clang kept the `Cpu` pointer in rbx across
`__builtin_setjmp`, and `__builtin_longjmp` does not restore it (found with lldb on the
replay). The resumed path now takes the `Cpu` from a global. 120 of the functions with
landing pads were not function starts for the recompiler; `.eh_frame` FDE starts are now
seeds (+180 functions in all).

## Test runs steered by the owner's controller (fixed 2026-12-11)

Lockstep runs stalled at different steps only while the owner played. Runs under full CPU
load and with the GPU busy were identical, so the clock was fine. Scripted runs ignored the
keyboard but still read controller 0 through XInput, which reads the controller whatever
window has the focus: the owner's presses reached every test game. Scripted runs now ignore
the controller (iop_pad.c).

## The smaller gaps: speckles, reverb, SoftReset (2026-12-11)

- **Speckles in the threaded software renderer.** Found by replaying dumps on the
  workers and on one thread and comparing GS memory, then bisecting with several repeats per
  point (a race does not show every time). The first differing primitive followed a 4-bit
  (PSMT4) texture upload; the differing bytes were in that texture. 4-bit texels are written
  as half a byte, a byte's two texels can come from different rows, and upload rows were
  dealt to the workers one by one. Rows now go out in 16-row groups.
- **Reverb.** Checked every script and recording: the game only turns reverb off.
- **SoftReset** (L1 + R1 + Select + Start): the game calls LoadExecPS2 on its own program
  with "40" and "R"; this stopped the port. A restart as a new process was built, then
  removed at the owner's word: a reset combo is easy to hit by accident, and the settings
  menu already had "Restart game" (missed: the port's own features were not listed
  anywhere; now docs/PORT_FEATURES.md). The combo is switched off with a code patch.

## The message box lace seam (2026-12-11)

- The owner noticed the lace band behind conversations (Iryth's tavern) breaks at every
  tile join, on PCSX2 too. A GS dump (ws_town_15) showed rows of 7 sprites, 112 px wide,
  1:1 texels, placed 103 px apart. Column shifts on the tile showed its motifs repeat every
  ~55 px; the tile is 110 px of pattern and 2 black columns. Composing the joins in Python
  at steps 103-111 picked 110. The 103 is a float at 0x5573c8 read only by the box's lace
  loops (f_00266568).
- In the game a faint line stayed at each join (owner): the pattern's first column is
  tinted bluish (avg RGB 8,17,19 against 15,20,19). The tile's texture coordinates come
  from the sprite sheet loaded from disc, so a temporary log in the generated C found the
  sprite fields (+64 right x, +80 left u, +96 right u) after f_001d15c8 fills them. The
  `lace_seam` patch now starts each lace tile one texel in (111 px from u 129) and steps
  109 px. Checked with recording 7 cut before the mini game: no line at the joins.
- Tip: a one-off `fprintf` in a generated file (needs `#include <stdio.h>`) is the quickest
  way to see a game structure; regenerating with codegen.py removes it.
- The Uzaporium's bottom border had thin dark lines at its joins: 72 px tiles (70 px of pattern
  and 2 black columns) placed 71 px apart, so one black column showed. The positions are not
  computed: they sit in a table the shop copies at 0x535618 (x = 0, 71, ... 639, 32 bytes
  apart). Found with the Diag build: EP_WATCH_WRITES over all RAM with EP_WATCH_VALUE = the
  last tile's x as a float (637.0 led to the scene-graph transform, 639.0, the local x, to
  f_002ae730 and its table). `uzaporium_seam` rewrites the entries to steps of 70, and moves
  the row 2 px right (owner: the narrower step left it off centre; 3 px would uncover screen
  column 0, as the row starts at -2).
  Recording 5 shows the screen at its first Cross in the shop (Uzakori's greeting).
- The rope hanging from the Uzaporium's cursor had a dark line just above the gem (owner:
  "a black shadow"). With the new tools: prims_at.py listed the rope's sprites,
  sprite_tex.py showed the textures carry no shadow, the frame showed a 1-row gap: the
  pieces above the gem are flipped (y = their bottom edge) and end at 109, the gem starts
  at 110. find_placer.py --no-watch found 61/109/110 in a layout table (0x535898, read by
  f_002b0038) in seconds; `uzaporium_rope` moves the three upper pieces down 1 px.
  prims_at.py then got "stacks" (gaps between pieces one above another) so the next such
  gap is reported directly.

## Marks under letters (2026-12-11/12)

- The owner saw faint marks under some letters: under z even at native (on PCSX2 too),
  under v from 3x. The dialog font is one 4-bit 256x256 texture (DATA/SYSTEM.DAT at
  0xf4000, found by searching the extracted data for texture rows read from GS memory), two
  fonts in the two bit pairs of each texel, 24x24 cells with no gap, drawn bilinear.
- z and ~: the caron of Z-caron starts one row up, in the last row of z's cell, and three
  stray dots sit in the last row of ~'s. Mended as the file is read (iso.c `k_fixes`: each
  byte checked first). A test drawing "s" under the "_" cell showed a cell's top row never
  reads the row above, so the cells below are unaffected.
- v from 3x: sub-samples past a letter's last native pixel blended in the top of the next
  cell (S-caron). First fix snapped them to the last pixel's sample (0, 0); the owner then saw
  g, p, y tails end in a doubled-looking band (the half-blended last row repeated). Final:
  the texture coordinate stops at the centre of the outermost texel the native pixels read
  (gs_hw.hlsl, HIGH_RESOLUTION.md 4.7). Also cleans icon and digit edges.

## The performance overlay (2026-12-12)

- The owner asked for something like PCSX2's on-screen statistics, to look at odd moments
  (first use: stair choppiness in town). `[Video] show_fps` = false / true / detailed, F3
  cycles. perf_hud.c records each vblank on the game thread (real time, the game thread's
  game / graphics / waiting / present / idle time, feed thread busy, GPU time from the
  timestamp queries while shown, new game frames from the displayed buffer, dropped presents
  from Present's return, disc reads, shader compiles); overlay.cpp draws numbers and a 4 s
  graph. While on, game.log gets `perf]` lines for uneven game frames, long vblanks, dropped
  presents and slow disc reads. Note: `g_gs_time` uses the game clock, which stands still in
  lockstep runs; the overlay measures graphics work with the cycle counter instead.

## Anti-flicker filter off by default (2026-12-12)

Owner: it barely does anything, Smooth scaling is the softer look without shaders, and with a
shader the game's pass only softened the picture the preset gets (shaders take the game's
picture as drawn: no Smooth scaling, no resizing; the anti-flicker pass is drawn by the game
itself, so it was in it). `[Video] flicker_filter` now defaults to false; a game.ini that already
has the line keeps its value.

## The sharper dialog font (2026-12-12)

Owner: "revisit that idea of trying to build a higher resolution version of the game's fonts".
Prototypes (build/font_proto, game data): the game's letters upscaled and sharpened ("too messy",
owner), then computer fonts placed where the game's letters sit. Windows fonts and 14 free ones
(Google Fonts) compared side by side; fonts missing letters the game has were left out (Kosugi:
all accents; Sawarabi: circumflex, tilde, euro; Zen Kaku: S/Z caron, f hook, daggers, TM), as a
missing letter would fall back to the game's soft one. Owner's choice: BIZ UDPGothic Bold, the
only font, no setting. Built into the hardware renderer (HIGH_RESOLUTION.md 4.8).

- The prototype's MS Gothic width factor (x0.91) came from PIL's box, which for a monospaced
  font is the advance, not the ink; GDI's ink gives x1.11. Measure ink, not boxes.
- The first gsreplay comparison showed no change: short dumps never write the scaled picture
  (`out_NN_xS.png` needs a surface holding the displayed frame); the long dumps do.
- The game draws the font from GS memory that it partly overwrites (rows 240-287 held another
  picture in town), so each cell is checked against the disc's eng.dat before it is replaced.
- Owner saw letters "rendered twice": the anti-flicker filter's shifted blend at scale
  (gsreplay `GS_NO_DEFLICKER=1` showed it). Left as is: upscaling parked the same day.

## Faster conversations (2026-12-12)

- Owner's goal "Speed up dialog": mashing X, conversation lines came no faster than about
  0.67 s apart. Owner's recording 9 (rec9_duphaston_dialog: Duphaston, whose portrait moves
  about the city between some lines; that pace must stay).
- Found: X is read by f_00265a80 (EP_WATCH_READS on the game's pad state at 0x4cabe0, its
  every-frame readers skipped with the new EP_WATCH_READS_SKIP); RAM dumps at a line showed
  a counter (the message object + 192, here 0x6328f0) set to 20 when a line is shown
  (f_00265898) and again when X is taken (0x00265d48), counting down in f_00265a80, which
  takes X only at 0. So a line is 20 frames of waiting for X, then 20 frames to the next
  line: 40 frames when mashing. The portrait's moves are the event script's own waits.
- Done: code patch set fast_dialog (config/code_patches.txt): the wait after a line is shown
  5 frames (both copies of the instruction: 0x002658ec and the delay slot at 0x002658d4);
  the 20 frames after X kept. `[General] fast_dialog` (default on, live; menu: Faster
  conversations). First 12 frames (rec9 at 8x: gaps while mashing 0.53-0.70 s, off:
  0.67-0.83); the owner tried 5 ("doesn't feel that different from the 12, guess it's hard
  to mash that fast"; about 5-6 s off that conversation, nothing broken) and kept it. The 27
  lines and the portrait's pauses as before. The decomp was not needed: the limit is a constant in
  the code, and code patches already replace single instructions.

## Uneven pictures with the GPU renderers (2026-12-12)

- Owner: walking on the town stairs felt choppy, "a bit like a full screen flicker", with
  "GPU (fast)" and "GPU (exact)", fine with "Software (CPU)"; the performance overlay showed
  perfect pacing. Lockstep replays (and GS dumps) could not show it: there the feed thread is
  off. Found with `EP_PRESENT_LOG` (a thumbnail of every presented picture) on recording 8
  (rec8_town_walk) with `EP_LOCKSTEP=0`: the hardware renderer repeated a picture at scattered
  vblanks while walking (405 repeats against software's 343, all of software's at stops).
- Cause: at each vblank gfx.c queues the display request for the feed thread and presents at
  once; the GPU path presented the newest display texture, so the picture was 0 or 1 vblank
  late at random (hold, then skip). The software path's delay is steady.
- Fix: the GPU path waits for the feed thread (feed_drain) before presenting. The frame's
  drawing is already waited for at the vblank (vblank_sync_hook), so this waits for the
  display copy only; after it the hardware renderer's repeats match software's (341), no lag
  added (the picture is now never a vblank late), no uneven frames in the perf log. Owner:
  "Feels awesome! That did it."
- What would have caught it: the overlay now numbers each finished picture (gs_picture_id) and
  counts gaps in the numbers presented, "skipped" in the detailed view (cyan marks, `perf]
  skipped picture` lines). Recording 8 live: 85 with the old present (`EP_PRESENT_NO_WAIT=1`),
  0 fixed, 5 with the software renderer (its picture is occasionally late too).

## The old goals list with its progress notes (until 2026-12-11)

On 2026-12-11 the owner replaced goals.md with a shorter list, sorted by category. The old
list is kept here for its dated progress notes.

### Necessary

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

### Bonus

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

## Monster info while targeting (2026-12-12)

Owner: triangle shows a unit's STATUS from the battle's free cursor but not while choosing a
target. Recording rec13 (tests/scripts/rec13_target_info.txt). Found the battle controller's
state stack (state 8 targeting, 20 STATUS) and the targeting input (f_0011bd30); a patch there
pushes STATUS the free cursor's way and the controller resumes targeting when it closes. The
targeting SKILL banner showed over STATUS: it is a node of the controller's UI tree, drawn
after the top record (found by watching reads of its sys001.uad rect); the tree is not drawn
while STATUS from targeting is open. Details: docs/TARGET_INFO.md.

Owner's test (rec14): the attack after STATUS was the enemy's ("attacked, missed"): opening
STATUS overwrote controller+132, which during targeting is the attacker; now put back when
STATUS goes. And the target's card slid in twice: skipping the whole tree froze it; now only
the banner node is hidden (its "shown" flag), and the card slides in once.

Owner: attack, skill and combo targeting are three things (recordings 15, 16). They are
controller states 7, 8 and 11; 7 and 8 share the input f_0011bd30, combo has its own
(f_0011fac8, found by watching reads of the input object's pressed buttons), with the
targeted position in the battle HUD's cursor object. Combo targeting also has a button prompt
line, a tree node of its own (type 0x004f59e8, drawn by its callback), hidden like the banner.
The owner then made one recording of all three (tests/scripts/rec14_target_all.txt), which
replaced the single-action ones.

## The hardware renderer and beta.3 (2026-12-10/11)

Moved from STATUS.md "Resume here" (2026-12-12), as written then.

**Now (2026-12-11 evening): textures for "GPU (fast)"** (owner: "We can start on 3"); the
owner's three items are done, and "GPU (fast)" is the default renderer.
- Done today: "GPU (fast)" passed the final check on the owner's recordings 0-8 (largest
  difference 4 levels); the lockstep "real-time leak" was the owner's controller (scripted
  runs now ignore it); the threaded software renderer's speckles fixed; reverb needs nothing
  (the game only turns it off); the game's reset combo switched off (the menu has "Restart
  game"). Before player-facing work, read docs/PORT_FEATURES.md.
- Owner, 2026-12-11: "GPU (fast)" (`hardware`) is the default renderer (config.c; existing
  game.ini files keep their setting). dist updated (17:26 build; the 16:12 one is
  eternal-poison.previous.exe). The next release is the owner's call.
- **Renderer performance: good enough, parked (owner, 2026-12-11).** For a later visit
  (HARDWARE_RENDERER.md 13.8): the GS memory work is about half the GPU GS time (the game
  re-uploads textures and CLUTs every frame): first check how much is real GPU work and how
  much the GPU waiting between timestamps, then skip re-uploads of unchanged textures.
  Textures straight from drawn surfaces and fewer target copies would save only 5-10 %.
- **Next:** release 1.0.0-beta.3 (owner, 2026-12-11).

**Now (2026-12-10): the hardware GS renderer** (docs/HARDWARE_RENDERER.md; owner approved the
direction, the toggle and the menu names "GPU (exact)" / "GPU (fast)" / "Software (CPU)").
- Owner, 2026-12-10: work on the desktop first; the laptop checkpoint comes later (the laptop
  plays today with the 3D attack animations off).
- Steps 1 (renderer split) and 1b (tools: tools/gs_corpus.py, tools/gs_compare.py with
  `--bisect`, gsreplay GS_PRIM_LIMIT / GS_VRAM_OUT / GS_NO_PNG) **done and committed**
  (2026-12-10); details in docs/HISTORY.md and HARDWARE_RENDERER.md section 7.
- Step 2 **working, not committed yet** (2026-12-10): `[Video] renderer = hardware` (F1 menu
  "GPU (fast)"; gsreplay `GS_GPU=3`): runtime/src/gs/gs_hw.c / gs_hw.h / gs_hw.hlsl on top of
  the exact renderer, which keeps everything the new one does not draw (as built: HARDWARE_RENDERER.md
  section 11). Results: the regression set (93 dumps, 196 frames) against the exact renderer
  has **no differing areas**, 10,759 pixels > 2 levels, 135 > 16, all scattered; 98 % of
  primitives drawn by the new path (the rest: 16-bit targets, blends that do not fit, feedback,
  DATE); ws_battle route ok. Desktop GPU time per vblank about the same as the exact renderer
  (0.54 vs 0.56 ms: both tiny on the RTX); the heavy battle frames are lighter.
- Committed (45ee2a9). **Laptop test build** (2026-12-10): build/release/1.0.0-beta.3-test.1/
  Eternal-Poison-Recomp-1.0.0-beta.3-test.1.zip (version not committed; packaged with
  `make_release.py --allow-dirty`, package test passed). make_release's route test now allows
  the first start's ~8 s shader compile (it tripped the watchdog: HOST_HUNG); players never
  run the watchdog, but the 8 s cold start itself is a candidate fix (ship a compiled shader
  cache with the package).
- Laptop checkpoint done (2026-12-10): battle GS busy 4.4-5.5 ms (fast) vs 9.4-10.7 (exact),
  both 60 fps there; the remaining cost was mostly syncing around the primitives that still
  fell back.
- Step 3 **working, not committed yet** (2026-12-10; HARDWARE_RENDERER.md section 12): DATE,
  every blend form (exact "pre" blends, shader blending from a target snapshot), the soften
  pass, 16-bit frames (the shadow mask as a float sum that wraps), lazy loads. **No primitive
  of the scripted routes falls back**; loads per 10 s 1,000-1,950 -> 0. Regression set: no
  areas, 11,353 > 2, 151 > 16. Desktop GPU time 0.43 ms vs 0.59 exact.
- Laptop run of the step-3 build done (2026-12-10): 3D attack GS busy 4.2-5.7 ms (fast) vs
  10-15 ms, max 40 (exact); **fast holds 60 fps in the 3D attack**, exact does not. Whole run
  4.3 vs 8.8 ms. First start compiled shaders for 11.4 s (cached afterwards).
- Step 3 committed (3ae922b). Cold-start shader compile removed (2026-12-11): the package ships
  game/shader_cache, compiled by the build's program (`--compile-shaders <folder>`,
  tools/make_package.py). The names hash only the sources (in libep_gs.a), so they match on
  every PC; tools/make_release.py fails if the first start compiles anything.
- Owner, 2026-12-11: prove "GPU (fast)" correct before more; the owner records playthroughs
  (`--record`). `tools/gs_corpus.py --recording <file>` turns one into regression dumps (every
  20 s and at each F12; game: EP_GS_DUMP_EVERY). recording_16: 4 dumps (rec_recording_16_*),
  no areas; the battle-intro "Victory / Vanquish All Enemies" screen had 6,201 pixels 3-6 levels
  brighter on fast: blend rounding (fixed, below).
- **Matching the exact renderer, 4 steps, working, committed 2026-12-11**
  (HARDWARE_RENDERER.md section 13): (1) triangles take every value from the exact renderer's
  integer set-up (`gs_gpu_tri_setup`, shared) in the pixel shader; (2) edges checked with
  `GS_HW_BBOX`: the rasterizer already covers every GS pixel; (3) long dumps (build/gs_long,
  `gs_corpus.py --frames 240`) with a drift column in gs_compare; (4) truncating blends (a bias
  in the shader, `BM_FLOOR`) and a CPU-side record of texture alpha, since alpha above 128
  occurs (the 3D attack's damage splash was drawn too faint since step 3). Regression set
  (97 dumps): 187 pixels > 2, **0 > 16** (was ~18,300 and 188); long dumps (23, 5,496 frames):
  0 > 16, largest 5 levels.
- Laptop, test build 1.0.0-beta.3-test.3 (2026-12-11): fast 60 fps throughout, 3D attack
  6.6-8.5 ms average, worst 13 ms; exact 12-14 ms, worst 44 ms, about 40 stutters.
- **Known:** ws_town_05 drifts (7 -> 407 pixels > 2 per frame over 240 frames, all within
  5 levels): the truncation bias cannot go below 0 for a dark colour at low alpha (13.4). One
  231 ms pause on the first frame with fast (laptop); not looked into yet.
- Test scripts on lockstep (2026-12-11): all 19 pass 3 of 3 and repeat exactly under
  `EP_LOCKSTEP=1`; each now starts with `# lockstep=1` (ws_town used to stall 3 of 4 on the
  real-time clock). Owner recordings 12, 14 and 15 cannot replay on either clock (12 not from the
  start; 14 and 15 wait for a randomly chosen battle voice line); docs/DETERMINISTIC_RUNS.md.
- Sound fix (2026-12-11, owner's new recording_0, prologue battle): the 3D attacks' own SE banks
  (e.g. mg08to10) were filed under the request number instead of the bank number (+292 >> 16), so
  their sounds (the spell's hit) were silent; and EZMIDI 0x600 (battle voice lines played from EE
  memory) was not modelled. Both fixed, the owner confirmed by ear against PCSX2.
- Sound health check and driver study (2026-12-11, owner asked for sound bugs to be found
  without them): tools/irx_study.py read the game's sound driver (EZMIDI.IRX): every command
  and the per-frame SE list, in docs/EZMIDI.md. Every run now logs `sound] PROBLEM:` for any
  sound the port cannot play, and parallel_runs marks such runs SOUND (proven with the old
  bank bug put back). 0 problems on the routes. Found, not fixed yet: the mixer command (0x001:
  music at about half volume in the game's own mix) and SE volume changes (half the effects
  turned down) are ignored, so effects and music may be too loud against PCSX2; SE stops
  ignored. Next for sound: map the mixer's slot kinds and apply it, SE volume; then the
  spectrogram comparison (owner: later).
- Sound mix (2026-12-11, same day): the mixer (0x001) now scales SEs, music and voices by the
  game's own values (music at 0x88 of 0x100, 0x48 in battle), with the slot kinds from 0x203;
  SE list types 2-4 stop (with each sample's release from the bank) and set volume / pan by
  the game's handle; looping SE samples loop until stopped. 5 routes ok, 0 problems.
  Owner compared with PCSX2 by ear (2026-12-12): sounds fine; the spectrogram comparison is
  not needed.
- C++ exceptions (2026-12-11, owner's recording_7: crash at the end of the pub's game of
  skill): the game throws and catches a C++ exception there (its script code), the first one
  the port met. The recompiled unwinder could find the handler but not jump to it, so the
  game aborted. Now the recompiler makes every landing pad an entry point and the runtime
  resumes the owning function (docs/CPP_EXCEPTIONS.md); `.eh_frame` also seeds function
  starts (+180 functions). recording_7 replays back to the pub dialogue. The owner's
  2026-12-11 recordings 0-8 carry their content as line 2 (`# content ...`).
- dist (2026-12-11 16:12): the exe with the sound mix and the C++ exception fix; the one before
  (sound mix only) is eternal-poison.previous.exe.
- The owner's new recordings (2026-12-11, dist/recordings 0-8, all from the start with
  lockstep; contents on line 2 of each file): prologue battle, new game paths and the opening
  movie, Twilight's Rest, Uzaporium, Traviata house, the pub's game of skill, town walking
  with the stick. Run as the "GPU (fast)" renderer's final check the same day: 40 GS dumps
  (every 20 s; recordings 1 and 2 every 3 s), exact vs fast: 177 pixels > 2 levels, 0 > 16,
  largest 4, no areas (docs/HARDWARE_RENDERER.md 13.6). Item 1 below is done.
- The "real-time leak" (item 2, found 2026-12-11): it was the owner's controller. Scripted
  runs ignored the keyboard but still read controller 0 (XInput reads it whatever window has
  the focus), so playing beside the tests steered them. Scripted runs now ignore it
  (iop_pad.c). Checked: ws_rest 4 runs under full CPU load and ws_rest / ws_town 3 runs each
  with the GPU busy: identical to the baseline. Tests may run while the owner plays.
- The smaller gaps (item 3, 2026-12-11):
  - **Threaded software renderer speckles: fixed.** A 4-bit texture upload was split
    between the workers row by row, but a byte holds two texels that can come from different
    rows of a column; two workers rewrote the same byte and lost a texel. Rows now go out
    in 16-row groups (gs.c `upload_do`). All 132 dumps (build/ref/gscorpus and
    gscorpus_rec1211) give the same GS memory on the workers as on one thread.
  - **Reverb: nothing to model.** Every script and recording sends 0x003 only with mode 0
    (off). The sound check now reports any other mode with its values.
  - **SoftReset: the combo is switched off.** L1 + R1 + Select + Start (game mask 0x90c)
    made the game restart itself (LoadExecPS2 of its own program, arguments "40" and "R"),
    which stopped the port with a FATAL message. Owner (2026-12-11): no reset combo, it can
    be hit by accident, and the settings menu has "Restart game". A code patch
    (`no_reset_combo`, always on) skips the game's check. A restart through a new process
    was built first and removed again: it duplicated the menu's restart, which I had not
    checked. The port's player features are now listed in docs/PORT_FEATURES.md.
- **Owner's order (2026-12-11), all three done the same day:** 1. the new recordings through `gs_corpus.py --recording`,
  exact vs "GPU (fast)" (the last step before it ships); 2. the real-time leak in lockstep runs
  (Open items); 3. the smaller gaps: reverb (EZMIDI 0x003), the threaded software renderer's
  speckles, SoftReset (LoadExecPS2 of the game itself).
- **After that:** textures read straight from drawn surfaces (about 3 write-backs per frame left), fewer
  target copies: measured 2026-12-11, small gain, parked (above).

## Controllers through SDL 3 (2026-12-15)

The owner's GameSir Tegenaria in DS4 (DirectInput) mode did nothing in the game: the port read
only XInput controller 0 (iop_pad.c, the menu's Back + Start and remap capture, and ImGui's own
navigation). Now runtime/src/host_pad.c gives all of them one XInput-shaped state:

- SDL3.dll (official 3.4.22 x64 release, SHA-256 checked against the release) is loaded at run
  time from the program's folder, like librashader; the few functions are declared in the
  file, no SDL headers or import library. Without the DLL, or with a DLL that is not SDL 3,
  XInput controller 0 as before.
- SDL runs on its own thread ("controller"): SDL_Init there, then every 2 ms SDL_PollEvent
  (which updates the controllers) and a copy of the state under a lock. SDL's Windows joystick
  code handles device notifications on the thread that set it up, and no other thread here
  pumps SDL's events.
- Hints: background events on (the controller counts whatever window has the focus, as
  XInput did); RawInput and Windows.Gaming.Input off, so Xbox controllers stay on XInput.
- Mapping by position (south / east / west / north = A / B / X / Y); triggers 0..32767 to
  0..255; stick Y flipped (SDL: down is positive). DualShock touchpad click = Back too.
- ImGui's XInput reading is compiled out (IMGUI_IMPL_WIN32_DISABLE_GAMEPAD); overlay.cpp
  feeds it the same state (pad_to_imgui, ImGui's own mapping).
- Scripted runs: host_pad_read returns nothing and SDL is never loaded.

Checked with a small test program reading host_pad_read (build/pad_test, deleted): SDL named
the controller "PS4 Controller"; the owner pressed everything for 60 s: all 14 buttons, both
triggers 0..255, both sticks over the full range.

Button prompts setting, same day (owner's design): `[Video] button_prompts` is now auto /
playstation / xbox (menu: a dropdown "Button prompts"; RecompLauncher: three choices),
default auto. Auto asks host_pad_kind (SDL_GetGamepadType: Xbox 360 / One = Xbox, PS3-5 =
PlayStation, Switch = Nintendo, else other) each time the game loads a picture; only Xbox
gets the Xbox pictures for now. host_pad's first look for a controller now finishes before
the first read returns, so a controller plugged in at start counts from the first picture.
Old game.ini values: true -> xbox, false (the old default) -> auto. The first-start rule for
RECOMPLAUNCHER_PAD went: Auto covers it.

## Sound and picture snags from slow disc reads (2026-12-15)

The owner heard the sound catch now and then, with a picture hitch (overlay: one long frame).
game.log: every snag was an `iso] slow disc read` of DATA/SOUND.DAT, 20-234 ms, 22 of them
between 108 and 160 s. The drive itself (a SATA SSD) measured fine afterwards (uncached 32 KB
reads 0.1-0.3 ms, also exactly on the music's sectors, also with the game's own pattern of
one read every 0.65 s); a control replay of rec8 at 13:27 had 16 such reads by itself and
four later ones none. So something on the PC made the drive slow for a while (not known);
the port has to ride it out.

Why it hurt: the music was read by the mixer, inside mix(), holding the audio lock, with
~93 ms of sound queued. A 200 ms read ran the output dry (the audible gap) and made the game
thread wait for the lock at its next sound effect (the hitch). Voice clips, sound banks,
song starts (stream_sections) and all 265-ish file loads of a battle were read on the game
thread.

Tools first (owner: "a way to make it happen on demand"):
- `EP_DISC_DELAY=<ms>`: sound archive reads of 4 KB or more wait that long, only the first
  read of each 32 KB (later ones would be in Windows' file cache). Slowing every read hung the
  game at each song start (a 16-byte read per 32 KB of the song), unlike the owner's log.
- Sound gaps: counted in audio.c (a buffer queued while no other was: the device had run out;
  and a started stream whose read-ahead ran empty), in game.log and the overlay's last-4-s
  line. The first version checked only at the top of the loop and missed every gap: the loop
  refills all finished buffers in one pass.

rec8 (town walk, 40 s, live clock, normal speed, 2 runs each), EP_DISC_DELAY=200:

| | sound gaps | hitches after start-up |
| --- | --- | --- |
| before | 72 (one per music chunk, every 0.81 s) | 6 (200-620 ms: banks, song starts) |
| music read ahead | 0 | 6 |
| + background loads | 0 | 0 |

The fix:
- audio.c: a stream reader thread keeps 3 chunk pairs (~2 s) of each playing stream read; the
  mixer only decodes from that ring. A stream restarted meanwhile drops the old reads (g_gen).
- iop_ezmidi.c: the driver's loads run on a loader thread (as on the PS2, where the driver
  answers later and wakes the thread named in the request): loads into EE memory and SE banks
  (both name a thread to wake: 265 and 6 in rec0), songs and voice clips (no thread: their
  slot answers "not ready, still playing" to 0x209 / 0x205 until they start; a stop, 0x202 or
  a volume stop, cancels the start). The EE applies finished loads in request order at its
  next kernel poll; kernel_host_event wakes its idle wait at once.
- Lockstep (recorded tests) and EP_SYNC_LOADS=1 load at once as before.

Checks: all 15 recordings in lockstep at 8x ok; rec0, rec12, rec9 on the live clock at
normal speed ok (0 sound problems, 0 gaps; voices 39, songs 18, banks 18 through the loader);
Diag rec9 with EP_DISC_DELAY=100: thread checker 0 failures.

## Button prompt styles, Press Start with Cross (2026-12-15)

Owner: modern PlayStation and Nintendo prompts the way Xbox was done, an Original (PS2) choice,
the menu order Auto / Original (PS2) / Nintendo / PlayStation / Xbox.

- Styles: iop_ezmidi.c `prompt_style()` (PS_ORIGINAL, PS_NINTENDO, PS_PLAYSTATION, PS_XBOX), one
  mods/ folder each. Auto: Xbox, PlayStation or Nintendo by the controller (host_pad_kind),
  else the game's own. The setting was already live (pictures are chosen as the game loads
  them); the menu wrongly said "after restart". The main icon sheet keeps its style until a
  restart (until 2026-12-16: exchanged in EE memory since).
- Nintendo buttons go by position as before. A label mapping (A = Cross by name) was tried and
  undone: on the owner's Switch Pro controller it made B confirm. Owner: A confirms, B goes
  back, as it is.
- PlayStation Start: the Options button as a plain pill (OPT / SHA letters, a sideways pill and
  menu lines beside it were tried; owner chose the plain pill). Select keeps the game's
  picture: the game never shows it.
- Sheets (owner: only the buttons used, not loose PNGs in the repository): tools/prompt_sheet.py
  builds <style>.bin from the artist's pack, 240 px cells, outer ring removed, the Xbox
  neutral d-pad built once (it was patched from four pictures at paste time). Packed as zlib
  plus a scrambled byte stream. prompt_paste.py cuts cells from it; size-dependent steps
  (stretch, labels) stay at paste time. Checked against the old per-file pictures: Nintendo
  identical, Xbox within 42 levels, PlayStation edge pixels only. The pictures never exist on
  the player's PC as image files: only the final .tm2 textures.
- A style ships only with config/prompts/<style>-LICENSE.txt. Xbox and PlayStation (Arks,
  CC BY 4.0) ship; Nintendo (Arks' Switch pack, bought, no free licence) waited for the
  author's answer: permission given 2026-12-16 (nintendo-LICENSE.txt), it ships from then on.
- setup.py runs every style's paste and the bezel step at once (~46 s).

Press Start with Cross (owner): the title (f_00264b38) tested the new presses for Start at
0x00264db0; code patch `title_cross` makes it Start or Cross. Two guessed sites (0x00265354,
0x00264a20) were Start tests in other functions. A read watch on the pad state with register
dumps found the real one. From that: the read watch now logs the host address of each read
and tools/host_pc.py names the guest instruction (Diag: line tables, loads and stores
inlined); the pad notes are in docs/GAME_NAMES.md "Input". Checks: rec1 with Cross at the title
to its end; rec1, rec4, rec9 ok at 8x.

## A game-style settings menu, step 1: the game's menu sounds (2026-12-15)

Owner: make the F1 menu feel part of the game: its menu sounds, drawn inside the CRT shader
picture, ideally built from the game's own art and text. Done in steps on the branch
game-style-menu; step 1, the sounds.

- The game's menus play bank 0 (the system bank, loaded at boot) through f_00196438(n) =
  program n. EP_TRACE_SE with EP_BREAK on it over rec1 (main menu, character choice):
  program 2 cursor (velocity 127), 1 confirm (69), 3 cancel (89); program 0 is the title's
  start jingle.
- audio.c `audio_menu_sound`: plays one on a free voice marked as the menu's. While the menu is
  open the mixer plays only those voices (it used to output silence); the game's stops never
  touch them. The game's SE level and the volume setting apply.
- overlay.cpp `menu_sounds`, once per frame: the highlight moved by keyboard or controller,
  LB / RB, Left / Right steps (cursor); ImGui's activate keys on a highlighted item or a
  click on one (confirm); B with a popup open or an item in use (cancel); open and close
  (confirm, cancel). No cursor sound for 0.15 s after a confirm or cancel (the highlight
  moves into a popup by itself). A remap's key press makes no sound.
- Checked: the menu tour (script step `menu`) logs open, cursor, confirm and close in order.

## A game-style settings menu, step 2: inside the shader picture (2026-12-15)

- d3d.c `menu_into_picture`: with a preset on and the menu open (not the Shader page), the
  picture is copied into a texture of its own size, the menu drawn over it, and the preset
  gets that texture. finish() then skips the usual menu pass (g_menu_in_pic); if the preset
  does not draw, the menu goes over the plain picture as before.
- overlay.cpp `overlay_draw_in_picture`: ImGui laid out in the picture's shown shape (the
  picture's height, the width from the shown aspect, so 16:9 is not stretched) and drawn into
  its texels through DisplayFramebufferScale. Letters are rasterised at the vertical density
  (the main viewport's FramebufferScale). Mouse messages are mapped from the picture's place in
  the window to that layout; the curvature is not undone.
- Sliders dragged with the mouse play the cursor sound (at most every 60 ms), the shader
  parameters too.
- Checked: the menu tour with CRT Lottes (present shots): the pages inside the curved
  picture, readable at 448 lines; the Shader page as the side panel. Owner: working.
- The first start's question (2026-12-16) uses the same box (look_question takes several lines). Opened
  without a key press, ImGui took no Enter / A until the highlight was made visible: found by a test that
  answers with key presses (EP_FIRST_START), not by setting the result.
- A tab's sound was cut short by the next move: every new menu sound faded the ones playing. Fixed
  2026-12-16 (audio_menu_sound): they ring out over each other, as in the game's menus; only the same
  sound within 90 ms (a held direction's repeats) fades the one before.

## A game-style settings menu, step 3: the game's own look (2026-12-15)

- menu_art.c reads the art from the player's disc when the menu first opens (game_file_read,
  iop_ezmidi.c: an archive file by name, prompt replacements applied): /status/sbg000
  (backdrop), sys010 (banner, cursor, scrollbar), sys009 (ornaments, slider, prompts), ev_win2
  (message box) and the font /system/eng.dat. Nothing is shipped.
- Laid out in the game's own pixels (640 x 448) at coordinates read from GS dumps of the OPTIONS
  screen (tools/prims_at.py). The whole menu is drawn half a pixel off: the game's softness.
  art_part repeats each part's edge texels over the outer half texel, so neighbouring art
  does not bleed in and joins stay closed.
- ImGui still does navigation and values. Coloured glyphs ignore the text tint: one font per
  colour; the box's letters use an untinted font (look_letters). Rows are 42 pixels, on the
  circles of the left band; the scroll is put on a row before layout (a frame later it flickered).
- The quit / restart box: the game's "Exit without saving changes?" (recording 15). Its glow
  rises for 15 frames and falls for 45; the picture behind is not darkened, the rows' text is
  faded (our strength is an estimate).
- BACK goes question / list -> tab -> Resume; Delete or the controller's Back clears a binding;
  the menu reopens where it was. Widescreen moved to Upscaling; `iso` and `data` are game.ini only.
- A new menu sound fades out the one still playing over 5 ms (it popped).
- Checked: menu tours, simulated keys on every page, and the owner on each build.
- Owner: the menu's yellow values and gold title were still soft: those fonts did not get the
  picture's density (only PushFont sets it); set for all four now. Painted words and numbers drawn
  again with the font, from config/word_layout.json: HIGH_RESOLUTION.md 4.10.
- Larger pictures from mods/hd (owner: to try upscaled backgrounds): HIGH_RESOLUTION.md 4.11. For the
  targeted decomp: the picture and sprite functions, and the source files' names left in the
  executable (tools/source_names.py): GAME_NAMES.md.
- PCSX2 texture packs (owner: a community HD pack): HIGH_RESOLUTION.md 4.12. The names' hashes were
  checked first with a script on the disc's plain .tm2 files (3,072 of 5,696 matched at once; the rest
  are compressed on the disc), then done in the renderer, where every texture passes.

## Trimmed shader presets (2026-12-16)

- CRT Consumer, CRT Lottes and the two Mega Bezel presets compile in 1-2 s instead of 13-28 s: unused
  features cut by tools/make_presets.py; the program's background shows behind the TV. CRT Consumer's
  mask grows with the window, so it shows at 4K. The overlay-picture idea was dropped. SHADERS.md.

## The Jukebox (2026-12-18)

- The owner's goal "a way to listen to the soundtrack": the album's disc 1 matched to the game's
  files (tools/ost_match.py, 0.98-1.00 for a real match), then a Jukebox entry on the title menu
  (title-code patches, the layout files changed at load, the ribbon drawn from the player's sheet)
  and its own screen, drawn by the port over the running title screen. Merged into main and pushed
  the same day (branch soundtrack-player, 16 commits). Details and numbers: docs/SOUNDTRACK.md.
- The look: the Options screen's banner and corners with a JUKEBOX word built in the style of its
  OPTIONS sprite; the stage ev107 behind; the camp menus' dark window (75 %) with the Equip screen's
  cursor; the shop's scrollbar; the prompt bar Play / Pause / Back / Select (the words in the game's
  font, the buttons from the game's icon sheet sysicn, without sys009's red ring). The game's fades
  measured from GS dumps and copied (`fast_menu_transitions` skips them).
- Playing: stream slot 7, the files by their place on the disc; Cross plays or restarts, Square
  pauses, a song that plays once is unmarked at its end. No music on the screen; the title music
  fades with the fade to black and restarts from its start on the way back (as after the Gallery).
- Discs 2 and 3 matched the same day, from the owner's MP3s and booklet scans (inbox/ost,
  inbox/ost info): 0.88-1.00 for every track the game has. LevelUp (5 s) needed a whole-length
  window (0.97, bgm090); Uhh The Shop has two files (bgm006, bgm005: same length, different
  samples); Re-Structure is complete only in the ending movie s14. The booklet's disc 3 tracks
  13-16 "unused in the game": 3-13 Kouk the Fire!! is on the disc anyway (bgm011, now in the
  Jukebox), 3-15 Trailer ver.0's middle is 2-06 Hostility, 3-14 and 3-16 are not on the disc.
  Left on no album track: bgm059, 087, 088, 089: sound effects (fire and the like), taken out of the list. The owner then chose closer
  titles for three loosely translated names (3-05, 3-08, 3-11) and a number before each row
  (01-72, its place in the list).
  F1 opens the settings menu over it.
- Lessons (CLAUDE.md, "Looking like the game"): use what the port already takes from the game first.
  Two detours: the header studied from new captures while the F1 menu already drew it, and "Play"
  drawn in an outside font next to rows in the game's font.

## Fast forward: toggle or hold (2026-12-20)

Owner: "Do the toggle/hold fast forward feature... an option in the controls tab, below the
bindings... like those on/off options we have in the video tab. Default to toggle."
`[Controls] fast_forward_mode = toggle | hold` (config.c). iop_pad.c: toggle flips at a press as
before; hold sets fast forward to the button's state each pad read (a window losing the focus
reads as released, so it lets go). The Controls page draws it under Reset to defaults, after a heading
line without a word (SeparatorText with a hidden label draws one unbroken line), with option_row
(a K_LIST "Toggle / Hold": the look's words side by side, as the Video page's ON / OFF); Reset to
defaults leaves it (owner's choices after the first version, which had it above the button). Reset to
defaults now follows the last binding without an empty row line (the table ends a few pixels past
a row line; row_snap's round-up skipped a row there, so the cursor goes to the nearest line). Scripted runs skip the live fast-forward input (they have ff steps), so
hold was checked by the owner by hand; the page was checked in the F1 tour's shot (scrolled to its
end with a temporary switch, removed).

## Vibration (2026-12-20)

Owner: "We can try the rumble." The game has a vibration engine (f_0020c160 steps four pattern
channels per pad each frame; patterns start from f_00251918, a function in a loaded module at
0x00412564, and the Options code f_0028b8c0; f_0020c090 is the on / off switch, only a debug-menu
VIBRATION row in the executable) and drives the motors through libpad's scePadSetActDirect
(f_00335520). Nothing reached the controller, for two reasons:
- libpad acts on its actuator calls only when byte +114 of the pad record is 1 (the "ok" byte;
  SetActDirect, InfoAct and the other Info calls test it). The HLE padman wrote 0 there, so every
  call returned early. Now 1.
- SetActDirect does not use an RPC: it sends 32 bytes (a counter, 1, 6, the six actuator bytes)
  by SIF DMA to an IOP buffer whose address libpad takes from word 5 of the open command's
  reply, two halves in turn. The reply carried 1 there (the request's own word); now the
  buffer's address (IOP_PAD_ACT_BASE 0x8000 + 0x40 per port and slot, free IOP RAM below the RPC
  servers), and sif_set_dma hands transfers to it to iop_pad_dma.
Found with EP_TRACE_SIFDMA in a Release replay of rec0 (the Diag build was not usable: its cache
had lost EP_DEBUG_STACK on the repository move's reconfigure, and at ~180 ms of VU1 a frame it
cannot reach a battle within a run's cap). With the ok byte at 1, 77 transfers of 32 bytes
appeared in rec0: byte 0 the small motor (0 / 1), byte 1 the big one, ramping 0x56 -> 0x6e in
about 0.25 s at a skill's hit, then zeros; four bursts (skill, enemy attack, combo). The game
never calls SetActAlign; bytes 0 / 1 are the DualShock's usual small / big motor order.
host_pad_rumble: SDL_RumbleGamepad (big motor = low frequency, 0-255 x 257; small = high
frequency, full) for 150 ms per request, so a pause mid-burst stops it; XInput without
SDL3.dll, stopped by host_pad_read once requests stop. Scripted runs never vibrate (they ignore
the controller) but log every change ("vibration: small motor ..., big motor ..."), so replays
check it. [Controls] vibration (on) on the Controls page under Fast forward. All 14 usable
recordings ran to their exit with the change (rec13 left out: it drifts since the monster info
feature). Also found: the padman command numbers in iop_pad.c's enum are one off from this
libpad's (6 is SetMainMode, 8 SetActAlign, 12 / 13 GetPortMax / GetSlotMax, 14 Close); the
default result 1 has hidden it so far (STATUS open items).

Press Start buzz (2026-12-20, owner: "a bit of rumble to when you press start at the very start
of the game"). A port addition: iop_pad.c title_start_pulse, each vsync, watches the title object
(*(gp + 6524), +128 state): 101 (Press Start) to 200 or 300 (its menu) is the press, the frame
after it (seen with a temporary log of the states in rec1). First one host_pad_rumble(0, 110) (150 ms);
then, at the owner's word, the game's own buzz for a battle skill's hit, one value a frame as
rec0 logged it: the big motor 86, 92, 98, 104, 110, then 10 frames of 110 with the small motor
on, then the stop (about 0.25 s). The title coming back
from a page goes 0 -> 1 -> 200 and does not buzz. rec0, rec1, rec4, rec10: one buzz each, all to
their exit.

## The title's logo missing after a quick Start (2026-12-20)

Owner: "If I press start too early on the game start, the Eternal Poison logo does not appear.
Does not happen if improved menuing is Off." Reproduced with Start 1.0 s after title_002.upm
(the recordings press at 1.733 s): the menu without the logo. Cause: improved menuing cut every
screen fade but the copyright screen's to 1 frame, the title's first fade from black
(ScreenFade_FromBlack(15, 60) at 0x00264d14) too. The title's intro (the logo coming in) plays
during that fade and the title waits for it before Press Start (state 1, then 100); at 1 frame
Press Start came about a second early, and Start then went to the menu (200) before the logo's
step of the intro ran: it never showed. With improved menuing off the same press falls in the
fade and is ignored. Fix (menu_fade.c menu_fade_frames): the title's first showing keeps its
fade (title_back is 0 there); after a page it stays 1 frame. Checked: Start at 1.0, 1.2, 1.5 s
ignored as with improved menuing off, at 1.733 s the menu with the logo; page_trips with
improved menuing: the first fade 60 frames, the five returns 1 frame, to its exit.

## Dialogue log (2026-12-21)

- Owner: a history of the conversation, each line with who said it, opened with Triangle, in the
  Jukebox's see-through window; 200 lines with dividers, questions left out.
- Study (docs/DIALOGUE_LOG_PLAN.md): every conversation line (story scenes, town, Twilight's Rest,
  battle) goes through f_00265898(box, name, text) with the name plate's text and the box's text;
  f_00265a80 reads Cross each frame while a box is up and is called by the script's message
  commands only (not in the Uzaporium shop: rec5). Found with the Diag trace and the new
  `EP_BREAK_STRINGS=1` (a traced function's text arguments as text). Questions: f_00282e80 from
  the script's question command f_0024c020.
- Built: two code patches (set `dialogue_log`) feed runtime/src/dialogue_log.c; iop_pad.c gives
  Triangle to the log while a box is up (dlog_pad) and pad_host_buttons() gives the page the
  player's mapped buttons; the page is a mode of the overlay (draw_dlog), pausing the game as
  the settings menu does. Dividers at each scene script load (/dmap/script/*.rtb).
- codegen.py writes a generated file only when its contents change, so a new code patch
  rebuilt one file (code_0101.c) instead of all 278.
- The game's line showed through the window (owner: hide it): a third patch returns at once from
  f_00265f50 (the line's text and name plate, drawn every frame by f_00265a80) while the log is
  open; Triangle hides it, the game draws 4 more vblanks, then the log opens over that picture.
  Found by skipping each function f_00265a80 and the box call for a whole rec3 run (test switch,
  removed): f_00265f50 = text and name; f_00265e38, f_00266260 nothing visible; the box
  (f_002655c8, its dark band) also moves the conversation on: skipped, the scene never started,
  so the band stays. F1 / Back + Start open the settings menu over the log (owner).
- Tested: tests/scripts/rec3_dialogue_log.txt (the log opens with 7 lines, scrolls, closes, the
  line is back, the scene goes on; 3 of 3 runs); rec0, 4, 5, 9, 13, 14 replay to their ends; Triangle still opens monster info
  while targeting (rec13, rec14).

## Movie subtitles; the picture ahead of the sound (2026-12-21)

- Owner: subtitles timed to the audio, right after fast forward or the F1 menu halfway.
- First the clocks: vblanks, the game clock and the sound agreed with real time; only the pictures
  did not (30.76 per 60 vblanks). Each came 32.54 ms after the last: 512 display lines. The player
  (f_001fb090) busy-waits on timer 0 for more than 511 lines (f_001faf10; 574, 613 and 639 for
  other video modes). Fix: code patch `movie_pace`, 525 lines from when the last was due.
- Tested: s04 to its end at normal speed with the menu opened halfway: the picture 0.11 s ahead of
  the sound at 2 s and at 114 s (before: ~3 s by the end). Fast forward on before or during the
  movie, and 4 s and 3 s in the background: the same. Undub: no lines of ours. rec0, 2, 3, 5 to
  their ends.
- The undub's .ag files are as long as the US ones: the .ipu's size tells them apart.
- Not checked: s02, s03, s05-s09 inside the game (s04 only); the wording by ear (the owner).
- Details, the text's place and format: docs/MOVIE_SUBTITLES.md.

## Blocky credits movies (2026-12-21)

- Found while exporting the movies for the owner: s10-s15 (the credits) came out of ipu.c in blocks
  with combed lines. They are the only movies with field DCT and the alternate scan (frame header
  0x74; the others 0x60 / 0x62), so nothing had used those paths before.
- Two causes: dct_type was read after the quantiser code (MPEG-2 has it before), and the quantiser
  matrix was indexed by the alternate scan (SETIQ's order is always zigzag).
- Checked offline against ffmpeg's `ipu` decoder, the first 300 frames of s01, s04, s10, s14, s15:
  s10 had 7.18% of its values more than 8 off (worst 248); 0.098% with the first fix, none with both
  (worst 10). s01 and s04 unchanged. In the game: s10 played in place of s04 (a file in
  mods/movie/s04) is sharp; rec2's movie as before.
- The movies on the disc: 15 (s01-s15), 25 minutes. The undub's s02-s09 have English subtitles in
  the picture and their own sound; its s01 and credits are the US files.

## Fade to black before 3D attacks (2026-12-21)

- Owner: the fade to white when a battle goes into its 3D scene is a flashbang at night.
- Found with shots every 0.1 s (rec0: brightness 45, 255 for about 0.6 s, 78), EP_BREAK_TRACE on the
  full-screen colour drawer f_00124da8 and EP_WATCH_WRITES on its object 0x55ec30: the battle
  scene's own update f_001642e8 starts it white. The class names (GAME_NAMES "Battle play
  classes") told the three users apart: Zoom and Area change scenes, Easy (on the map) uses white
  for a summoning event and is left alone.
- Built: code patch set `battle_fade`: the object's colour set to black just before those two
  scenes draw it; opacity and timing are the game's.
- Tested: rec0 45, 24, 4, 0 ... 2, 28, 78, the same moments as the white (45, 164, 240, 255 ...
  246, 188, 78 with the setting off); rec0, rec12, rec14, prologue_combo to their ends.
  Area attacks: recordings 16 (104.5 s) and 18 (139.3 s) have one: 38, 31, 7, 0 ... 24, 86
  against 38, 94, 220, 255 ... 205, 86.
- Menu row (owner: "needs a toggle"): F1 > General "Fade to black in battle". Switched off through the
  menu in a test run, rec0's first attack went 44, 223, 255 ... 119, 78: applied at once.
- Showing it to the owner, a run with `--volume 50` played far too loud: EP_VOLUME is a raw gain (full is 0.8),
  not the percentage TOOLS.md said. The runner now refuses values above 1.

## Processors without AVX2 (2026-12-21)

- A player's log: beta.8, exception c000001d 0.15 s after the start, Core i5-2500. beta.8 rebuilt from its
  package showed the instruction at the logged address: `vpbroadcastd` to a ymm register, AVX2.
- Tried first: one build for x86-64-v2 for everyone. Identical output, but 5-9 % slower in the VU1 code on
  every PC; the owner preferred no loss on newer ones. Now the package carries the GS library for both
  levels and the setup picks. Numbers and design: docs/CPU_LEVELS.md.
- Launcher and game check the processor first: a message when it is too old, or when a game folder set
  up on a newer PC was moved to it (extracting the download again makes the setup rebuild it).
- Tested: tools/make_release.py as a trial (package set up and played at both levels); the moved folder
  through the launcher; rec0 at both levels, rec3 and rec4 on v3, rec12 on v2, to their ends.
- The affected player's update rehearsed: beta.8 set up (AVX2), then beta.9 unzipped over it with
  EP_TEST_CPU_LEVEL=2: rebuilt without a disc image, saves, game.ini and data/ untouched, no instruction
  above SSE4.2 in the exe; all 16 rec*.txt routes play to their ends on it with the hardware renderer.
- A comparison of screenshots first differed almost everywhere: the package's game had a fresh
  game.ini (another renderer, stretched). With the same settings: 0 pixels.

## The graphics work on two cores (2026-12-24)

Why: the owner asked what a weaker PC needs. The graphics feed thread did VIF1, VU1 and the GS
side one after another; after an overkill it needed 12-15 ms a frame on the owner's Ryzen 5 5600
(16.7 ms budget), so a processor with two thirds of its speed would drop to 30 fps there.

What: gfx.c `gsq_*`: a second ring after the feed thread. gif.c `gif_transfer` follows the tags
only (the same parser with `dry`, own path state `g_front`) to return how much a path takes, and
queues the data; the GS thread runs `gif_execute` (the real parse and GS writes) and the ordered
calls (flip, display registers), holding `g_gpu_lock`; the feed thread no longer takes it.
`feed_drain` (each vblank, screenshots, EE reads of graphics state) waits for both rings. Nothing
comes back from the GS side: VIF1 and VU1 reach the GS only through the GIF, and the GS events go
to the EE as delayed interrupts anyway. Off with the stream recorder and the feed diagnosis modes.

Measured: PERFORMANCE.md (busiest core 10.0 -> 5.7 G cycles per 5 s after the overkill). The
measurement needed the threads in a lockstep replay: test replays run in lockstep, where the feed
thread is normally off (everything on the EE thread), so the first comparison measured nothing;
`EP_FEED_IN_LOCKSTEP=1` keeps it on, and the replays stayed exact. Running both modes at once
skewed the numbers by ~25 %: compare each mode under the same load.

Checked: 7 recordings (0, 4, 6, 7, 10, 12, 14) with shots at fixed times, a one-thread reference
and 6 split runs each, every run to its last step: 42 of 42 pixel-identical (recording 14 on the
exact renderer too). Live clock: the Diag build (thread checker) on four recordings, 0 failed
checks; recordings 0 and 12, 12 split and 12 one-thread runs each: no errors (two "STUCK" verdicts
were runs on an empty transition frame at their exit step, still drawing and taking input).
Fast forward is faster too: it is bound by the graphics thread. Not covered by the checker: both
graphics threads have the role TC_GFX. The package built from the branch set up from the disc and
played the overkill replay in both modes.

Laptop (2026-12-24): first a pair of bats (one core / two), then one script running ten
configurations unattended (`laptop_test_all.bat`: logs, system info before and after, a summary
with times). The log gained: the real time at the fast-forward and exit steps, the present split
into waiting for the graphics threads, for the GPU lock and the Direct3D call, and `EP_VSYNC` /
`EP_FULLSCREEN`. Tried and removed: keeping the graphics threads in one L3 group (and the EE in the
other): no difference on the 5700U; Windows spreads all three threads over every processor anyway.
The Direct3D present's waiting varied 12x between two one-core runs (thermal or driver state), so
it is no measure of the split. Results: PERFORMANCE.md. On the way: the software renderer stalls,
in the dist build too (STATUS open items).

## VU0 math four lanes at once (2026-12-24)

Why: on the owner's laptop the late frames left at recording 17's overkill had the EE thread
running 22-23 ms. Profile (EP_PROF=288,296, the overkill at normal speed, desktop): of the EE's
own work (17.6 % of the time; the rest waits for the next vblank), a third was `vu_arith`, the VU0
macro arithmetic (COP2 vadd/vmul/vmadd... in the game's own code, e.g. a 4x4 matrix product at
001bf408).

Cause: `vu_arith` is a static inline function taking constants (operation, operand kind, dest
mask), but the compiler kept it out of line: one generic copy per generated file, deciding all of
them per call, each lane on its own (denormal and infinity checks before and after, MAC flags
bit by bit). The matrix function compiled to 4,336 instructions for its 16 vector operations.

Fix, in two steps, each checked: (1) always_inline: EE work -14 %; (2) the operation on all four
lanes with SSE2 (the translated code is built for baseline x86-64), the same rules as masks: an
operand or result with exponent 0 is a signed zero, exponent 255 is +-FLT_MAX; MAX/MIN as
`_mm_max_ps(a, b)` / `_mm_min_ps(a, b)`, which are exactly `a > b ? a : b` / `a < b ? a : b`
(the order matters for +0/-0); MAC from two movemasks through a 4-bit reversal. The per-lane
version stays as `vu_arith_ref`; tests/vu0_arith_test.c runs both on random and special values
(18 M cases in 3 s, FTZ/DAZ as on the EE) and caught both planted mistakes (a wrong table entry
in 72 cases, swapped MAX operands in 744). Result: 1,086 instructions for that function, EE work
at the overkill 17.6 % -> 11.2 % of the time (-36 %, two runs each, side by side); pictures of
recordings 17, 12 and 0 identical (3 runs each, plain lockstep).

Flags could not simply be dropped: the game reads MAC (7 places, right after an operation),
returns STATUS from two helpers, and one loop (00334590) tests the sticky bits, which collect
every operation since they were last cleared.

On the way: replays with EP_FEED_IN_LOCKSTEP=1 are not always identical (recording 17 from the
overkill on: 1 run in 6 differs, on one graphics core and on two, old build and new). The feed
thread's timing reaches the game there, which is why lockstep switches it off; check exactness
in plain lockstep (all runs identical).

Laptop (2026-12-24, `laptop_test_vu0.bat`: old and new build in turn, twice, then one profiled run
each): the EE's own work at the overkill 21.9 % -> 15.9 % of the time (-27 %). Late frames at the
overkill varied more between runs of one build than between the builds (old 2 and 11, new 0 and 2;
"long vblank" lines old 3 and 3, new 0 and 19), and fast forward took the same time (93-97 s): those
frames are the graphics threads' (feed and GS thread 20-22 ms each). Correction to the laptop
reading above: the hitch line's "thread ran" counts the EE thread's processor time, and in lockstep
the EE paces by spinning in clock_pace, so it was mostly waiting; the "long vblank" lines' thread
times are the measure.

## Resent microcode (2026-12-24)

Profile of the feed thread at recording 17's overkill (EP_PROF_THREAD=feed, a new switch, also `gs`):
`vu1_run` itself 9 %, as much as the recompiled VU1 programs, inside it `vu1_compiled_match`: after
every VIF MPG upload, the next program run hashes the whole 16 KB micro memory (FNV-1a, one byte
per multiply, a chain) to find the matching recompiled program. The game resends its microcode:
35,000-217,000 uploads per 5 s there, 3,000-4,600 of them changing anything (new log line "VU1 code
uploads"). Fix: the MPG copy compares as it writes and marks the code changed only when a byte
differs; the same memory gives the same lookup, so nothing observable changes. Pictures identical
(recordings 17, 12, 0, 3 runs each, plain lockstep). Feed thread busy over the normal-speed part
24.4 -> 19.3 G cycles, the heaviest 5 s 6.4 -> 3.8 G (4 games at once, both builds side by side).
The remaining changes (about 800 a second) still hash 16 KB each: a cache of recent memories would
take them too, if needed.

Laptop (2026-12-24, `laptop_test_mpg.bat`: the VU0 build and this one in turn, twice, then this one
profiled on each graphics thread): feed thread over the normal-speed part 15.1 / 14.8 -> 13.1 /
12.4 G cycles, the heaviest 5 s 3.8 / 3.7 -> 3.0 / 2.5 G; GS thread unchanged (16-17 G, 4.0-4.6 G);
fast forward 96.9 / 94.6 -> 91.3 / 89.8 s. Late frames at the overkill: none in three of the four
runs, two long vblanks in one run of the new build (feed thread 17 ms, GS thread 22 ms): the GS
thread is the limit left. In the profile on the laptop `vu1_run` fell to 0.5 %; the GS thread is
55 % busy there (gs_hw_prim 12 %, claim 6 %, copies 6 %, draw_prim 4 %, triangle setup 3 %, the
GIF 3 %, kick 3 %). Earlier sessions with the VU0 build had 0-11 late frames per run, so the count
varies with the laptop's state as much as with the build.

## Texture pack at native resolution (2026-12-24)

The owner saw frame drops after overkilling an enemy during a 3D attack, with the HD texture pack
on at native resolution. Their log's slow windows: VU1 at 48-49 host cycles per pair (37 normally)
and long display reads. Recording 17 replayed to its first overkill reproduced it: 37 without a
pack, 37 with a shader, 51 with the pack. Cause: pack_hi.c shadows GS memory (to know which
picture sits where) on every upload, copy and CLUT load, while pack pictures are drawn only at an
internal resolution of 2x and above. Fix: it follows the GS only at 2x+ (`following()`); when the
scale goes up, every block is marked changed and the CLUT cache invalidated, so the shadow starts
clean. Measured: 38 at native with the pack; at 2x the pack is asked for the same pictures as
before (630 of 656) at the same cost.

## The software renderer "stall" (2026-12-24)

Seen while testing the two graphics cores: with `EP_RENDERER=software` the 8x test runs skipped
millions of primitives ("GS behind") and the runner called them STUCK. Not a stall: the log's 5 s
windows are game time (0.6 s real at 8x), the CPU renderer cannot draw 8x, and frame skip shows what
it finished; at normal speed rec0 plays and draws correctly (screenshots). The extreme numbers came
from running three copies at once (each with 8 spinning workers on 12 processors). Tried: batching
consecutive texture uploads into one parallel job (gs.c `trx_submit`): exact (20 new GS dumps of rec12
and rec17's overkill, 0 workers against 8, identical memory and pictures) but 8 % slower in fast
forward; removed. Kept: `EP_CPU_MASK` (a smaller PC simulated), the worker count from the game's
processor affinity, the worker statistics' upload count (it always read 0). Numbers:
PERFORMANCE.md "The software renderer on smaller PCs".

## CHD disc images (2026-12-24)

Goal: "Work with CHD file". The owner's image, `chdman createcd` from the .iso: CHD v5, hunks of 8
frames of 2448 bytes (2352 + 96 subcode), one MODE1 track; codecs cdlz 85,266 hunks, cdzl 68,338,
cdfl 1 (hunk 3, sectors 24-31, in the directory area: chdman keeps per hunk whatever came out
smallest, so a data disc needs the FLAC decoder too), copies of other hunks 105,921.
- tools/chd.py reads it with Python's own lzma (raw LZMA1, the properties MAME's encoder derives
  from the hunk size: level 9, dictionary 24,576 for a CD hunk's 18,816 bytes) and zlib (raw
  deflate), plus a small FLAC decoder and the CD ECC rebuild for sectors chdman stored without it.
  The map's Huffman table and RLE as MAME writes them. DVD images (createdvd: lzma, zlib, zstd)
  read the same way; their huff and flac codecs are not read (an error names the codec).
- Checked: all 2,076,208 sectors equal to the .iso (116 s); extract_iso.py from it: the same index
  and all 50 files identical to dist/data (60 s); a staged package with only the CHD in
  place_game_iso_here: `--prepare` found it, built the game (143 s) and the game replayed rec17 with
  its usual picture signature (e996ce38, 2 runs).
- The game's own disc reader (iso.c, used without a data folder) stays .iso only; the setup always
  makes the data folder. A .chd there is refused with a log line saying so.
