#!/usr/bin/env python3
"""Collect a GS regression set: a GS dump at every screenshot of the scripted routes, and
along the owner's recordings.

    python tools/gs_corpus.py --iso <image.iso> [--routes ws_town,ws_battle,...] [--out DIR]
                              [--frames N] [--jobs N]
    python tools/gs_corpus.py --iso <image.iso> --recording <recording_N.txt> [--recording ...]
                              [--every SECONDS]

For each route (tests/scripts/<route>.txt) a copy of the script gets a "+0:gsdump" step
after every "shot" step; tools/parallel_runs.py plays it (own folder and saves copy,
muted, minimized); the dumps (gsdump_N.gs, PCSX2 format, EP_GS_DUMP_FRAMES vsyncs, default
2 here) are moved to <out>/<route>_<N>.gs and the run folders deleted.

The default routes and why (docs/HARDWARE_RENDERER.md section 2, the GS patterns):
  ws_newgame     opening movie (C16 frames), character select, transitions
  ws_town        town and field map, menus, the soften pass
  ws_rest        Twilight's Rest menus (UI, text, palettes)
  ws_traviata    Traviata House (another map and menus)
  ws_battle      battle map, a spell with the 3D attack view (shadow-volume mask, effects)
(route2_battle has no "shot" steps, so it gives no dumps. ws_town stops early with
SCRIPT_STALLED at its mz000.uad anchor; the dumps up to there are fine.)

Recordings (--recording, repeatable; then no routes unless --routes is given): a
recording made from the start (--record: lockstep, so the replay sees what the player
saw) is replayed with its own saves (<recording>_saves next to it) and gives a dump every
--every seconds (default 20; EP_GS_DUMP_EVERY, vblanks) plus one after each F12 ("shot")
step: the player presses F12 where something new is on screen. Dumps are named
rec_<recording>_<N>.gs. The replay ends with the recording (an exit step is added).

The set is game data (frames of the game): it stays in build/ref/gscorpus (git-ignored),
never in the repository. tools/gs_compare.py replays it through two renderers.
"""
import argparse
import glob
import os
import re
import shutil
import subprocess
import sys
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)
DEFAULT_ROUTES = "ws_newgame,ws_town,ws_rest,ws_traviata,ws_battle"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--iso", required=True)
    ap.add_argument("--routes", default=None, help="default: " + DEFAULT_ROUTES + " (none with --recording)")
    ap.add_argument("--recording", action="append", default=[], help="a recording to replay (repeatable)")
    ap.add_argument("--every", default="20", help="with --recording: seconds between dumps")
    ap.add_argument("--out", default=os.path.join(REPO, "build", "ref", "gscorpus"))
    ap.add_argument("--frames", default="2", help="EP_GS_DUMP_FRAMES (vsyncs per dump)")
    ap.add_argument("--jobs", type=int, default=3, help="routes at once")
    ap.add_argument("--exe", default=os.path.join(REPO, "build", "Release", "Eternal Poison Recomp.exe"))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    work = os.path.join(REPO, "build", "gscorpus_work")
    os.makedirs(work, exist_ok=True)

    if a.routes is None:
        a.routes = "" if a.recording else DEFAULT_ROUTES
    jobs = [(r, os.path.join(REPO, "tests", "scripts", r + ".txt"), False) for r in a.routes.split(",") if r]
    for r in a.recording:
        stem = os.path.splitext(os.path.basename(r))[0]
        jobs.append(("rec_" + stem, os.path.abspath(r), True))
    procs = []
    for route, src, rec in jobs:
        text = open(src, encoding="utf-8").read()
        if rec and "lockstep=1" not in text.split("\n", 1)[0]:
            print(f"{route}: not recorded from the start (no lockstep header): the replay may drift", flush=True)
        # every "shot" step (with or without timing) gets a GS dump right after it
        # "#" lines are notes (settings, the recording's content) and may hold commas: keep
        # them whole, as the game's script reader does; only the rest is split into steps
        notes = [l for l in text.splitlines() if l.lstrip().startswith("#")]
        body = "\n".join(l for l in text.splitlines() if not l.lstrip().startswith("#"))
        steps = [s for s in re.split(r",\s*", body.strip()) if s]
        out_steps = []
        for s in steps:
            out_steps.append(s)
            if re.search(r":shot$", s.strip()):
                out_steps.append("+0:gsdump")
        if rec and not re.search(r":exit$", out_steps[-1].strip()):
            out_steps.append("+3:exit")
        script = os.path.join(work, route + ".txt")
        with open(script, "w", encoding="utf-8") as f:
            f.write("".join(n + "\n" for n in notes) + ",\n".join(out_steps) + "\n")
        # the route's own saves (as parallel_runs picks them for the original script)
        saves = os.path.splitext(src)[0] + "_saves"
        if rec and os.path.isdir(saves):    # a copy: the recording may sit next to the player's own files
            shutil.copytree(saves, os.path.join(work, route + "_saves"), dirs_exist_ok=True)
            saves = os.path.join(work, route + "_saves")
        cmd = [sys.executable, os.path.join(TOOLS, "parallel_runs.py"), "--runs", "1", "--label",
               "gscorpus-" + route, "--exe", a.exe, "--iso", os.path.abspath(a.iso), "--script", script,
               "--expect", "", "--keep", "-e", "EP_GS_DUMP_FRAMES=" + a.frames]
        if rec:      # a playthrough can be long: the recording's end closes the game
            cmd += ["-e", "EP_GS_DUMP_EVERY=" + a.every, "--exit-after", "36000", "--timeout", "7200"]
        if os.path.isdir(saves):
            cmd += ["--saves", saves]
        elif rec:
            print(f"{route}: no {os.path.basename(saves)} next to the recording: using tests/saves", flush=True)
        procs.append((route, cmd))

    running, results = [], {}
    while procs or running:
        while procs and len(running) < a.jobs:
            route, cmd = procs.pop(0)
            running.append((route, subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                                    text=True)))
        for route, p in list(running):
            if p.poll() is None:
                continue
            running.remove((route, p))
            out = p.stdout.read()
            verdict = [l for l in out.splitlines() if l.startswith("run 1:")]
            batch = re.search(r"in (.+gscorpus-" + re.escape(route) + r"-[0-9-]+)", out)
            n = 0
            if batch:
                for f in sorted(glob.glob(os.path.join(batch.group(1), "run1", "gsdump_*.gs"))):
                    k = re.search(r"gsdump_(\d+)\.gs$", f).group(1)
                    shutil.move(f, os.path.join(a.out, f"{route}_{int(k):02d}.gs"))
                    n += 1
                shutil.rmtree(batch.group(1), ignore_errors=True)
            results[route] = (n, verdict[0] if verdict else out.strip().splitlines()[-1:])
            print(f"{route}: {n} dumps; {results[route][1]}", flush=True)
        time.sleep(0.5)
    shutil.rmtree(work, ignore_errors=True)
    total = sum(os.path.getsize(f) for f in glob.glob(os.path.join(a.out, "*.gs")))
    print(f"{len(glob.glob(os.path.join(a.out, '*.gs')))} dumps in {a.out} ({total / 1048576:.0f} MB)")


if __name__ == "__main__":
    main()
