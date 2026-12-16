#!/usr/bin/env python3
"""Words and numbers painted into the game's textures, drawn again with a font for the
renderer at an internal resolution above 1 (docs/HIGH_RESOLUTION.md 4.10).

    python tools/word_paste.py <word layout.json> <DATA dir> <mods dir> [--sheet PNG]

Writes <mods dir>/words/sharp.bin (prompt_paste.py write_sharp()): the words of the game's
own textures. prompt_paste.py --words adds the same words to each prompt style's file, for
the textures that hold both. Made from the player's own textures: never shipped. At the
game's own resolution nothing changes.

word layout.json (per game, config/word_layout.json):
    {"font": "fonts/X.ttf" (next to the layout),
     "looks": {"bar": {"face": [r, g, b], "edge": [r, g, b], "width": 1.7, "soft": 0.4,
                       "alpha": 1.0, "slant": 0.0, "erase": "clear"}, ...},
     "textures": {"/status/x.tm2": [{"text": "OK", "rect": [x, y, w, h], "look": "bar"}, ...]}}
  rect:  texels that hold the word with its outline and nothing else
  row:   instead of text: one character per rectangle, "step" texels apart; they share
         their height
  fit:   "width" (default): as wide as the painted word, narrowed to fit or spaced out;
         "centre" (default for a row): the font's own proportions, centred on the old one
  lines: optional [top, base line] in texels (else measured: top and bottom of the painted
         word; needed when letters reach below the line)
  of:    the character whose top and bottom stand on those lines (default H)
  look:  face and edge colour, the edge's width and softness in texels and its opacity,
         slant (texels to the right per texel up); erase: "clear" = the texels around the
         word are transparent, "glow" = a faint background: filled from around the word
"""
import argparse
import json
import math
import os
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

FINE = 4        # drawn this much larger than the stored picture, then averaged


def load_layout(path):
    lay = json.load(open(path, encoding="utf-8"))
    lay["font"] = ImageFont.truetype(os.path.join(os.path.dirname(os.path.abspath(path)), lay["font"]), 400)
    out = {}
    for gpath, words in lay["textures"].items():
        one = []
        for n, w in enumerate(words):
            if "row" not in w:
                one.append(dict(w))
                continue
            x, y, rw, rh = w["rect"]
            for i, c in enumerate(w["row"]):
                q = {k: v for k, v in w.items() if k != "row"}
                q.update(text=c, rect=[x + i * w["step"], y, rw, rh], group=n)
                q.setdefault("fit", "centre")
                one.append(q)
        out[gpath.lower()] = one
    lay["textures"] = out
    return lay


def extents(pic, rect, look):
    """the painted letters' box in texels within the rectangle, to a part of a texel: how much
    of each texel is face rather than edge, from its colour; a row or column at the end counts
    by its strongest texel"""
    x, y, w, h = rect
    px = pic.load()
    f, e = look["face"], look["edge"]
    d = [a - b for a, b in zip(f, e)]
    dd = sum(v * v for v in d)
    cols, rows = [0.0] * w, [0.0] * h
    for j in range(h):
        for i in range(w):
            p = px[x + i, y + j]
            c = max(0.0, min(1.0, sum((p[k] - e[k]) * d[k] for k in range(3)) / dd)) * p[3] / 255
            cols[i] = max(cols[i], c)
            rows[j] = max(rows[j], c)

    def ends(p):
        top = max(p)
        on = [i for i, v in enumerate(p) if v > 0.25 * top]
        return on[0] + 1 - min(1, p[on[0]] / top), on[-1] + min(1, p[on[-1]] / top)
    return ends(cols) + ends(rows)


def letters(font, text, track):
    """the text as a mask at the font's size, `track` pixels more between letters; the box is
    the ink's width and the line's height (above the base line, below it)"""
    asc, desc = font.getmetrics()
    desc += 200                             # letters reach further down than the font says
    w = int(font.getlength(text) + max(0, track) * len(text)) + 400
    m = Image.new("L", (w, asc + desc), 0)
    dr = ImageDraw.Draw(m)
    for i, c in enumerate(text):            # kerning kept: the width up to this letter
        dr.text((100 + font.getlength(text[:i + 1]) - font.getlength(c) + i * track, 0), c, font=font, fill=255)
    l, _, r, _ = m.getbbox()
    return m.crop((l, 0, r, asc + desc))


def draw_word(size, word, look, box, font, k):
    """the word's layer, k times the size (w, h) of its rectangle, transparent around it"""
    x0, x1, top, base = box
    u = k * FINE
    _, rt, _, rb = font.getbbox(word.get("of", "H"))
    sy = (base - top) * u / (rb - rt)
    slant = look.get("slant", 0.0)
    m = letters(font, word["text"], 0)
    lean = slant * (base - top) * u
    want = max(1.0, (x1 - x0) * u - lean)
    if word.get("fit") == "centre":
        sx = sy
        if m.width * sx > want * 1.12:      # a wide letter in a narrow cell
            sx = want * 1.12 / m.width
    else:
        sx = want / m.width
        n = len(word["text"])
        if sx > sy * 1.04 and n > 1:        # wider than the font: space between the letters
            sx = sy * 1.04
            m = letters(font, word["text"], (want / sx - m.width) / (n - 1))
            sx = want / m.width
    W, H = max(1, round(m.width * sx)), max(1, round(m.height * sy))
    m = m.resize((W, H), Image.BOX)
    line = base * u                         # the base line in the layer
    left = (x0 + x1) / 2 * u - (W + lean) / 2
    up = line - rb * sy                     # the mask's top
    full = Image.new("L", (size[0] * u, size[1] * u), 0)
    full.paste(m, (round(left), round(up)))
    if slant:                               # leaning around the base line
        full = full.transform(full.size, Image.AFFINE, (1, slant, -slant * line, 0, 1, 0), Image.BICUBIC)
    edge = full
    r = look.get("width", 0) * u
    if r:
        for ring in (r, r / 2):
            for a in range(32):
                t = a * math.pi / 16
                dx, dy = round(ring * math.cos(t)), round(ring * math.sin(t))
                moved = Image.new("L", full.size, 0)
                moved.paste(full, (dx, dy))
                edge = ImageChops.lighter(edge, moved)
    out = (size[0] * k, size[1] * k)
    face = full.resize(out, Image.BOX)
    layer = Image.new("RGBA", out, tuple(look["edge"]) + (0,))
    if r:
        edge = edge.resize(out, Image.BOX).filter(ImageFilter.GaussianBlur(look.get("soft", 0.3) * k))
        layer.putalpha(edge.point([round(v * look.get("alpha", 1.0)) for v in range(256)]))
    top_layer = Image.new("RGBA", out, tuple(look["face"]) + (0,))
    top_layer.putalpha(face)
    layer.alpha_composite(top_layer)
    return layer


def word_places(pic, lay, gpath, k):
    """the words of one texture (RGBA picture) -> [(rectangle, picture k times larger), ...]"""
    from prompt_paste import erase_outline
    words = lay["textures"].get(gpath.lower(), [])
    boxes = []
    for w in words:
        look = lay["looks"][w["look"]]
        x0, x1, y0, y1 = extents(pic, w["rect"], look)
        if "lines" in w:
            y0, y1 = (v - w["rect"][1] for v in w["lines"])
        boxes.append([x0, x1, y0, y1])
    for g in {w["group"] for w in words if "group" in w}:
        of = [b for w, b in zip(words, boxes) if w.get("group") == g]
        for e in (2, 3):
            mid = sorted(b[e] for b in of)[len(of) // 2]
            for b in of:
                b[e] = mid
    out = []
    for w, b in zip(words, boxes):
        look = lay["looks"][w["look"]]
        x, y, rw, rh = w["rect"]
        if look.get("erase", "clear") == "glow":
            base = pic.copy()
            erase_outline(base, x, y, rw, rh, 0)
            big = base.crop((x, y, x + rw, y + rh)).convert("RGBa").resize((rw * k, rh * k), Image.BILINEAR).convert("RGBA")
        else:
            big = Image.new("RGBA", (rw * k, rh * k), tuple(look["edge"]) + (0,))
        big.alpha_composite(draw_word((rw, rh), w, look, b, lay["font"], k))
        out.append(((x, y, rw, rh), big))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("layout")
    ap.add_argument("data")
    ap.add_argument("mods")
    ap.add_argument("--sheet", default="", help="also write <this folder>/<texture>.png to look at")
    a = ap.parse_args()
    from prompt_paste import SHARP, decode, find_files, write_sharp
    lay = load_layout(a.layout)
    files = find_files(a.data)
    sheets = []
    for gpath in lay["textures"]:
        if gpath not in files:
            print(f"{gpath}: not in the archives, skipped")
            continue
        dat, off, size = files[gpath]
        with open(dat, "rb") as f:
            f.seek(off)
            orig = f.read(size)
        pic = decode(orig)[0].convert("RGBA")
        places = word_places(pic, lay, gpath, SHARP)
        sheets.append((orig, places))
        if a.sheet:
            big = pic.convert("RGBa").resize((pic.width * SHARP, pic.height * SHARP), Image.BILINEAR).convert("RGBA")
            for (x, y, _, _), im in places:
                big.paste(im, (x * SHARP, y * SHARP))
            bg = Image.new("RGBA", big.size, (70, 60, 50, 255))
            bg.alpha_composite(big)
            os.makedirs(a.sheet, exist_ok=True)
            bg.save(os.path.join(a.sheet, gpath.strip("/").replace("/", "_") + ".png"))
    os.makedirs(os.path.join(a.mods, "words"), exist_ok=True)
    n = write_sharp(os.path.join(a.mods, "words", "sharp.bin"), sheets)
    print(f"words/sharp.bin: {n} words at {SHARP}x")


if __name__ == "__main__":
    main()
