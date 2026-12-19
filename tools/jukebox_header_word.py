#!/usr/bin/env python3
"""Draw the letter shapes of the Jukebox screen's header word: runtime/src/jukebox_header_word.h.

    python tools/jukebox_header_word.py [--word JUKEBOX] [--out runtime/src/jukebox_header_word.h]
    python tools/jukebox_header_word.py --word GALLERY --name galh --out runtime/src/gallery_header_word.h

--name: the prefix of the word's array and macros (galh_word, GALH_WORD_X ...); with a name
other than jbh only the word is written (the OPTIONS table is in jukebox_header_word.h).

The Jukebox screen copies the game's OPTIONS screen header (docs/SOUNDTRACK.md "Options
look"). The word OPTIONS is its own sprite there (/status/sys010.tm2, texels 0,192 248 x 40):
cream letters, an orange outline, a dark smoke around them. Its letters are close to Times
New Roman Bold (Windows' timesbd.ttf) at cap height 28.5, width x0.90, baseline 35.5, with
9.5 px between the letters' ink (fitted 2026-12-18, the best of 16 serif faces).

This writes, for each pixel of two pictures, the signed distance to the letter outline
(positive inside) and on which side of the nearest letter it lies (left/above or
right/below): for OPTIONS with its letters where the game has them, and for the new word.
Our own drawing, no game data. The port learns the style from the player's OPTIONS sprite
by these numbers (the colour and transparency for each distance, height and side) and
draws the new word with it (runtime/src/jukebox.c). Needs Pillow, numpy, scipy; run on
Windows.
"""
import argparse
import os

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy import ndimage as nd

FONT = r"C:\Windows\Fonts\timesbd.ttf"
CAP, XS, BASE, GAP, SSD = 28.5, 0.90, 35.5, 9.5, 4
H = 40
OPT_W = 248
OPT_CENTRES = [28.0, 63.5, 97.5, 127.0, 157.5, 195.0, 229.5]   # the game's letters (ink boxes)
OPT_INK = (14, 239)                                            # the game's word: first and last ink column
OPT_X, OPT_Y = 193, 26                                         # where the game draws it (640 x 448 screen)
WORD_W = 300


def font():
    f0 = ImageFont.truetype(FONT, 400)
    capf = -f0.getbbox("H", anchor="ls")[1]
    return ImageFont.truetype(FONT, int(round(CAP / capf * 400 * SSD)))


def mask(word, w, centres=None):
    """the letters drawn SSD times finer: a bool array (H*SSD, w*SSD)"""
    f = font()
    gl = []
    for ch in word:
        b = f.getbbox(ch, anchor="ls")
        g = Image.new("L", (b[2] - b[0] + 16, H * SSD), 0)
        ImageDraw.Draw(g).text((8 - b[0], BASE * SSD), ch, font=f, fill=255, anchor="ls")
        g = g.resize((max(1, int(round(g.width * XS))), H * SSD), Image.BILINEAR)
        cols = np.where(np.asarray(g).max(0) > 127)[0]
        gl.append((g, cols[0], cols[-1] + 1))
    if centres is None:                     # laid with the game's gaps, centred in the picture
        inks = [(e - s) / SSD for g, s, e in gl]
        x = w / 2 - (sum(inks) + GAP * (len(word) - 1)) / 2
        centres = []
        for k in inks:
            centres.append(x + k / 2)
            x += k + GAP
    canvas = Image.new("L", (w * SSD, H * SSD), 0)
    for (g, s, e), c in zip(gl, centres):
        canvas.paste(g, (int(round(c * SSD - (s + e) / 2)), 0), g)
    return np.asarray(canvas) > 127


def features(m, w):
    """per pixel: (round(distance * 16) * 2) | side"""
    din = nd.distance_transform_edt(m)
    dout, idx = nd.distance_transform_edt(~m, return_indices=True)
    d = (din - dout).reshape(H, SSD, w, SSD).mean((1, 3)) / SSD
    yy, xx = np.mgrid[0:H * SSD, 0:w * SSD]
    vx = (xx - idx[1]).reshape(H, SSD, w, SSD).mean((1, 3))
    vy = (yy - idx[0]).reshape(H, SSD, w, SSD).mean((1, 3))
    side = ((vx + 0.6 * vy) > 0).astype(np.int32)
    q = np.clip(np.round(d * 16), -16000, 16000).astype(np.int32)
    return q * 2 + side


def c_array(name, v):
    rows = []
    for r in v:
        rows.append("    {" + ",".join(str(int(x)) for x in r) + "},")
    return "static const int16_t %s[%d][%d] = {\n%s\n};\n" % (name, v.shape[0], v.shape[1], "\n".join(rows))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--word", default="JUKEBOX")
    ap.add_argument("--name", default="jbh")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "runtime", "src",
                                                  "jukebox_header_word.h"))
    a = ap.parse_args()
    opt = features(mask("OPTIONS", OPT_W, OPT_CENTRES), OPT_W)
    word = features(mask(a.word, WORD_W), WORD_W)
    # the new word centred where the game's word is centred
    word_x = OPT_X + (OPT_INK[0] + OPT_INK[1] + 1) / 2 - WORD_W / 2
    N, n = a.name.upper(), a.name
    with open(a.out, "w", newline="\n") as f:
        f.write("/* Made by tools/jukebox_header_word.py (word %s): the letter shapes of a header word\n"
                " * in the OPTIONS lettering, our own drawing (Times New Roman Bold), no game data. Each\n"
                " * value: (signed distance to the letter outline x 16, positive inside) x 2 + side (0:\n"
                " * left of / above the nearest letter, 1: right / below). */\n" % a.word)
        if n == "jbh":
            f.write("#define JBH_H %d\n#define JBH_OPT_W %d\n" % (H, OPT_W))
            f.write("#define JBH_CAP %.2ff\n#define JBH_BASE %.2ff\n" % (CAP, BASE))
            f.write("#define JBH_OPT_TX 0\n#define JBH_OPT_TY 192   /* the OPTIONS sprite in sys010 */\n")
        f.write("#define %s_WORD_W %d\n" % (N, WORD_W))
        f.write("#define %s_WORD_X %.2ff   /* where the word is drawn (640 x 448 screen) */\n" % (N, word_x))
        f.write("#define %s_WORD_Y %d\n" % (N, OPT_Y))
        if n == "jbh":
            f.write(c_array("jbh_opt", opt))
        f.write(c_array("%s_word" % n, word))
    print("wrote", os.path.normpath(a.out), "word x", word_x)


if __name__ == "__main__":
    main()
