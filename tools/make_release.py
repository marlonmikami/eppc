#!/usr/bin/env python3
"""Make a release: the player package as a zip with its SHA-256, from committed code.

    python tools/make_release.py [--iso <image.iso>] [--allow-dirty] [--shaders DIR] [--python DIR]

Steps:
  1. refuse if tracked files have uncommitted changes (the zip must match a commit;
     --allow-dirty for a trial run);
  2. build build/Release through tools/build.sh, which checks it is still an optimised build
     with the project's compiler (the runtime libraries and the launcher the package carries);
  3. tools/make_package.py into build/release/<version>/package/ (a new folder each time);
  4. with --iso: test the package as a player would, in build/release/<version>/test/:
     a copy of the package, its setup run with the image (tools/setup.py through the
     package's own Python), then the built game checked (the executable, port_version.txt,
     data/disc_index.txt) and run through tests/scripts/ws_battle.txt (tools/parallel_runs.py:
     muted, minimized); then both again for a PC without AVX2 (docs/CPU_LEVELS.md). The test folder is deleted afterwards (it holds game data);
  5. zip the package's contents (at the zip's top level: players unzip into a folder of
     their choice, or over the old one to update) as
     build/release/<version>/<GAME_PORT_NAME with dashes>-<version>-Windows-x64.zip, and write
     <zip>.sha256 ("<hash> *<file name>", as sha256sum prints it).

The version is GAME_PORT_VERSION in runtime/src/game_info.h: change it (and commit) first.
Publishing (GitHub Releases) stays by hand: the owner uploads the zip and the .sha256.
"""
import hashlib
import os
import shutil
import subprocess
import sys
import zipfile

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
from game_info import info  # noqa: E402


def run(cmd, **kw):
    print("+", " ".join(f'"{c}"' if " " in c else c for c in cmd), flush=True)
    subprocess.run(cmd, check=True, **kw)


def git_bash():
    """Git for Windows' bash (a plain "bash" on the PATH can be WSL's, in System32)."""
    git = shutil.which("git")
    if git:
        root = os.path.dirname(os.path.dirname(os.path.realpath(git)))   # <Git>\cmd\git.exe
        for b in (os.path.join(root, "bin", "bash.exe"), os.path.join(root, "usr", "bin", "bash.exe")):
            if os.path.isfile(b):
                return b
    b = shutil.which("bash")
    if b and "system32" not in b.lower():
        return b
    sys.exit("Git Bash not found (tools/build.sh needs it)")


def opt(argv, name):
    return argv[argv.index(name) + 1] if name in argv else None


def main(argv):
    gi = info()
    version = gi["GAME_PORT_VERSION"]
    name = gi["GAME_PORT_NAME"]
    if "--allow-dirty" not in argv:
        dirty = subprocess.run(["git", "status", "--porcelain", "--untracked-files=no"], cwd=REPO,
                               capture_output=True, text=True, check=True).stdout.strip()
        if dirty:
            sys.exit("uncommitted changes in tracked files (commit first, or --allow-dirty):\n" + dirty)
    # the movie subtitles ship locked to the disc's movies (docs/MOVIE_SUBTITLES.md): never a
    # release without them, nor with a pack older than the text or one the US disc cannot open
    subs = os.path.join(REPO, "subtitles", "movie_subtitles.txt")
    pack = os.path.join(REPO, "subtitles", "movie_subtitles.pack")
    packer = os.path.join(TOOLS, "pack_subtitles.py")
    if os.path.isfile(subs):
        run([sys.executable, packer, "--check", subs])
        if not os.path.isfile(pack) or os.path.getmtime(subs) > os.path.getmtime(pack):
            run([sys.executable, packer, "lock", subs, pack])
    if not os.path.isfile(pack):
        sys.exit(f"{pack} is missing: the release would have no movie subtitles (restore it from your backup)")
    if subprocess.run([sys.executable, packer, "unlock", pack], cwd=REPO, capture_output=True).returncode:
        sys.exit(f"{pack} does not unlock with the US disc's movies")
    commit = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=REPO, capture_output=True,
                            text=True, check=True).stdout.strip()
    rel = os.path.join(REPO, "build", "release", version)
    pkg = os.path.join(rel, "package")
    if os.path.exists(pkg):
        sys.exit(f"{pkg} exists: delete it first (nothing is overwritten)")
    os.makedirs(rel, exist_ok=True)

    # through tools/build.sh: it checks that build/Release is still an optimised build with our
    # compiler (a folder set up by another tool lost its build type, 2026-12-20; the package
    # carries the runtime libraries built here)
    run([git_bash(), os.path.join(TOOLS, "build.sh"), "Release"], cwd=REPO)
    cmd = [sys.executable, os.path.join(TOOLS, "make_package.py"), pkg]
    for o in ("--shaders", "--python", "--toolchain"):
        if opt(argv, o):
            cmd += [o, opt(argv, o)]
    run(cmd)

    iso = opt(argv, "--iso")
    if iso:
        test = os.path.join(rel, "test")
        if os.path.exists(test):
            shutil.rmtree(test)
        shutil.copytree(pkg, test)
        game = os.path.join(test, "game")
        setup = [os.path.join(test, "setup", "python", "python.exe"), "-I",
                 os.path.join(test, "setup", "tools", "setup.py"), "--game", game]
        run(setup + ["--iso", os.path.abspath(iso)])
        exe = os.path.join(game, gi["GAME_EXE"])
        with open(os.path.join(game, "port_version.txt")) as f:
            built = f.read().strip()
        problems = []
        if not os.path.isfile(exe):
            problems.append("no game executable")
        if built != version:
            problems.append(f"port_version.txt says {built!r}")
        if not os.path.isfile(os.path.join(game, "data", "disc_index.txt")):
            problems.append("data/ incomplete")
        cache = os.path.join(game, "shader_cache")
        shipped = set(os.listdir(cache)) if os.path.isdir(cache) else set()
        if not shipped:
            problems.append("no precompiled shaders (game/shader_cache)")
        if not problems:
            # the built game plays a scripted route into a battle (muted, minimized). Without
            # the package's shader cache the first start compiled the GPU renderer's shaders
            # on the game thread (~8 s on the desktop, 2026-12-10), which the watchdog's 10 s
            # "host silent" limit took for a hang; the 60 s limit stays as a margin.
            # Then the same for a PC without AVX2 (docs/CPU_LEVELS.md): the setup again, as an
            # update, told that this PC is one; the game refuses to start if it got the other build.
            for level in ("3", "2"):
                env = dict(os.environ)
                if level == "2":
                    env["EP_TEST_CPU_LEVEL"] = level
                    run(setup, env=env)
                with open(os.path.join(game, "cpu_level.txt")) as f:
                    got = f.read().strip()
                if got != level:
                    problems.append(f"the setup built for x86-64-v{got}, not v{level}")
                    continue
                r = subprocess.run([sys.executable, os.path.join(TOOLS, "parallel_runs.py"), "--runs", "1",
                                    "--label", f"release-v{level}", "--exe", exe, "--iso", os.path.abspath(iso),
                                    "-e", "EP_WATCHDOG_HOST=60",
                                    "--script", os.path.join(REPO, "tests", "scripts", "ws_battle.txt")],
                                   capture_output=True, text=True, env=env)
                print(r.stdout.strip().splitlines()[-1] if r.stdout.strip() else r.stderr, flush=True)
                if r.returncode or "ok 1" not in r.stdout:
                    problems.append(f"the game built for x86-64-v{level} did not finish the ws_battle route:\n"
                                    + r.stdout + r.stderr)
            new = set(os.listdir(cache)) - shipped
            if new:      # the program names its shaders differently from the package's cache
                problems.append("the first start compiled shaders: " + ", ".join(sorted(new)))
        shutil.rmtree(test)              # game data: never left lying around
        if problems:
            sys.exit("package test failed: " + "; ".join(problems))
        print(f"package test: setup built {gi['GAME_EXE']} {version} from the image, with and without AVX2")

    # the system and processor in the name: RecompLauncher picks the download by them
    zname = f"{name.replace(' ', '-')}-{version}-Windows-x64.zip"
    zpath = os.path.join(rel, zname)
    if os.path.exists(zpath):
        os.remove(zpath)
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for base, dirs, files in os.walk(pkg):
            dirs.sort()
            for f in sorted(files):
                p = os.path.join(base, f)
                z.write(p, os.path.relpath(p, pkg))
    h = hashlib.sha256()
    with open(zpath, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    with open(zpath + ".sha256", "w", newline="\n") as f:
        f.write(f"{h.hexdigest()} *{zname}\n")
    print(f"release {version} (commit {commit}): {zpath}")
    print(f"  {os.path.getsize(zpath) / 1048576:.0f} MB, sha256 {h.hexdigest()}")


if __name__ == "__main__":
    main(sys.argv)
