#!/usr/bin/env python3
"""Background pictures made from the game's own art, for [Video] background.

    python tools/bezel_bg.py <DATA dir> <shaders dir> --all
    python tools/bezel_bg.py <DATA dir> <shaders dir> --style scene --picture ev002
    python tools/bezel_bg.py <DATA dir> <shaders dir> --style wall|lace|art [--colour gold|blue]
                             [--picture ga037] [--name NAME] [--preset] [--base PRESET]

The game draws [Video] background around its picture (settings menu, Shader page:
Background, with live Brightness and Blur), and swaps it into Mega Bezel presets as
their BackgroundImage (shaders.c). This makes those pictures from the player's own
disc files, into <shaders dir>/eternal-poison/backgrounds/<name>.png (game art: made on
the player's machine, never shipped). --all makes the standard set: the wall and the
owner's scene picks (SCENES below).

Styles:
  scene a picture the game shows by name (DMAP: story scene backdrops /dmap/ev/evNNN.tm2,
        battle-map skies such as /dmap/map/02/0020/m020020sky02b.tm2): scaled with
        Lanczos to fill 1920x1080 (the 640x448 sources gain nothing above that; the
        game's Blur and Brightness do the rest live). Transparent parts on black.
  wall  the menus' stone wall with the round gold ornament (STATUS /status/sbg000.tm2),
        mirrored so the ornament sits at both sides, where the bezel leaves the background
        visible (the owner's pick, 2026-12-08). 3840x2160.
  lace  the gold lace border of the title screen (DMAP /dmap/title/tit_bg00.tm2, its top
        edge) turned on its side: a strip down each side of the screen, points towards the
        TV, on the title's near-black (owner's idea, 2026-12-08; not kept). Made
        as a shape (the lace's brightness scaled up smoothly, then cut at a level) filled
        with one colour, so it has sharp edges at 4K and no seams from the source's
        lighting. --colour gold (the lace's own) or blue (the dialog boxes' teal)
  art   a picture of the gallery (DMAP /dmap/gallery/gaNNN.tm2; 640x448 with a parchment
        frame): the art inside the frame, blurred, darkened and vignetted. Tried with ga037
        and ga030: the TV covers most of it and most pages are sketches on white (owner,
        2026-12-08/09); the scene backdrops replaced it.

--preset also writes mega-bezel-<name>.slangp (<base> with BackgroundImage = the picture);
not needed any more: the game puts [Video] background into any Mega Bezel preset itself.

<DATA dir>: the game's DATA folder (e.g. dist/data/DATA). <shaders dir>: the shaders folder
next to the program (e.g. dist/shaders). Needs Pillow.
"""
import argparse
import os
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import dat_extract  # noqa: E402
from tim2png import decode  # noqa: E402

W, H = 3840, 2160
DEFAULT_BASE = "../bezel/Mega_Bezel/Presets/MBZ__0__SMOOTH-ADV.slangp"
# the owner's picks (2026-12-09) from the scene backdrops and the battle-map skies
SCENES = ["ev000", "ev001", "ev002", "ev004", "ev102b", "ev103", "ev109", "ev113", "m020020sky02b"]


def load_texture(data_dir, archive, path):
    hed = open(os.path.join(data_dir, archive + ".HED"), "rb").read()
    paths = dat_extract.read_paths(hed, archive)
    for k, name, off, size, _ in dat_extract.read_index(hed):
        if paths.get(k) == path:
            with open(os.path.join(data_dir, archive + ".DAT"), "rb") as f:
                f.seek(off)
                return decode(f.read(size))[0].convert("RGBA")
    raise SystemExit(f"{path} not found in {archive}.DAT")


def find_texture(data_dir, name):
    """A DMAP texture by its file name (ev002, m020020sky02b): the first path ending so."""
    hed = open(os.path.join(data_dir, "DMAP.HED"), "rb").read()
    for p in sorted(dat_extract.read_paths(hed, "DMAP").values()):
        if p.lower().endswith("/" + name.lower() + ".tm2"):
            return load_texture(data_dir, "DMAP", p)
    raise SystemExit(f"no picture called {name} in DMAP.DAT")


def art_box(im):
    """The art inside a gallery picture's parchment frame: the rows and columns
    where at least half the pixels are darker than parchment; a fixed frame inset
    when the art is light (a sketch on white paper)."""
    g = im.convert("L")
    w, h = g.size
    px = g.load()
    cols = [x for x in range(w) if sum(px[x, y] < 100 for y in range(0, h, 2)) > h / 4]
    rows = [y for y in range(h) if sum(px[x, y] < 100 for x in range(0, w, 2)) > w / 4]
    if len(cols) < w // 4 or len(rows) < h // 4:
        return (72, 62, 568, 384)
    return (cols[0] + 3, rows[0] + 3, cols[-1] - 2, rows[-1] - 2)


def cover(im, w, h):
    """Scaled to fill w x h, centred, the overflow cut."""
    s = max(w / im.width, h / im.height)
    im = im.resize((round(im.width * s), round(im.height * s)), Image.LANCZOS)
    x, y = (im.width - w) // 2, (im.height - h) // 2
    return im.crop((x, y, x + w, y + h))


def vignette(w, h, strength):
    """L mask: 255 in the middle, falling towards the corners."""
    small = Image.new("L", (256, 144), 0)
    d = ImageDraw.Draw(small)
    for i in range(72):
        v = round(255 * (1 - strength * (1 - i / 71) ** 2))
        d.ellipse((i * 1.6 - 60, i - 40, 256 - i * 1.6 + 60, 144 - i + 40), fill=v)
    return small.resize((w, h), Image.BICUBIC).filter(ImageFilter.GaussianBlur(40))


def style_scene(data_dir, name):
    im = find_texture(data_dir, name)
    flat = Image.new("RGBA", im.size, (0, 0, 0, 255))
    flat.alpha_composite(im)
    return cover(flat.convert("RGB"), 1920, 1080)


def style_art(data_dir, picture, brightness, blur):
    im = load_texture(data_dir, "DMAP", f"/dmap/gallery/{picture}.tm2").convert("RGB")
    im = im.crop(art_box(im))
    bg = cover(im, W, H).filter(ImageFilter.GaussianBlur(blur))
    bg = bg.point(lambda v: round(v * brightness))
    return ImageChops.multiply(bg, Image.merge("RGB", [vignette(W, H, 0.6)] * 3))


def style_wall(data_dir, brightness):
    im = load_texture(data_dir, "STATUS", "/status/sbg000.tm2")
    a = im.getchannel("A").point(lambda v: 255 if v > 200 else 0)
    im = im.convert("RGB").crop(a.getbbox() or (0, 0, im.width, im.height))
    # the ornament is on the left: the left half, scaled to the screen's height, and
    # its mirror on the right; the middle (behind the TV) filled from the plain wall
    half = cover(im.crop((0, 0, im.width // 2, im.height)), W // 2, H)
    bg = Image.new("RGB", (W, H))
    bg.paste(half, (0, 0))
    bg.paste(half.transpose(Image.FLIP_LEFT_RIGHT), (W // 2, 0))
    bg = bg.filter(ImageFilter.GaussianBlur(2))
    bg = bg.point(lambda v: min(255, round(v * brightness)))
    return ImageChops.multiply(bg, Image.merge("RGB", [vignette(W, H, 0.45)] * 3))


LACE_COLOURS = {"gold": ((64, 50, 34), (10, 9, 8)), "blue": ((34, 78, 92), (6, 10, 12))}


def style_lace(data_dir, colour, brightness, scale=8):
    im = load_texture(data_dir, "DMAP", "/dmap/title/tit_bg00.tm2").convert("RGB")
    # the top edge's lace repeats every ~63.5 texture pixels (the art was scaled once):
    # two repeats from its clean right part (no characters over it), resampled to 128
    lum = im.crop((320, 0, 447, 44)).resize((128, 44), Image.LANCZOS).convert("L")
    big = lum.resize((128 * scale, 44 * scale), Image.BICUBIC).filter(ImageFilter.GaussianBlur(scale * 0.35))
    mask = big.point(lambda v: 0 if v <= 34 else 255 if v >= 52 else round(255 * (v - 34) / 18))
    fg, back = LACE_COLOURS[colour]
    fg = tuple(min(255, round(c * brightness)) for c in fg)
    band = Image.composite(Image.new("RGB", mask.size, fg), Image.new("RGB", mask.size, back), mask)
    # on its side: the outer edge (the strip's top) against the screen's edge, the points
    # towards the TV; repeated down the screen; the right side its mirror
    left = band.transpose(Image.ROTATE_90)
    bg = Image.new("RGB", (W, H), back)
    for y in range(0, H, left.height):
        bg.paste(left, (0, y))
        bg.paste(left.transpose(Image.FLIP_LEFT_RIGHT), (W - left.width, y))
    return ImageChops.multiply(bg, Image.merge("RGB", [vignette(W, H, 0.3)] * 3))


def write(shaders, name, bg, preset, base, what):
    out_dir = os.path.join(shaders, "eternal-poison")
    os.makedirs(os.path.join(out_dir, "backgrounds"), exist_ok=True)
    png = os.path.join(out_dir, "backgrounds", name + ".png")
    bg.save(png)
    print(png)
    if preset:
        if not os.path.exists(os.path.normpath(os.path.join(out_dir, base))):
            print(f"warning: {base} not found next to {out_dir}")
        path = os.path.join(out_dir, f"mega-bezel-{name}.slangp")
        with open(path, "w", newline="\n") as f:
            f.write(f"# Made by tools/bezel_bg.py: {base} with the background from the game's own art\n"
                    f"# ({what}). shader_area = window.\n"
                    f'#reference "{base}"\n'
                    f'BackgroundImage = "backgrounds/{name}.png"\n')
        print(path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("data")
    ap.add_argument("shaders")
    ap.add_argument("--all", action="store_true", help="the standard set: the wall and the scene picks")
    ap.add_argument("--style", choices=("wall", "scene", "lace", "art"), default="wall")
    ap.add_argument("--colour", choices=tuple(LACE_COLOURS), default="gold", help="lace: its colour")
    ap.add_argument("--picture", default="", help="scene: a game picture's name (ev002); art: ga001-ga103")
    ap.add_argument("--name", default="", help="output name (default: wall, lace-<colour> or the picture)")
    ap.add_argument("--preset", action="store_true", help="also write a Mega Bezel preset using it")
    ap.add_argument("--base", default=DEFAULT_BASE, help="--preset: the Mega Bezel preset, relative to "
                    "<shaders>/eternal-poison")
    ap.add_argument("--brightness", type=float, default=0.0, help="0-2 (default: art 0.55, wall 1.1, lace 1)")
    ap.add_argument("--blur", type=float, default=28, help="art: blur radius in 4K pixels")
    a = ap.parse_args()

    if a.all:
        write(a.shaders, "wall", style_wall(a.data, 1.1), a.preset, a.base, "wall")
        for n in SCENES:
            write(a.shaders, n, style_scene(a.data, n), a.preset, a.base, "scene " + n)
        return
    if a.style == "scene":
        if not a.picture:
            raise SystemExit("--style scene needs --picture (e.g. ev002)")
        write(a.shaders, a.name or a.picture, style_scene(a.data, a.picture), a.preset, a.base, "scene " + a.picture)
    elif a.style == "art":
        p = a.picture or "ga037"
        write(a.shaders, a.name or p, style_art(a.data, p, a.brightness or 0.55, a.blur), a.preset, a.base, "art " + p)
    elif a.style == "lace":
        write(a.shaders, a.name or "lace-" + a.colour, style_lace(a.data, a.colour, a.brightness or 1.0), a.preset,
              a.base, "lace " + a.colour)
    else:
        write(a.shaders, a.name or "wall", style_wall(a.data, a.brightness or 1.1), a.preset, a.base, "wall")


if __name__ == "__main__":
    main()
