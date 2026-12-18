#!/usr/bin/env python3
"""Draw the word of the Jukebox title ribbon: runtime/src/jukebox_word.h.

    python tools/jukebox_word.py [--word Jukebox] [--out runtime/src/jukebox_word.h]

The title menu's ribbons (/dmap/title/tit_tx01.tm2) are written in a Times-like face. The
lettering of a new ribbon is drawn here in Times New Roman (Windows' times.ttf) with the
size, width, spacing and baseline fitted to the game's own five words (2026-12-18, docs/
SOUNDTRACK.md "Drawing the ribbon"), and centred where the game centres its words. The
output is only the letters' coverage (0-255, 250 x 30, the ribbon's band): our own
drawing, no game data. The port lays it over the bar it rebuilds from the player's disc
and adds the glow (runtime/src/jukebox.c). Needs Pillow; run on Windows.
"""
import argparse
import os

from PIL import Image, ImageDraw, ImageFont

FONT = r"C:\Windows\Fonts\times.ttf"
W, H, SS = 250, 30, 8                       # the band, and the supersampling
SIZE, XSCALE, TRACK, BASE = 21.7109, 1.01389, 4.02878, 20.1474   # the fit
CENTRE = 114.2                              # the game's words' mean ink centre (columns)


def render(word, x0):
    """coverage 0..1, rows of W values"""
    f = ImageFont.truetype(FONT, int(round(SIZE * SS)))
    canvas = Image.new("L", (W * SS, H * SS), 0)
    x = x0
    for ch in word:
        g = Image.new("L", (int(f.getlength(ch)) + 8 * SS, H * SS), 0)
        ImageDraw.Draw(g).text((4 * SS, BASE * SS), ch, font=f, fill=255, anchor="ls")
        g = g.resize((max(1, int(round(g.width * XSCALE))), H * SS), Image.BILINEAR)
        canvas.paste(g, (int(round((x - 4 * XSCALE) * SS)), 0), g)
        x += f.getlength(ch) / SS * XSCALE + TRACK
    px = canvas.load()
    out = []
    for y in range(H):
        row = []
        for x in range(W):
            s = 0
            for yy in range(y * SS, y * SS + SS):
                for xx in range(x * SS, x * SS + SS):
                    s += px[xx, yy]
            row.append(s / (SS * SS * 255))
        out.append(row)
    return out


def ink_centre(c):
    cols = [x for x in range(W) if max(c[y][x] for y in range(H)) > 0.3]
    return (cols[0] + cols[-1]) / 2


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--word", default="Jukebox")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "runtime", "src", "jukebox_word.h"))
    a = ap.parse_args()
    # drawn once to find its ink centre (from x 40: nothing cut at the edge), then again
    # in place (to 1/8 px)
    x0 = 40.0 + CENTRE - ink_centre(render(a.word, 40.0))
    c = render(a.word, x0)
    lines = ["/* The word on the Jukebox title ribbon: its letters' coverage (0-255), %d x %d, the" % (W, H),
             " * ribbon's band from 3 rows above its top. Made by tools/jukebox_word.py (Times New",
             " * Roman, fitted to the game's own words); our own drawing, no game data. */",
             "#define JUKEBOX_WORD_W %d" % W, "#define JUKEBOX_WORD_H %d" % H,
             "static const unsigned char k_jukebox_word[JUKEBOX_WORD_H][JUKEBOX_WORD_W] = {"]
    for row in c:
        vals = [min(255, max(0, int(round(v * 255)))) for v in row]
        body = ",".join(str(v) for v in vals)
        lines.append("    {" + body + "},")
    lines.append("};")
    with open(a.out, "w", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print("%s: \"%s\", ink centre %.2f" % (a.out, a.word, ink_centre(c)))


if __name__ == "__main__":
    main()
