#!/usr/bin/env python3
"""Backgrounds for bezel shaders (Mega Bezel) made from the game's own art.

    python tools/bezel_bg.py <DATA dir> <shaders dir> [--style wall|lace|art] [--colour gold|blue]
                             [--picture ga037] [--name NAME] [--base PRESET] [--brightness 0.55] [--blur 28]

Mega Bezel draws a picture behind its TV (by default a carbon-fibre texture,
BackgroundImage in its presets). This takes art from the player's own disc
files, makes a 3840x2160 background of it and writes, in <shaders dir>/eternal-poison:
    backgrounds/<name>.png         the picture (game art: made on the player's machine, never shipped)
    mega-bezel-<name>.slangp       a preset: <base> with BackgroundImage = that picture
Pick the preset in the settings menu (Shader). Everything else of the base preset
is unchanged (and can be tuned on the Shader page).

Styles:
  wall  (default) the menus' stone wall with the round gold ornament (STATUS /status/sbg000.tm2),
        mirrored so the ornament sits at both sides, where the bezel leaves the background
        visible (the owner's pick, 2026-12-08)
  lace  the gold lace border of the title screen (DMAP /dmap/title/tit_bg00.tm2, its top
        edge) turned on its side: a strip down each side of the screen, points towards the
        TV, on the title's near-black (owner's idea, 2026-12-08). Made
        as a shape (the lace's brightness scaled up smoothly, then cut at a level) filled
        with one colour, so it has sharp edges at 4K and no seams from the source's
        lighting. --colour gold (the lace's own) or blue (the dialog boxes' teal)
  art   a picture of the gallery (DMAP /dmap/gallery/gaNNN.tm2, the art book unlocked in
        the game; 640x448 with a parchment frame): the art inside the frame, filling the
        screen, blurred, darkened and vignetted so the lit TV stands out (the source is
        small; blurred, its softness does not show). Tried with ga037 and ga030: the TV
        covers most of the picture, too little shows to be worth it (owner, 2026-12-08)

<DATA dir>: the game's DATA folder (e.g. dist/data/DATA). <shaders dir>: the shaders folder
next to the program (e.g. dist/shaders). Needs Pillow. Game data never leaves the player's
machine: the output stays in their shaders folder (git-ignored here: dist/).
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


def load_texture(data_dir, archive, path):
    hed = open(os.path.join(data_dir, archive + ".HED"), "rb").read()
    paths = dat_extract.read_paths(hed, archive)
    for k, name, off, size, _ in dat_extract.read_index(hed):
        if paths.get(k) == path:
            with open(os.path.join(data_dir, archive + ".DAT"), "rb") as f:
                f.seek(off)
                return decode(f.read(size))[0].convert("RGBA")
    raise SystemExit(f"{path} not found in {archive}.DAT")


def art_box(im):
    """The art inside a gallery picture's parchment frame: the rows and columns
    where at least half the pixels are darker than parchment. None when the
    art is light (a sketch on white paper): then a fixed frame inset."""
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


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("data")
    ap.add_argument("shaders")
    ap.add_argument("--style", choices=("wall", "lace", "art"), default="wall")
    ap.add_argument("--colour", choices=tuple(LACE_COLOURS), default="gold", help="lace: its colour")
    ap.add_argument("--picture", default="ga037", help="gallery picture for --style art (ga001-ga103)")
    ap.add_argument("--name", default="", help="output name (default: wall, lace-<colour> or the picture)")
    ap.add_argument("--base", default=DEFAULT_BASE, help="Mega Bezel preset to use, relative to "
                    "<shaders>/eternal-poison")
    ap.add_argument("--brightness", type=float, default=0.0, help="0-2 (default: art 0.55, wall 1.1, lace 1)")
    ap.add_argument("--blur", type=float, default=28, help="art: blur radius in 4K pixels")
    a = ap.parse_args()

    if a.style == "art":
        bg = style_art(a.data, a.picture, a.brightness or 0.55, a.blur)
        name = a.name or a.picture
    elif a.style == "lace":
        bg = style_lace(a.data, a.colour, a.brightness or 1.0)
        name = a.name or "lace-" + a.colour
    else:
        bg = style_wall(a.data, a.brightness or 1.1)
        name = a.name or "wall"
    out_dir = os.path.join(a.shaders, "eternal-poison")
    os.makedirs(os.path.join(out_dir, "backgrounds"), exist_ok=True)
    png = os.path.join(out_dir, "backgrounds", name + ".png")
    bg.save(png)
    if not os.path.exists(os.path.normpath(os.path.join(out_dir, a.base))):
        print(f"warning: {a.base} not found next to {out_dir}")
    preset = os.path.join(out_dir, f"mega-bezel-{name}.slangp")
    with open(preset, "w", newline="\n") as f:
        f.write(f'# Made by tools/bezel_bg.py: {a.base} with the background from the game\'s own art\n'
                f'# ({a.style}{" " + a.picture if a.style == "art" else " " + a.colour if a.style == "lace" else ""}). shader_area = window.\n'
                f'#reference "{a.base}"\n'
                f'BackgroundImage = "backgrounds/{name}.png"\n')
    print(f"{png}\n{preset}")


if __name__ == "__main__":
    main()
