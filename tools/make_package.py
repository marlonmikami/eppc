#!/usr/bin/env python3
"""Assemble the player package (a folder) from the repository and a build.

    python tools/make_package.py <out folder> [--build build/Release] [--toolchain <llvm-mingw dir>]
                                 [--shaders <slang-shaders collection>]

Run tools/build.sh Release first (it makes lib*.a). The package holds only
our own code and third-party tools, never anything from the game:

    <out>/<GAME_LAUNCHER_EXE>    the launcher (runtime/launcher): runs the setup, then the game
    <out>/recomplauncher.json    how RecompLauncher sets the game up and starts it (docs/RECOMPLAUNCHER.md)
    <out>/place_game_iso_here/   README.txt (the player puts the image here)
    <out>/licenses/              the third-party licences (index: licenses/README.txt in the repo)
    <out>/game/                  librashader.dll + librashader.txt; SDL3.dll (controllers,
                                 runtime/src/host_pad.c); shaders/ (the presets
                                 of config/shader_list.txt and what they need, by
                                 tools/shader_pack.py from the collection, default
                                 build/slang-shaders); shader_cache/ (the GPU renderers'
                                 shaders compiled by the build's program, --compile-shaders:
                                 the same sources as lib/libep_gs.a, so a first start does
                                 not wait ~10 s for the compiler); the setup writes the
                                 program and data/ here
    <out>/setup/                 what the setup needs (tools/setup.py):
        recomp/                  the recompiler (Python)
        tools/                   setup.py, extract_disc.py, extract_iso.py, chd.py, vu1gen.py, game_info.py;
                                 prompt_paste.py, word_paste.py, prompt_sheet.py, bezel_bg.py, png2tim2.py, tim2png.py,
                                 dat_extract.py (the pictures made from the player's disc)
        config/                  code_patches.txt; word_layout.json and its font; prompt_layout.json and prompts/ (each prompt
                                 style with a <style>-LICENSE.txt: its icon set and sheet;
                                 Arks' Xbox and PS4 pictures, CC BY 4.0; Switch, by permission)
        runtime/include, runtime/src/game_info.h, runtime/src/gs/*.h
                                 headers the generated code includes
        lib/                     libep_runtime.a, libep_imgui.a, libep_gs.a and libep_gs_v2.a (prebuilt
                                 runtime; the last two: one per processor level, docs/CPU_LEVELS.md),
                                 icon.o (assets/ep_icon.ico as a resource)
        toolchain/               llvm-mingw trimmed to x86_64 C compiling and linking
        python/                  python.org's embeddable Python with Pillow unpacked into it
                                 (runs the setup; default tools/toolchain/python-*-embed-amd64).
                                 Not llvm-mingw's own Python: it is a MinGW build, and
                                 Pillow's Windows wheels only load in python.org's.

Setup from the package (the launcher does this, then deletes setup/):
    setup\\python\\python.exe -I setup\\tools\\setup.py --game game

"""
import glob
import json
import os
import shutil
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
from game_info import info  # noqa: E402


def copy(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(src, dst)


def copy_tree(src, dst, skip_dirs=(), skip=lambda rel: False):
    for base, dirs, files in os.walk(src):
        rel_base = os.path.relpath(base, src)
        dirs[:] = [d for d in dirs if d not in skip_dirs and d != "__pycache__"]
        for f in files:
            rel = os.path.normpath(os.path.join(rel_base, f))
            if not skip(rel.replace(os.sep, "/")):
                copy(os.path.join(base, f), os.path.join(dst, rel))


def toolchain(src, dst):
    """llvm-mingw for x86_64 C: the clang driver and its target wrappers, lld,
    their DLLs, the x86_64 configs, headers (no C++ / DDK / IDL), the x86_64
    import and runtime libraries, clang's own headers and x86_64 builtins
    (not its Python or lldb)."""
    b = os.path.join(src, "bin")
    for f in ["clang.exe", "clang++.exe", "clang-23.exe", "ld.lld.exe",
              "x86_64-w64-mingw32-clang.exe", "x86_64-w64-mingw32-clang++.exe",
              "libLLVM-23.dll", "libclang-cpp.dll", "libc++.dll", "libunwind.dll", "libwinpthread-1.dll"]:
        copy(os.path.join(b, f), os.path.join(dst, "bin", f))
    for f in glob.glob(os.path.join(b, "x86_64-*.cfg")) + glob.glob(os.path.join(b, "*common*.cfg")):
        copy(f, os.path.join(dst, "bin", os.path.basename(f)))
    copy_tree(os.path.join(src, "include"), os.path.join(dst, "include"), skip_dirs=("c++", "ddk"),
              skip=lambda rel: rel.endswith(".idl"))
    copy_tree(os.path.join(src, "x86_64-w64-mingw32", "lib"), os.path.join(dst, "x86_64-w64-mingw32", "lib"))
    clang = glob.glob(os.path.join(src, "lib", "clang", "*"))[0]
    ver = os.path.basename(clang)
    copy_tree(os.path.join(clang, "include"), os.path.join(dst, "lib", "clang", ver, "include"))
    copy(os.path.join(clang, "lib", "windows", "libclang_rt.builtins-x86_64.a"),
         os.path.join(dst, "lib", "clang", ver, "lib", "windows", "libclang_rt.builtins-x86_64.a"))
    copy(os.path.join(src, "LICENSE.TXT"), os.path.join(dst, "LICENSE.TXT"))


def main(argv):
    if len(argv) < 2:
        sys.exit(__doc__)
    out = os.path.abspath(argv[1])
    build = os.path.join(REPO, "build", "Release")
    tc = None
    if "--build" in argv:
        build = os.path.abspath(argv[argv.index("--build") + 1])
    shaders = os.path.join(REPO, "build", "slang-shaders")
    if "--shaders" in argv:
        shaders = os.path.abspath(argv[argv.index("--shaders") + 1])
    if not os.path.isdir(shaders):
        sys.exit(f"{shaders}: the libretro slang-shaders collection is needed (--shaders)")
    pydir = argv[argv.index("--python") + 1] if "--python" in argv else \
        (sorted(glob.glob(os.path.join(TOOLS, "toolchain", "python-*-embed-amd64"))) or [""])[-1]
    if not os.path.exists(os.path.join(pydir, "python.exe")) or not os.path.isdir(os.path.join(pydir, "PIL")):
        sys.exit("python.org's embeddable Python with Pillow unpacked into it is needed (--python; "
                 "docs/TOOLS.md: tools/toolchain/python-*-embed-amd64)")
    if "--toolchain" in argv:
        tc = os.path.abspath(argv[argv.index("--toolchain") + 1])
    else:
        tc = sorted(glob.glob(os.path.join(TOOLS, "toolchain", "llvm-mingw-*")))[-1]
    if os.path.exists(out):
        sys.exit(f"{out} exists: choose a new folder (nothing is overwritten)")
    setup = os.path.join(out, "setup")
    for f in glob.glob(os.path.join(REPO, "recomp", "*.py")):
        copy(f, os.path.join(setup, "recomp", os.path.basename(f)))
    for f in ["setup.py", "extract_disc.py", "extract_iso.py", "chd.py", "vu1gen.py", "game_info.py",
              "prompt_paste.py", "word_paste.py", "prompt_sheet.py", "bezel_bg.py", "png2tim2.py", "tim2png.py", "dat_extract.py"]:
        copy(os.path.join(TOOLS, f), os.path.join(setup, "tools", f))
    for f in ["code_patches.txt", "prompt_layout.json", "word_layout.json", "fonts/BIZUDPGothic-Bold.ttf"]:
        copy(os.path.join(REPO, "config", f), os.path.join(setup, "config", f))
    # the prompt styles (config/prompts/<style>.json and its sheet): only those whose
    # pictures may be shipped, i.e. with a <style>-LICENSE.txt
    prompts = os.path.join(REPO, "config", "prompts")
    for f in sorted(os.listdir(prompts)):
        if f.endswith("-LICENSE.txt"):
            style = f[:-len("-LICENSE.txt")]
            iset = json.load(open(os.path.join(prompts, style + ".json"), encoding="utf-8"))
            sheets = {iset["sheet"]} | {v["sheet"] for v in iset["icons"].values() if "sheet" in v}
            for g in [style + ".json", f] + sorted(sheets):
                copy(os.path.join(prompts, g), os.path.join(setup, "config", "prompts", g))
    copy_tree(os.path.join(REPO, "runtime", "include"), os.path.join(setup, "runtime", "include"))
    copy(os.path.join(REPO, "runtime", "src", "game_info.h"), os.path.join(setup, "runtime", "src", "game_info.h"))
    for f in glob.glob(os.path.join(REPO, "runtime", "src", "gs", "*.h")):
        copy(f, os.path.join(setup, "runtime", "src", "gs", os.path.basename(f)))
    for f in ["libep_runtime.a", "libep_gs.a", "libep_gs_v2.a", "libep_imgui.a"]:
        copy(os.path.join(build, f), os.path.join(setup, "lib", f))
    # the program icon (assets/ep_icon.ico, our own) as a resource object the setup links
    rc = os.path.join(setup, "lib", "icon.rc")
    with open(rc, "w") as f:
        f.write('1 ICON "%s"\n' % os.path.join(REPO, "assets", "ep_icon.ico").replace("\\", "/"))
    subprocess.run([os.path.join(tc, "bin", "x86_64-w64-mingw32-windres.exe"), rc, "-O", "coff",
                    "-o", os.path.join(setup, "lib", "icon.o")], check=True)
    os.remove(rc)
    toolchain(tc, os.path.join(setup, "toolchain"))
    copy_tree(os.path.abspath(pydir), os.path.join(setup, "python"))
    game = os.path.join(out, "game")
    os.makedirs(game)
    copy(os.path.join(build, "librashader.dll"), os.path.join(game, "librashader.dll"))
    copy(os.path.join(REPO, "licenses", "librashader.txt"), os.path.join(game, "librashader.txt"))
    # SDL3.dll: official release build (github.com/libsdl-org/SDL, SDL3-<v>-win32-x64.zip), zlib
    copy(os.path.join(build, "SDL3.dll"), os.path.join(game, "SDL3.dll"))
    # the shaders as the player's program will name them (a hash of the sources in libep_gs.a,
    # which the build's program links too)
    exe = os.path.join(build, info()["GAME_EXE"])
    if not os.path.isfile(exe) or os.path.getmtime(exe) < os.path.getmtime(os.path.join(build, "libep_gs.a")):
        sys.exit(f"{exe}: missing or older than libep_gs.a (build first)")
    r = subprocess.run([exe, "--compile-shaders", os.path.join(game, "shader_cache")])
    if r.returncode != 0:
        sys.exit(f"{r.returncode} GPU shaders do not compile (--compile-shaders)")
    subprocess.run([sys.executable, os.path.join(TOOLS, "shader_pack.py"), shaders,
                    os.path.join(REPO, "config", "shader_list.txt"), os.path.join(game, "shaders"),
                    "--overlay", os.path.join(REPO, "config", "shaders")], check=True)
    copy_tree(os.path.join(REPO, "config", "fonts"), os.path.join(game, "fonts"))   # [Video] text_font
    copy(os.path.join(REPO, "place_game_iso_here", "README.txt"), os.path.join(out, "place_game_iso_here", "README.txt"))
    copy(os.path.join(REPO, "recomplauncher.json"), os.path.join(out, "recomplauncher.json"))
    # the launcher players start (runtime/launcher; our own code, prebuilt)
    launcher = info()["GAME_LAUNCHER_EXE"]
    copy(os.path.join(build, "launcher", launcher), os.path.join(out, launcher))
    # licences of the third-party work (licenses/README.txt is the index): ours from the
    # repository, the tools' own from where they were taken
    lic = os.path.join(out, "licenses")
    pillow = glob.glob(os.path.join(pydir, "pillow-*.dist-info", "licenses", "LICENSE"))
    for src, name in [
            (os.path.join(REPO, "licenses", "README.txt"), "README.txt"),
            (os.path.join(REPO, "licenses", "librashader.txt"), "librashader.txt"),
            (os.path.join(REPO, "licenses", "librashader-MPL-2.0.txt"), "librashader-MPL-2.0.txt"),
            (os.path.join(REPO, "licenses", "pl_mpeg-MIT.txt"), "pl_mpeg-MIT.txt"),
            (os.path.join(REPO, "licenses", "SDL3-zlib.txt"), "SDL3-zlib.txt"),
            (os.path.join(REPO, "runtime", "third_party", "imgui", "LICENSE.txt"), "dear-imgui-MIT.txt"),
            (os.path.join(REPO, "config", "prompts", "xbox-LICENSE.txt"), "xbox-buttons-CC-BY-4.0.txt"),
            (os.path.join(REPO, "config", "prompts", "playstation-LICENSE.txt"), "ps4-buttons-CC-BY-4.0.txt"),
            (os.path.join(REPO, "config", "prompts", "nintendo-LICENSE.txt"), "switch-buttons-LICENSE.txt"),
            (os.path.join(REPO, "assets", "fonts", "PirataOne-OFL.txt"), "pirata-one-OFL.txt"),
            (os.path.join(tc, "LICENSE.TXT"), "llvm-mingw-LICENSE.txt"),
            (os.path.join(pydir, "LICENSE.txt"), "python-LICENSE.txt"),
            (pillow[0] if pillow else "", "pillow-LICENSE.txt")]:
        if not os.path.exists(src):
            sys.exit(f"licence file missing: {src or name}")
        copy(src, os.path.join(lic, name))
    size = sum(os.path.getsize(os.path.join(b, f)) for b, _, fs in os.walk(out) for f in fs)
    print(f"package in {out}: {size / 1048576:.0f} MB")


if __name__ == "__main__":
    main(sys.argv)
