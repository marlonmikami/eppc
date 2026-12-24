#!/usr/bin/env python3
"""The player's setup: build the game from their own disc image.

    python tools/setup.py --iso <image.iso> --game <game folder> [--jobs N] [--keep-work]
    python tools/setup.py --game <game folder>     (rebuild after an update: no image needed
                                                    when <game folder>/data is complete)
    python tools/setup.py --find            (prints the image found, or nothing)

Runs from the player package (tools/make_package.py) or from the repository.
The package holds our own code only: the recompiler (recomp/), these
scripts, the runtime prebuilt (lib/: libep_runtime.a, libep_imgui.a, and
libep_gs.a or libep_gs_v2.a by the PC's processor, from tools/build.sh), the headers the generated code needs,
and a C toolchain (toolchain/: llvm-mingw, trimmed, with its Python, which
runs this). Nothing from the game is in it. The steps:

  1. take the game's executable from the image and check it (SHA-1 in
     runtime/src/game_info.h: the original disc and the undub pass);
  2. recompile it to C (recomp/codegen.py, with config/code_patches.txt) and
     its VU1 programs (tools/vu1gen.py --elf);
  3. compile that C (all cores) and link it with the prebuilt runtime into
     <game folder>/<GAME_EXE>; meanwhile
  4. extract the disc's files into <game folder>/data (resumable), so the
     image is not needed afterwards;
  5. make the pictures that come from the player's own disc files (Pillow,
     in the package's Python): the button prompts (tools/prompt_paste.py: the icon
     sets in config/prompts/, pasted into the game's prompt textures -> <game
     folder>/mods/prompts (Xbox), prompts_playstation, prompts_nintendo; PROMPT_STYLES)
     and the background pictures (tools/bezel_bg.py
     -> <game folder>/shaders/eternal-poison/backgrounds). Not fatal: the game
     runs without them;
  6. write <game folder>/cpu_level.txt (the processor level built for: docs/CPU_LEVELS.md)
     and port_version.txt (GAME_PORT_VERSION).

Updates: the player extracts the new package over the old folder. Nothing in
the package is a player file (saves/, game.ini, shader_params.ini,
screenshots/, mods/ are made by the game), so those stay. The launcher runs
the setup again (it finds setup/ again: it deletes setup/ after a
successful setup); data/ is complete (data/disc_index.txt is written last),
so the game's executable is taken from data/ (checked the same way) and the
disc image is not needed.

Progress: lines "@progress <percent> <text>" on stdout (for the launcher),
errors: "@error <text>" and exit code 1 ("@error-image <text>" when the disc image is the
problem: the launcher then offers to choose another). The work folder (generated code and
objects, derived from the game) is deleted at the end unless --keep-work.
The compile flags repeat CMakeLists.txt (ep_game, ep_vu1_images, the link):
change both together.
"""
import concurrent.futures
import hashlib
import os
import shutil
import subprocess
import sys
import threading
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
from game_info import info  # noqa: E402

GAME = info()
PY = sys.executable
# progress share of each step (percent of the whole); data extraction runs
# beside the compile and has its own share
W_ELF, W_CODEGEN, W_VU1, W_COMPILE, W_LINK = 1, 6, 2, 46, 3
W_DATA = 100 - (W_ELF + W_CODEGEN + W_VU1 + W_COMPILE + W_LINK)

_lock = threading.Lock()
_done = {"code": 0.0, "data": 0.0}
_text = {"code": "", "data": ""}


def report(part, value, text):
    """part 'code' (0..100 - W_DATA) or 'data' (0..W_DATA); prints the sum"""
    with _lock:
        _done[part] = value
        if text:
            _text[part] = text
        total = int(_done["code"] + _done["data"])
        shown = _text["code"] or _text["data"]
        if _done["code"] >= 100 - W_DATA and _text["data"]:
            shown = _text["data"]
        print(f"@progress {min(total, 99)} {shown}", flush=True)


_children = []        # the data extraction: stopped when the setup fails


def fail(text, image=False):
    print(f"@error{'-image' if image else ''} {text}", flush=True)
    for p in _children:
        try:
            p.kill()
        except OSError:
            pass
    os._exit(1)


def toolchain_bin():
    """the package's toolchain/bin, else the repository's tools/toolchain/llvm-mingw-*/bin"""
    cands = [os.path.join(ROOT, "toolchain", "bin")]
    tc = os.path.join(TOOLS, "toolchain")
    if os.path.isdir(tc):
        cands += [os.path.join(tc, d, "bin") for d in sorted(os.listdir(tc)) if d.startswith("llvm-mingw")]
    for c in cands:
        if os.path.exists(os.path.join(c, "x86_64-w64-mingw32-clang.exe")):
            return c
    fail("the C compiler is missing (toolchain/bin): the package is incomplete")


def lib_dir(arg):
    for c in ([arg] if arg else []) + [os.path.join(ROOT, "lib"), os.path.join(ROOT, "build", "Release")]:
        if c and os.path.exists(os.path.join(c, "libep_runtime.a")):
            return c
    fail("the prebuilt runtime is missing (lib/libep_runtime.a): the package is incomplete")


def cpu_level(cc, env):
    """this PC's processor level, 3 (AVX2) or 2 (runtime/src/cpu_check.h; docs/CPU_LEVELS.md), as
    the compiler sees it; 2 runs on both, so anything unclear is 2"""
    r = subprocess.run([cc, "-march=native", "-dM", "-E", "-x", "c", "-"], input="", capture_output=True,
                       text=True, env=env)
    v3 = all(f"#define __{m}__ 1" in r.stdout.splitlines()
             for m in ("AVX2", "BMI", "BMI2", "F16C", "FMA", "LZCNT", "MOVBE"))
    if os.environ.get("EP_TEST_CPU_LEVEL") in ("1", "2"):
        v3 = False
    return 3 if v3 else 2


def find_iso():
    """an image (.iso or .chd) in place_game_iso_here/ (next to the package or the
    game folder): the first by name"""
    for base in (ROOT, os.path.dirname(ROOT)):
        d = os.path.join(base, "place_game_iso_here")
        if os.path.isdir(d):
            isos = sorted(f for f in os.listdir(d) if f.lower().endswith((".iso", ".chd")))
            if isos:
                return os.path.join(d, isos[0])
    return None


def run(cmd, what, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        tail = (r.stdout + r.stderr).strip().splitlines()[-12:]
        fail(f"{what} failed: " + " | ".join(tail))
    return r


def extract_data(iso, out, err):
    """tools/extract_iso.py in a child process; its "NN%" output -> progress"""
    try:
        p = subprocess.Popen([PY, "-I", os.path.join(TOOLS, "extract_iso.py"), iso, out],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
        _children.append(p)
        buf = ""
        while True:
            c = p.stdout.read(1)
            if not c:
                break
            if c in "\r\n":
                s = buf.strip()
                buf = ""
                if len(s) > 4 and s[3] == "%" and s[:3].strip().isdigit():
                    report("data", W_DATA * int(s[:3]) / 100, f"Copying the game files ({int(s[:3])}%)")
                elif s:
                    err.append(s)
            else:
                buf += c
        if p.wait():
            err.append(f"exit code {p.returncode}")
            err.append("FAILED")
    except OSError as e:
        err.append(str(e))
        err.append("FAILED")


def data_complete(game):
    """data/ from an earlier setup: extract_iso.py writes disc_index.txt last"""
    d = os.path.join(game, "data")
    return (os.path.exists(os.path.join(d, "disc_index.txt"))
            and os.path.exists(os.path.join(d, GAME["GAME_ELF"])))


# the prompt styles: icon set (config/prompts/<name>.json) -> folder under mods/ (the
# runtime's k_style_dir, iop_ezmidi.c); a set that is not there is skipped
PROMPT_STYLES = [("xbox", "prompts"), ("playstation", "prompts_playstation"), ("nintendo", "prompts_nintendo")]


def make_pictures(game):
    """the button prompts (one folder per style) and the backgrounds, from the game's own
    textures, all steps at once; returns warnings (a missing Pillow or a failed step
    leaves the game without them)"""
    try:
        import PIL  # noqa: F401
    except ImportError:
        return ["Pillow is missing: no button prompts or backgrounds made"]
    data = os.path.join(game, "data", "DATA")
    cfg = os.path.join(ROOT, "config")
    warn = []
    steps = []
    for name, folder in PROMPT_STYLES:
        iset = os.path.join(cfg, "prompts", name + ".json")
        if os.path.exists(iset):
            steps.append((f"the {name} button prompts",
                          [os.path.join(TOOLS, "prompt_paste.py"), os.path.join(cfg, "prompt_layout.json"),
                           iset, data, os.path.join(game, "mods", folder),
                           "--words", os.path.join(cfg, "word_layout.json")]))
    steps.append(("the sharper words", [os.path.join(TOOLS, "word_paste.py"), os.path.join(cfg, "word_layout.json"),
                                        data, os.path.join(game, "mods")]))
    steps.append(("the backgrounds", [os.path.join(TOOLS, "bezel_bg.py"), data, os.path.join(game, "shaders"), "--all"]))
    # independent: run together (each spreads its own conversions over the cores)
    procs = [(what, subprocess.Popen([PY, "-I"] + cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True))
             for what, cmd in steps]
    for what, p in procs:
        out = p.communicate()[0]
        if p.returncode:
            tail = out.strip().splitlines()[-3:]
            warn.append(f"making {what} failed: " + " | ".join(tail))
    return warn


def main(argv):
    args = {"--jobs": str(os.cpu_count() or 4)}
    flags = set()
    i = 1
    while i < len(argv):
        if argv[i] in ("--iso", "--game", "--jobs", "--libs"):
            args[argv[i]] = argv[i + 1]
            i += 2
        else:
            flags.add(argv[i])
            i += 1
    if "--find" in flags:
        print(find_iso() or "")
        return
    game = args.get("--game")
    if not game:
        sys.exit(__doc__)
    game = os.path.abspath(game)
    # an update: the data copied by an earlier setup is complete -> no image needed
    have_data = data_complete(game)
    iso = args.get("--iso") or (None if have_data else find_iso())
    if not iso and not have_data:
        fail("no disc image found: put it in place_game_iso_here", image=True)
    if iso and not os.path.exists(iso):
        fail(f"no such file: {iso}", image=True)
    os.makedirs(game, exist_ok=True)
    work = os.path.join(game, "setup_work")
    os.makedirs(work, exist_ok=True)
    t0 = time.time()
    bin_ = toolchain_bin()
    libs = lib_dir(args.get("--libs"))
    jobs = max(1, int(args["--jobs"]))

    # 1. the executable, checked (extract_disc.py exits with the reason)
    data_err = []
    if iso:
        report("code", 0, "Checking the disc image")
        disc = os.path.join(work, "disc")
        r = subprocess.run([PY, "-I", os.path.join(TOOLS, "extract_disc.py"), iso, disc, "--elf-only"],
                           capture_output=True, text=True)
        if r.returncode:
            fail((r.stderr or r.stdout).strip().splitlines()[-1] if (r.stderr or r.stdout).strip()
                 else "the disc image could not be read", image=True)
        elf = os.path.join(disc, GAME["GAME_ELF"])
        report("code", W_ELF, "Disc image OK")
        # 4. (in the background) the game files
        data = threading.Thread(target=extract_data, args=(iso, os.path.join(game, "data"), data_err))
    else:
        report("code", 0, "Checking the game files")
        elf = os.path.join(game, "data", GAME["GAME_ELF"])
        sha1 = hashlib.sha1(open(elf, "rb").read()).hexdigest()
        if GAME.get("GAME_ELF_SHA1") and sha1 != GAME["GAME_ELF_SHA1"]:
            fail(f"data/{GAME['GAME_ELF']} is not the expected game executable: put the disc image "
                 "in place_game_iso_here and run the setup again", image=True)
        report("code", W_ELF, "Game files OK")
        data = threading.Thread(target=lambda: report("data", W_DATA, "Game files already copied"))
    data.start()

    # 2. recompile
    gen = os.path.join(work, "generated")
    report("code", W_ELF, "Translating the game's code")
    run([PY, "-I", os.path.join(ROOT, "recomp", "codegen.py"), elf, gen,
         "--patches", os.path.join(ROOT, "config", "code_patches.txt")], "Translating the game's code")
    report("code", W_ELF + W_CODEGEN, "Translating the 3D programs")
    run([PY, "-I", os.path.join(TOOLS, "vu1gen.py"), "--elf", elf, os.path.join(gen, "vu1")],
        "Translating the 3D programs")
    report("code", W_ELF + W_CODEGEN + W_VU1, "Compiling")

    # 3. compile (largest first: the pool ends evenly) and link
    inc_rt = os.path.join(ROOT, "runtime", "include")
    inc_gs = os.path.join(ROOT, "runtime", "src", "gs")
    common = ["-std=gnu11", "-DNDEBUG", "-fwrapv", "-fno-strict-aliasing", "-ffp-contract=off", "-w"]
    game_flags = ["-O2", "-fno-fast-math", f"-I{inc_rt}", f"-I{gen}"] + common
    # the VU1 code and the GS library for this PC's processor
    cc = os.path.join(bin_, "x86_64-w64-mingw32-clang.exe")
    env = dict(os.environ, PATH=bin_ + os.pathsep + os.environ.get("PATH", ""))
    level = cpu_level(cc, env)
    gs_lib = "libep_gs.a" if level == 3 else "libep_gs_v2.a"
    print(f"building for x86-64-v{level}", flush=True)
    vu1_flags = ["-O3", f"-march=x86-64-v{level}", f"-I{inc_rt}", f"-I{inc_gs}", f"-I{gen}"] + common
    units = [(os.path.join(gen, f), game_flags) for f in os.listdir(gen) if f.endswith(".c")]
    units += [(os.path.join(gen, "vu1", f), vu1_flags) for f in os.listdir(os.path.join(gen, "vu1")) if f.endswith(".c")]
    units.sort(key=lambda u: -os.path.getsize(u[0]))
    objdir = os.path.join(work, "obj")
    os.makedirs(objdir, exist_ok=True)
    objs, errors = [], []
    done = [0]

    def compile_one(u):
        src, fl = u
        obj = os.path.join(objdir, os.path.relpath(src, gen).replace(os.sep, "_")[:-2] + ".o")
        r = subprocess.run([cc] + fl + ["-c", src, "-o", obj], capture_output=True, text=True, env=env)
        with _lock:
            done[0] += 1
            n = done[0]
        if r.returncode:
            errors.append(f"{os.path.basename(src)}: {(r.stderr or r.stdout).strip()[-400:]}")
        report("code", W_ELF + W_CODEGEN + W_VU1 + W_COMPILE * n / len(units), f"Compiling ({n} of {len(units)})")
        return obj

    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        objs = list(pool.map(compile_one, units))
    if errors:
        fail("compiling failed: " + errors[0])
    report("code", 100 - W_DATA - W_LINK, "Linking")
    exe_tmp = os.path.join(work, GAME["GAME_EXE"])
    rsp = os.path.join(work, "link.rsp")
    q = lambda p: '"' + p.replace("\\", "/") + '"'
    icon = os.path.join(libs, "icon.o")          # the program icon (package: tools/make_package.py)
    with open(rsp, "w") as f:
        f.write("\n".join(q(o) for o in objs + ([icon] if os.path.exists(icon) else [])) + "\n")
    lib = lambda n: os.path.join(libs, n)
    run([os.path.join(bin_, "x86_64-w64-mingw32-clang++.exe"), "-O3", "-DNDEBUG",
         "-Wl,--stack,16777216", "-static", "-mwindows", "@" + rsp, "-o", exe_tmp,
         "-Wl,--whole-archive", lib("libep_runtime.a"), "-Wl,--no-whole-archive",
         lib("libep_imgui.a"), lib(gs_lib),
         "-lxinput", "-lgdi32", "-lwinmm", "-ld3d11", "-ldxgi", "-ld3dcompiler", "-ldxguid", "-ldwmapi",
         "-lsynchronization", "-lkernel32", "-luser32", "-lwinspool", "-lshell32", "-lole32",
         "-loleaut32", "-luuid", "-lcomdlg32", "-ladvapi32"], "Linking", env=env)
    report("code", 100 - W_DATA, "Program built")
    t_code = time.time() - t0

    data.join()
    if "FAILED" in data_err:
        fail("copying the game files failed: " + " | ".join(data_err[-3:]))
    # 5. pictures from the player's own files (not fatal)
    report("data", W_DATA, "Making the button prompts and backgrounds")
    for msg in make_pictures(game):
        print(f"@warning {msg}", flush=True)
    # the program last: its presence means the setup is complete
    os.replace(exe_tmp, os.path.join(game, GAME["GAME_EXE"]))
    with open(os.path.join(game, "cpu_level.txt"), "w") as f:
        f.write(f"{level}\n")
    with open(os.path.join(game, "port_version.txt"), "w") as f:
        f.write(GAME.get("GAME_PORT_VERSION", "") + "\n")
    if "--keep-work" not in flags:
        shutil.rmtree(work, ignore_errors=True)
    print(f"@progress 100 Done ({t_code:.0f} s to build the program, {time.time() - t0:.0f} s in all)", flush=True)


if __name__ == "__main__":
    main(sys.argv)
