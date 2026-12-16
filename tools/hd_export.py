#!/usr/bin/env python3
"""The game's own textures as PNGs, named as the port looks for larger ones (docs/HIGH_RESOLUTION.md 4.11).

    python tools/hd_export.py <DATA dir> <out dir> [texture or pattern ...] [--list]

Without names: the 2D backgrounds and large pictures (DEFAULT below). Names are game paths, *
allowed, the first / not needed: dmap/ev/ev000.tm2, "dmap/ev/ev*.tm2". Writes <out>/<game path>.png. Enlarge a picture
by any factor, keep its name, folders and proportions, put it in mods/hd/ beside the game's
program: it is drawn in place of the game's at 2x and up. --list: only the names and sizes.

The pictures are the game's, made from the player's own disc: for private use, never shipped.
Needs Pillow."""
import fnmatch
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from prompt_paste import find_files  # noqa: E402
from tim2png import decode  # noqa: E402

DEFAULT = ["/dmap/title/tit_bg00.tm2", "/dmap/ev/ev*.tm2", "/dmap/ev/bs*.tm2", "/dmap/gallery/*.tm2", "/status/sbg*.tm2"]


def main(argv):
    names = [a for a in argv[1:] if not a.startswith("--")]
    if len(names) < 2:
        sys.exit(__doc__)
    data, out, want = names[0], names[1], ["/" + n.lower().lstrip("/") for n in names[2:]] or DEFAULT
    n = 0
    for gpath, (dat, off, size) in sorted(find_files(data).items()):
        if not gpath.endswith(".tm2") or not any(fnmatch.fnmatch(gpath, w) for w in want):
            continue
        with open(dat, "rb") as f:
            f.seek(off)
            raw = f.read(size)
        try:
            pic = decode(raw)[0].convert("RGBA")
        except Exception as e:                  # an empty or unusual file: the rest still counts
            print(f"{gpath}: skipped ({e})")
            continue
        n += 1
        if "--list" in argv:
            print(f"{gpath} {pic.width}x{pic.height}")
            continue
        if pic.getchannel("A").getextrema()[0] == 255:
            pic = pic.convert("RGB")
        to = os.path.join(out, *gpath.strip("/").split("/"))[:-4] + ".png"
        os.makedirs(os.path.dirname(to), exist_ok=True)
        pic.save(to)
    print(f"{n} pictures")
    return 0 if n else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
