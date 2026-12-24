#!/usr/bin/env python3
"""Run the game several times at once, each run in its own folder, and summarise.

For intermittent problems (a hang in 2 of 3 runs, a rare glitch): N runs in
parallel give a rate in one round instead of N sequential runs.

    python tools/parallel_runs.py --runs 6 --label async -e EP_ASYNC_GS=1 -e EP_FEED_FRAMES=1
    python tools/parallel_runs.py --runs 4 --script tests/scripts/route2_capture.txt --expect 'bgm038.ag'

Each run:
  - works in logs/runs/<label>-<time>/run<N>/ (game.log, profiles, screenshots land there);
  - gets its own copy of the test saves (EP_SAVES; default source: the recording's own
    <script>_saves, else tests/saves),
    so runs never touch each other's memory cards or the owner's dist/saves;
  - runs the pad script (EP_PAD_SCRIPT, absolute path) at EP_FAST_FORWARD (default 8)
    until the script's exit step, muted (EP_VOLUME, default 0),
    minimized and without focus (scripted runs always are), no VU1 image capture.

Summary per run, from its game.log: did it reach --expect (a log text, e.g. a file
the game loads at the goal), is it still drawing at the end (primitives in the last
frame), VIF1 DMA count, runaway VU1 programs (STEP LIMIT), fatal errors, exit code.
Verdict: the watchdog's, when it stopped the run (HOST_HUNG, NO_FRAMES,
SCRIPT_STALLED, GFX_ERRORS: exit codes 20-23, reason from watchdog_report.txt),
else ok / STUCK (not reached, not drawing) / NOT REACHED (drawing: e.g. the
script drifted) / CRASH; SOUND when it would be ok but the sound health check logged a
problem (a sound the game asked for is missing or not modelled: docs/EZMIDI.md). A summary.txt is written in the batch folder.

Time cap: a script's header line "# normal speed: N s" is how long it takes at
normal speed (--ff 0), from launch to its exit step. No run of it may last longer
than N + 10 s (real time; the game also gets EP_EXIT_AFTER N + 10 game seconds),
whatever the speed: a run that drifts, or idles at the end, is stopped instead of
running on. --timeout / --exit-after can only lower the cap. A script without the
line is capped at 600 s and prints a warning: time it first with --retime (one run
at normal speed, no cap but 600 s; writes the header line).

Cleanup (CLAUDE.md): run folders of ok runs are deleted, failed
runs keep only game.log (their saves copy is deleted); --keep keeps everything.
Game-neutral: the exe, script, goal text and environment are parameters.
"""
import argparse
import concurrent.futures as cf
import os
import re
import shutil
import subprocess
import sys
import time

NORMAL_RE = re.compile(r'^# normal speed: (\d+) s')
GRACE = 10


def known_time(script):
    """The script's normal-speed time (header line "# normal speed: N s"), or None."""
    if not script or not os.path.exists(script):
        return None
    with open(script, 'rb') as f:
        for raw in f:
            line = raw.decode('ascii', 'replace').rstrip('\r\n')
            if not line.startswith('#'):
                break
            m = NORMAL_RE.match(line)
            if m:
                return int(m.group(1))
    return None


def write_time(script, secs):
    """Put "# normal speed: N s (timed DATE, --ff 0)" in the header (replacing an old one)."""
    data = open(script, 'rb').read().decode('ascii')
    nl = '\r\n' if '\r\n' in data else '\n'
    lines = data.split(nl)
    entry = '# normal speed: %d s (timed %s, --ff 0, launch to exit step)' % (round(secs), time.strftime('%Y-%m-%d'))
    head = 0
    while head < len(lines) and lines[head].startswith('#'):
        head += 1
    for k in range(head):
        if NORMAL_RE.match(lines[k]):
            lines[k] = entry
            break
    else:
        lines.insert(head, entry)
    out = nl.join(lines).encode('ascii')
    with open(script, 'wb') as f:
        f.write(out)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def summarise(log_path, expect):
    s = {'reached': None, 'prims': None, 'vif1': None, 'steplimit': 0, 'fatal': 0, 'fps': [], 'sound': 0,
         'sound_lines': []}
    if not os.path.exists(log_path):
        return s
    last = None
    with open(log_path, errors='replace') as f:
        for line in f:
            if 'vsyncs, ' in line:
                last = line
            m = re.search(r' fps\] .*drawn (\d+) fps', line)     # EP_FPS lines (normal speed only)
            if m and 'FAST FORWARD' not in line:
                s['fps'].append(int(m.group(1)))
            if 'STEP LIMIT' in line:
                s['steplimit'] += 1
            if ' sound] PROBLEM: ' in line:      # the sound health check (docs/EZMIDI.md)
                s['sound'] += 1
                if len(s['sound_lines']) < 5:
                    s['sound_lines'].append(line.split(' sound] PROBLEM: ', 1)[1].strip())
            if 'fatal' in line.lower() or 'crash' in line.lower():
                s['fatal'] += 1
            # the goal text in the game's own lines: the watchdog's and the
            # script's lines quote it while still waiting for it
            if expect and expect in line and ' watchdog]' not in line and ' pad]' not in line:
                s['reached'] = True
    if expect and not s['reached']:
        s['reached'] = False
    if last:
        m = re.search(r'vsyncs, (\d+) primitives', last)
        if m:
            s['prims'] = int(m.group(1))
        m = re.search(r' (\d+) VIF1 / ', last)
        if m:
            s['vif1'] = int(m.group(1))
    return s


WATCHDOG = {20: 'HOST_HUNG', 21: 'NO_FRAMES', 22: 'SCRIPT_STALLED', 23: 'GFX_ERRORS'}


def verdict(s, code):
    if code in WATCHDOG:              # the game's watchdog (docs/WATCHDOG.md) stopped the run
        return WATCHDOG[code]
    if code not in (0, None) or s['fatal']:
        return 'CRASH'
    if s['reached'] is True:
        return 'ok'
    drawing = (s['prims'] or 0) > 0
    if s['reached'] is None:          # no goal given: judge by drawing only
        return 'ok' if drawing else 'STUCK'
    return 'NOT REACHED' if drawing else 'STUCK'


def window_title(i, a):
    """The test window's title: speed | run i/n | batch label | script: its "# content" line, so
    a test window the owner opens can be told apart (EP_WINDOW_TITLE, gfx.c)."""
    ff = str(a.ff)
    speed = '1x' if ff in ('0', '') else '%sx' % ff
    what = 'no script'
    if a.script:
        what = os.path.splitext(os.path.basename(a.script))[0]
        try:
            for line in open(a.script, encoding='utf-8', errors='replace'):
                if not line.startswith('#'):
                    break
                m = re.match(r'#\s*content[^:]*:\s*(.*)', line)
                if m:
                    what += ': ' + m.group(1).strip()
                    break
        except OSError:
            pass
    t = '%s | run %d/%d | %s | %s' % (speed, i, a.runs, a.label, what)
    return t if len(t) <= 200 else t[:197] + '...'


def one_run(i, a, batch, base_env):
    d = os.path.join(batch, 'run%d' % i)
    os.makedirs(d)
    saves = os.path.join(d, 'saves')
    if os.path.isdir(a.saves):
        shutil.copytree(a.saves, saves)
    else:
        os.makedirs(saves)
    env = dict(base_env)
    env['EP_SAVES'] = saves
    env['EP_OUTPUT_DIR'] = d          # the game writes into its own folder otherwise
    env['EP_WINDOW_TITLE'] = window_title(i, a)
    t0 = time.time()
    try:
        p = subprocess.run([a.exe], cwd=d, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                           timeout=a.timeout)
        code = p.returncode
    except subprocess.TimeoutExpired:
        code = 'timeout'
    s = summarise(os.path.join(d, 'game.log'), a.expect)
    s['code'] = code
    s['why'] = ''
    report = os.path.join(d, 'watchdog_report.txt')
    if os.path.exists(report):
        with open(report, errors='replace') as f:
            f.readline()
            s['why'] = f.readline().strip()
    s['secs'] = time.time() - t0
    s['verdict'] = verdict(s, code if code != 'timeout' else None)
    if code == 'timeout' and s['verdict'] == 'ok':
        s['verdict'] = 'TIMEOUT'
    if s['verdict'] == 'ok' and s['sound']:
        s['verdict'] = 'SOUND'         # ran fine, but a sound the game asked for is missing or wrong
    # cleanup: keep failures' logs only
    if not a.keep:
        if s['verdict'] == 'ok':
            shutil.rmtree(d, ignore_errors=True)
        else:
            shutil.rmtree(saves, ignore_errors=True)
            for name in os.listdir(d):
                if name not in ('game.log', 'watchdog_report.txt', 'watchdog_shot.png'):
                    p = os.path.join(d, name)
                    shutil.rmtree(p, ignore_errors=True) if os.path.isdir(p) else os.remove(p)
    return i, s


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--runs', type=int, default=4)
    ap.add_argument('--jobs', type=int, default=0, help='runs at once (default: min(runs, cores/3))')
    ap.add_argument('--label', default='batch')
    ap.add_argument('-e', '--env', action='append', default=[], help='KEY=VALUE for every run')
    ap.add_argument('--exe', default=os.path.join(ROOT, 'build', 'Release', 'Eternal Poison Recomp.exe'))
    ap.add_argument('--script', default=os.path.join(ROOT, 'tests', 'scripts', 'route2_battle.txt'))
    ap.add_argument('--iso', default=os.environ.get('EP_ISO', ''),
                    help='disc image (EP_ISO); required when place_game_iso_here holds several')
    ap.add_argument('--saves', default=None,
                    help='test saves to copy for each run (never dist/saves); default: the saves the '
                         'recording started from (<script>_saves next to the script, written by F9), '
                         'else tests/saves')
    ap.add_argument('--ff', default='8', help='EP_FAST_FORWARD')
    ap.add_argument('--exit-after', type=float, default=None,
                    help='EP_EXIT_AFTER (game seconds); default and maximum: the script\'s normal-speed time + %d' % GRACE)
    ap.add_argument('--volume', default='0', help='EP_VOLUME: raw gain, 0 (default, muted) to 1 (full); not a percentage')
    ap.add_argument('--expect', default='bgm038.ag', help="log text that means the goal was reached ('' = none)")
    ap.add_argument('--timeout', type=float, default=None,
                    help='seconds per run; default and maximum: the script\'s normal-speed time + %d' % GRACE)
    ap.add_argument('--retime', action='store_true',
                    help='time the script: one run at normal speed (cap 600 s), then write its '
                         '"# normal speed: N s" header line')
    ap.add_argument('--keep', action='store_true', help='keep every run folder')
    ap.add_argument('--fps', action='store_true',
                    help='frame-rate summary per run (EP_FPS; runs one at a time unless --jobs)')
    a = ap.parse_args()
    a.exe = os.path.abspath(a.exe)
    # the time cap (owner, 2026-12-12): never longer than the normal-speed time + GRACE
    known = None if a.retime else known_time(a.script)
    if a.retime:
        a.runs, a.ff, cap = 1, '0', 600.0
        if not a.script:
            sys.exit('--retime needs a --script')
    elif known is not None:
        cap = float(known + GRACE)
    else:
        cap = 600.0
        print('WARNING: %s has no "# normal speed: N s" line; capped at 600 s. Time it first: --retime'
              % a.script, flush=True)
    for name in ('timeout', 'exit_after'):
        v = getattr(a, name)
        if v is not None and v > cap:
            print('--%s %g is over the cap; using %g' % (name.replace('_', '-'), v, cap), flush=True)
        setattr(a, name, cap if v is None else min(v, cap))
    print('cap: %g s real time, %g game seconds%s' % (a.timeout, a.exit_after,
          ' (normal speed %d s + %d)' % (known, GRACE) if known is not None else ''), flush=True)
    # a raw gain: 50 once played 50 times too loud on the owner's speakers
    for v in [a.volume] + [e.split('=', 1)[1] for e in a.env if e.startswith('EP_VOLUME=')]:
        if not 0 <= float(v) <= 1:
            sys.exit('volume %s refused: it is a raw gain, 0 (muted) to 1 (full)' % v)
    if a.saves is None:
        # a recording's own copy (F9 writes recordings\recording_N_saves; it is copied again for each run)
        own = os.path.splitext(os.path.abspath(a.script))[0] + '_saves'
        a.saves = own if os.path.isdir(own) else os.path.join(ROOT, 'tests', 'saves')
        print('saves: %s' % a.saves)
    else:
        a.saves = os.path.abspath(a.saves)
        if 'dist' in os.path.normpath(a.saves).split(os.sep):
            sys.exit('refusing to use saves from dist/ (the owner\'s): copy them to a test folder first')
    jobs = a.jobs or (1 if a.fps else max(1, min(a.runs, (os.cpu_count() or 4) // 3)))
    if a.fps:
        a.env.append('EP_FPS=1')
    batch = os.path.join(ROOT, 'logs', 'runs', '%s-%s' % (a.label, time.strftime('%Y%m%d-%H%M%S')))
    env = dict(os.environ)
    env.update({'EP_FAST_FORWARD': a.ff, 'EP_EXIT_AFTER': '%g' % a.exit_after, 'EP_VOLUME': a.volume,
                'EP_VU1_NO_CAPTURE': '1',
                'EP_MOVIE_FF': '1' if float(a.ff) > 1 else '0'})   # fast runs do not slow down for movies
    if a.script:
        env['EP_PAD_SCRIPT'] = os.path.abspath(a.script)
    # the disc: explicit, so runs are reproducible (with several images in the
    # folder the game would take the first by name)
    iso_dir = os.path.join(ROOT, 'place_game_iso_here')
    isos = sorted(n for n in os.listdir(iso_dir) if n.lower().endswith('.iso')) if os.path.isdir(iso_dir) else []
    if a.iso:
        iso = a.iso if os.path.isabs(a.iso) or os.path.exists(a.iso) else os.path.join(iso_dir, a.iso)
        if not os.path.exists(iso):
            sys.exit('no such disc image: %s' % iso)
        env['EP_ISO'] = os.path.abspath(iso)
    elif len(isos) > 1:
        sys.exit('several disc images in place_game_iso_here; choose one with --iso: ' + ', '.join(isos))
    for kv in a.env:
        k, _, v = kv.partition('=')
        env[k] = v
    os.makedirs(batch)
    print('%d runs, %d at once, in %s' % (a.runs, jobs, batch), flush=True)
    results = {}
    # the game writes settings it does not find yet (a new one) into game.ini next to the
    # exe: that file is the owner's and stays as it was
    ini = os.path.join(os.path.dirname(os.path.abspath(a.exe)), 'game.ini')
    ini_before = open(ini, 'rb').read() if os.path.isfile(ini) else None
    try:
        run_all(a, batch, env, jobs, results)
    finally:
        if ini_before is not None and open(ini, 'rb').read() != ini_before:
            with open(ini, 'wb') as f:
                f.write(ini_before)
            print('game.ini next to the exe was changed by the runs: put back as it was', flush=True)
    summarise_batch(a, batch, results)


def run_all(a, batch, env, jobs, results):
    with cf.ThreadPoolExecutor(max_workers=jobs) as ex:
        futs = [ex.submit(one_run, i + 1, a, batch, env) for i in range(a.runs)]
        for fu in cf.as_completed(futs):
            i, s = fu.result()
            results[i] = s
            print('run %d: %-14s reached %-5s prims %-7s vif1 %-6s steplimit %d sound %d  (%.0f s)' % (
                i, s['verdict'], s['reached'], s['prims'], s['vif1'], s['steplimit'], s['sound'], s['secs']), flush=True)
            for t in s['sound_lines']:
                print('       sound: ' + t, flush=True)
            if s['why']:
                print('       ' + s['why'], flush=True)
            if a.fps and s['fps']:
                f = s['fps'][1:-1] or s['fps']      # the first and last seconds are partial
                print('       drawn fps: min %d, %d s below 58, mean %.1f over %d s' % (
                    min(f), sum(1 for v in f if v < 58), sum(f) / len(f), len(f)), flush=True)


def summarise_batch(a, batch, results):
    counts = {}
    for s in results.values():
        counts[s['verdict']] = counts.get(s['verdict'], 0) + 1
    line = ', '.join('%s %d' % kv for kv in sorted(counts.items()))
    extra = ' '.join(a.env)
    summary = 'label %s | %s | runs %d: %s\n' % (a.label, extra or '(no extra env)', a.runs, line)
    for i in sorted(results):
        s = results[i]
        summary += 'run %d: %s reached %s prims %s vif1 %s steplimit %d sound %d code %s %s\n' % (
            i, s['verdict'], s['reached'], s['prims'], s['vif1'], s['steplimit'], s['sound'], s['code'], s['why'])
        for t in s['sound_lines']:
            summary += '       sound: ' + t + '\n'
    with open(os.path.join(batch, 'summary.txt'), 'w') as f:
        f.write(summary)
    print(summary.splitlines()[0])
    if a.retime:
        s = results[1]
        if s['verdict'] == 'ok' and s['code'] == 0:
            write_time(a.script, s['secs'])
            print('timed: %.0f s at normal speed; written to %s' % (s['secs'], a.script))
        else:
            print('not timed: the run did not end cleanly at its exit step (%s, code %s)' % (s['verdict'], s['code']))
    if not a.keep and all(s['verdict'] == 'ok' for s in results.values()):
        print('all ok: batch folder keeps only summary.txt')


if __name__ == '__main__':
    main()
