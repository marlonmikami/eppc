#!/usr/bin/env python3
"""Paste button-prompt icons into the game's own textures, as replacement files.

    python tools/prompt_paste.py <layout.json> <icon set.json> <DATA dir> <mods dir> [--work DIR]

For each texture in the layout: take the player's copy from the disc archives,
paste the icons at the listed rectangles, convert back to TIM2 (png2tim2.py)
and write it as <mods dir>/<game path>. Give dist/mods/prompts as the mods dir:
the runtime loads mods/prompts/<game path> instead of the archive copy while
[Video] button_prompts is xbox, or auto with an Xbox controller (mods/prompts_playstation
and mods/prompts_nintendo the same for those styles; else the game's own prompts). No
game pixels are shipped: the layout holds coordinates only, the icon set's sheet our own
(or free-to-use) pictures.

layout.json (per game, committed):
    {"textures": {
        "/status/sysicn.tm2": [
            {"icon": "cross", "rect": [2, 2, 20, 20], "erase": "clear"},
            ...]}}
  icon:  a name the icon set maps to a picture (cross, circle, triangle, square, ...)
  rect:  x, y, width, height in texture pixels; the icon is fitted inside,
         centred, keeping its proportions
  erase: "clear" = make the rectangle transparent first (icon sheets on a
         transparent background); "outline" = remove the old icon with its
         outline (opaque pixels reaching up to 3 px outside the rectangle) and
         fill it from the faint background around it (menu pictures whose
         background is transparent or a soft glow; erase_outline()); "fill" =
         fill the rectangle from the pixels around it (icons with an outline
         baked into an opaque picture; erase_fill()); "none"
         (default) = paste over what is there (icons baked into an opaque
         picture: the new icon must cover the old one)
  grow:  optional pixels added on every side (to cover an old icon's outline)
  inset: optional pixels taken off every side for the new icon only (erase the
         whole rectangle, paste smaller)
  aspect: optional, how much wider the game draws this texture than its pixels
         (1.25 for a 512-wide picture shown 640 wide): the icon is made that much
         narrower so it is round on screen
  align: optional "left" / "right": the icon against that side of the rectangle
         instead of centred (a narrow icon in a wide block the game places a word
         after, e.g. START: the icon next to the word as the other prompts are)

icon set.json (per prompt style, config/prompts/<style>.json):
    {"name": "Xbox", "sheet": "xbox.png",
     "icons": {"cross": {"cell": [x, y, w, h]}, "L1": {"cell": [...], "stretch": true,
               "label": "LB"}, ...},
     "source": {...}, "credit": "..."}
  sheet: the style's sprite sheet next to the set (a PNG, or a packed .bin), made by
         tools/prompt_sheet.py from the pack's pictures as "source" says (outer ring
         removed, cropped, the Xbox neutral d-pad built); cell: each icon's rectangle in it.
  An entry's options, applied at the size the place needs:
    stretch: fill the place's rectangle exactly instead of keeping the proportions
             (a wide button taking the size of the game's own)
    menu_lines: [width, thickness, space, gap] in game pixels: three white lines drawn to
             the left of the icon after scaling, on transparency (a Menu symbol)
    label:   erase the picture's own lettering (pixels lighter than its face colour,
             inside the face) and draw this text after scaling, as large as the face
             allows (pack letters shrink to a few unreadable pixels at 20 px);
             "font" (default verdanab.ttf, a face made for small sizes) and
             "label_colour" (default white) optional; labels share one size within
             their "label_group" (default: one group), so L1 and R1 match;
             "label_fit": the text sized for instead (a one-letter label as large as
             another set's two-letter ones: "L" sized as "R1")
    caption: a word drawn under the icon, as the game's START / SELECT pictures
             have (symbol above, word below): the place's rectangle is split, the
             icon fitted in the top part, the word in the bottom "caption_h" pixels
             (layout field, default 10), white with a dark 1 px outline, unsmoothed
             like the game's lettering; "font" as for label. One size for every
             caption of the set (the largest all fit), so MENU and VIEW match

The setup runs this for each style (tools/setup.py PROMPT_STYLES). The conversions run
in parallel, one process per core.
--work DIR keeps the edited PNGs there for checking (default: a temp folder, deleted at the end).
Game-neutral: archive reading comes from dat_extract.py (replace for another
game's archive format). Needs Pillow.
"""
import argparse
import concurrent.futures
import json
import os
import shutil
import subprocess
import sys
import tempfile

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import dat_extract  # noqa: E402
from tim2png import decode  # noqa: E402


def find_files(data_dir):
    """game path -> (archive .DAT path, offset, size)"""
    out = {}
    for fn in sorted(os.listdir(data_dir)):
        if not fn.upper().endswith(".HED"):
            continue
        dat = os.path.join(data_dir, fn[:-4] + ".DAT")
        if not os.path.exists(dat):
            continue
        hed = open(os.path.join(data_dir, fn), "rb").read()
        paths = dat_extract.read_paths(hed, fn[:-4])
        for k, name, off, size, h in dat_extract.read_index(hed):
            if k in paths:
                out[paths[k].lower()] = (dat, off, size)
    return out


def remove_outline(im, light=200, spread=40):
    """Make an icon's light outer ring transparent: a flood fill from the transparent
    outside through light, unsaturated pixels (min channel >= light, max - min <=
    spread), so it stops at the first darker outline and never reaches light parts
    inside the button (a white letter). For prompt packs whose bright ring shows
    every pixel step at the game's small size."""
    w, h = im.size
    px = im.load()
    seen = bytearray(w * h)

    def passable(x, y):
        r, g, b, a = px[x, y]
        if a < 128:
            return True
        lo, hi = min(r, g, b), max(r, g, b)
        return lo >= light and hi - lo <= spread

    stack = [(x, y) for x in range(w) for y in (0, h - 1)] + [(x, y) for y in range(h) for x in (0, w - 1)]
    while stack:
        x, y = stack.pop()
        if x < 0 or y < 0 or x >= w or y >= h or seen[y * w + x] or not passable(x, y):
            continue
        seen[y * w + x] = 1
        stack += [(x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)]
    out = im.copy()
    op = out.load()
    for y in range(h):
        for x in range(w):
            if seen[y * w + x]:
                op[x, y] = (0, 0, 0, 0)
    return out


def erase_outline(pic, x, y, w, h, margin=3, solid=64):
    """Remove the game's own icon, outline included, from a picture whose
    background around it is (nearly) transparent: the opaque pixels connected to
    the rectangle (up to `margin` pixels outside it) are filled from their
    surroundings (the faint glow or shadow behind the row), so no ring of the old
    outline is left around the new icon."""
    W, H = pic.size
    x0, y0, x1, y1 = max(0, x - margin), max(0, y - margin), min(W, x + w + margin), min(H, y + h + margin)
    px = pic.load()
    mark = set()
    stack = [(i, j) for i in range(x, x + w) for j in range(y, y + h) if px[i, j][3] >= solid]
    while stack:
        i, j = stack.pop()
        if (i, j) in mark or not (x0 <= i < x1 and y0 <= j < y1) or px[i, j][3] < solid:
            continue
        mark.add((i, j))
        stack += [(i + 1, j), (i - 1, j), (i, j + 1), (i, j - 1)]
    inpaint(pic, mark)


def erase_fill(pic, rects):
    """Remove icons baked into an opaque picture, outlines included: the rectangles
    are filled from the pixels around them (a soft patch of the background's
    colours; the new icon covers most of it). All at once, so two touching icons
    (L1 R1) are not filled from each other."""
    W, H = pic.size
    inpaint(pic, {(i, j) for x, y, w, h in rects
                  for i in range(max(0, x), min(W, x + w)) for j in range(max(0, y), min(H, y + h))})


def inpaint(pic, mark):
    """fill the marked pixels from their unmarked surroundings"""
    W, H = pic.size
    px = pic.load()
    # fill from the outside in: each round, marked pixels next to known ones take
    # their average (premultiplied, so transparent neighbours do not darken)
    known = {}
    while mark:
        done = {}
        for (i, j) in mark:
            acc, n = [0.0, 0.0, 0.0, 0.0], 0
            for di in (-1, 0, 1):
                for dj in (-1, 0, 1):
                    q = (i + di, j + dj)
                    if q == (i, j) or q in mark or not (0 <= q[0] < W and 0 <= q[1] < H):
                        continue
                    r, g, b, al = known.get(q) or px[q]
                    acc[0] += r * al; acc[1] += g * al; acc[2] += b * al; acc[3] += al
                    n += 1
            if n:
                al = acc[3] / n
                done[(i, j)] = ((round(acc[0] / acc[3]) if acc[3] else 0), (round(acc[1] / acc[3]) if acc[3] else 0),
                                (round(acc[2] / acc[3]) if acc[3] else 0), round(al))
        if not done:
            break
        for q, v in done.items():
            known[q] = v
            px[q] = v
        mark -= set(done)


def crop_alpha(im):
    bb = im.getchannel("A").getbbox()
    return im.crop(bb) if bb else im


def lighter(pics):
    """per pixel the lightest of same-sized pictures (more opaque first)"""
    out = pics[0].copy()
    op = out.load()
    for pic in pics[1:]:
        pic = pic.resize(out.size) if pic.size != out.size else pic
        pp = pic.load()
        for y in range(out.height):
            for x in range(out.width):
                a, b = op[x, y], pp[x, y]
                if b[3] > a[3] or (b[3] == a[3] and sum(b[:3]) > sum(a[:3])):
                    op[x, y] = b
    return out


def unlabel(im):
    """erase an icon's lettering: the face is its most common opaque colour; pixels
    inside the face's box lighter than it become the face colour. Returns the
    face's box (left, top, right, bottom) as fractions of the picture."""
    from collections import Counter
    px = im.load()
    W, H = im.size
    face = Counter(px[x, y] for x in range(W) for y in range(H) if px[x, y][3] == 255).most_common(1)[0][0]
    # the face's box: rows and columns at least half face-coloured (a few stray
    # edge pixels of the same colour would widen a plain bounding box)
    cols = [sum(px[x, y] == face for y in range(H)) for x in range(W)]
    rows = [sum(px[x, y] == face for x in range(W)) for y in range(H)]
    xs = [x for x in range(W) if cols[x] >= max(cols) / 2]
    ys = [y for y in range(H) if rows[y] >= max(rows) / 2]
    x0, x1, y0, y1 = xs[0], xs[-1] + 1, ys[0], ys[-1] + 1
    lum = sum(face[:3])
    for y in range(y0, y1):
        for x in range(x0, x1):
            if px[x, y][3] == 255 and sum(px[x, y][:3]) > lum + 15:
                px[x, y] = face
    return (x0 / W, y0 / H, x1 / W, y1 / H)


def menu_lines(ic, spec):
    """three white lines (a Menu symbol) drawn to the left of the scaled icon in whole
    pixels, on transparency: spec = [width, thickness, space between, gap to the icon]"""
    w, t, s, g = spec
    h = 3 * t + 2 * s
    out = Image.new("RGBA", (w + g + ic.width, max(h, ic.height)), (0, 0, 0, 0))
    y0 = (out.height - h) // 2
    for k in range(3):
        out.paste((255, 255, 255, 255), (0, y0 + k * (t + s), w, y0 + k * (t + s) + t))
    out.alpha_composite(ic, (w + g, (out.height - ic.height) // 2))
    return out


def draw_label(ic, box, text, font="verdanab.ttf", colour=(255, 255, 255, 255), fit_texts=()):
    """text as large as fits the face (box in fractions) with a margin, centred on
    it; fit_texts: all labels of the set, so each gets the size the widest fits
    (LB and RB alike)"""
    from PIL import ImageDraw, ImageFont
    fx0, fy0, fx1, fy1 = box[0] * ic.width, box[1] * ic.height, box[2] * ic.width, box[3] * ic.height
    fw, fh = fx1 - fx0, fy1 - fy0
    best = None
    for size in range(4, 64):
        f = ImageFont.truetype(font, size)
        boxes = [f.getbbox(q) for q in (fit_texts or (text,))]
        if any(r - l > fw - 3 or b - t > fh - 2 for l, t, r, b in boxes):
            break
        best = f
    if not best:
        return
    f = best
    l, t, r, b = f.getbbox(text)
    x = fx0 + (fw - (r - l)) / 2 - l
    y = fy0 + (fh - (b - t)) / 2 - t
    ImageDraw.Draw(ic).text((round(x), round(y)), text, font=f, fill=colour)


def caption_font(texts, w, h, font="verdanab.ttf"):
    """the largest size at which every text fits w x h with its 1 px outline"""
    from PIL import ImageFont
    best = None
    for size in range(4, 64):
        f = ImageFont.truetype(font, size)
        if any(r - l + 2 > w or b - t + 2 > h for l, t, r, b in (f.getbbox(q) for q in texts)):
            break
        best = f
    return best


def draw_caption(pic, x, y, w, h, text, f, colour=(255, 255, 255, 255), edge=(40, 34, 30, 255)):
    """word centred in the box, white on a dark outline, no smoothing"""
    from PIL import ImageDraw, ImageFilter
    l, t, r, b = f.getbbox(text)
    m = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(m)
    d.fontmode = "1"
    d.text(((w - (r - l)) // 2 - l, (h - (b - t)) // 2 - t), text, font=f, fill=255)
    ring = m.filter(ImageFilter.MaxFilter(3))
    layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    layer.paste(Image.new("RGBA", (w, h), edge), (0, 0), ring)
    layer.paste(Image.new("RGBA", (w, h), colour), (0, 0), m)
    pic.alpha_composite(layer, (x, y))


def load_icons(iset, base):
    """the set's icons, cut from its sheet (prompt_sheet.py); a labelled one also gets
    its face's box (its own lettering erased)"""
    from prompt_sheet import load_sheet
    sheet = load_sheet(os.path.join(base, iset["sheet"]))
    icons = {}
    for k, v in iset["icons"].items():
        x, y, w, h = v["cell"]
        im = sheet.crop((x, y, x + w, y + h))
        if v.get("label"):
            im.info["face"] = unlabel(im)
        icons[k] = im
    return icons


def fit(icon, w, h, aspect=1.0):
    """scale to fit w x h keeping the proportions on screen; aspect = how much wider
    the game draws the texture than it is (1.25: a 512-wide picture over a 640-wide
    screen), so the icon is made narrower by that much and looks round in the game"""
    s = min(w * aspect / icon.width, h / icon.height)
    nw, nh = max(1, round(icon.width * s / aspect)), max(1, round(icon.height * s))
    # premultiplied while scaling, so transparent pixels' colour does not bleed in;
    # BOX (area average): Lanczos' ringing left faint pixels around the icon (alpha
    # 2-6 at the corners of its square) and a harder edge
    return icon.convert("RGBa").resize((nw, nh), Image.BOX).convert("RGBA")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("layout")
    ap.add_argument("iconset")
    ap.add_argument("data")
    ap.add_argument("mods")
    ap.add_argument("--work", default="")
    a = ap.parse_args()
    layout = json.load(open(a.layout, encoding="utf-8"))
    iset = json.load(open(a.iconset, encoding="utf-8"))
    icons = load_icons(iset, os.path.dirname(os.path.abspath(a.iconset)))
    opts = iset["icons"]
    files = find_files(a.data)
    work = a.work or tempfile.mkdtemp(prefix="prompts_")
    os.makedirs(work, exist_ok=True)
    done = 0
    jobs = []
    for gpath, places in layout["textures"].items():
        if gpath.lower() not in files:
            print(f"{gpath}: not in the archives, skipped")
            continue
        dat, off, size = files[gpath.lower()]
        with open(dat, "rb") as f:
            f.seek(off)
            orig = f.read(size)
        pic = decode(orig)[0].convert("RGBA")
        used = 0
        # all erasing first, then pasting: neighbouring icons' areas may touch
        fills = []
        for p in places:
            if icons.get(p["icon"]) is None:
                continue
            x, y, w, h = p["rect"]
            g = p.get("grow", 0)
            x, y, w, h = x - g, y - g, w + 2 * g, h + 2 * g
            if p.get("erase", "none") == "clear":
                pic.paste((0, 0, 0, 0), (x, y, x + w, y + h))
            elif p.get("erase", "none") == "outline":
                erase_outline(pic, x, y, w, h)
            elif p.get("erase", "none") == "fill":
                fills.append((x, y, w, h))
        if fills:
            erase_fill(pic, fills)
        for p in places:
            icon = icons.get(p["icon"])
            if icon is None:
                continue                      # this style has no picture for it: keep the game's
            x, y, w, h = p["rect"]
            g = p.get("grow", 0) - p.get("inset", 0)
            x, y, w, h = x - g, y - g, w + 2 * g, h + 2 * g
            o = opts.get(p["icon"], {})
            if o.get("caption"):
                ch = p.get("caption_h", 10)
                caps = [v["caption"] for v in opts.values() if v.get("caption")]
                f = caption_font(caps, w, ch, o.get("font", "verdanab.ttf"))
                if f:
                    draw_caption(pic, x, y + h - ch, w, ch, o["caption"], f)
                h -= ch
            if o.get("stretch"):
                ic = icon.convert("RGBa").resize((w, h), Image.BOX).convert("RGBA")
            else:
                ic = fit(icon, w, h, p.get("aspect", 1.0))
            if o.get("label"):
                draw_label(ic, icon.info["face"], o["label"], o.get("font", "verdanab.ttf"),
                           tuple(o.get("label_colour", (255, 255, 255, 255))),
                           [v.get("label_fit", v["label"]) for v in opts.values()
                            if v.get("label") and v.get("label_group") == o.get("label_group")])
            if o.get("menu_lines"):
                ic = menu_lines(ic, o["menu_lines"])
            ax = {"left": 0, "right": w - ic.width}.get(p.get("align"), (w - ic.width) // 2)
            pic.alpha_composite(ic, (x + ax, y + (h - ic.height) // 2))
            used += 1
        if not used:
            continue
        stem = gpath.strip("/").replace("/", "_")
        png = os.path.join(work, stem + ".png")
        src = os.path.join(work, stem + ".orig.tm2")
        pic.save(png)
        open(src, "wb").write(orig)
        out = os.path.join(a.mods, *gpath.strip("/").split("/"))
        os.makedirs(os.path.dirname(out), exist_ok=True)
        jobs.append((gpath, used, png, src, out, size))

    # the conversions (png2tim2.py, pure Python, ~2 s each) are independent: one
    # process each, as many at once as there are cores
    def convert(job):
        gpath, used, png, src, out, size = job
        r = subprocess.run([sys.executable, "-I", os.path.join(HERE, "png2tim2.py"), png, src, out],
                           capture_output=True, text=True)
        if r.returncode:
            return 0, f"{gpath}: conversion failed: {r.stderr.strip()}"
        msg = f"{gpath}: {used} icons -> {out}"
        if os.path.getsize(out) != size:
            msg = f"{gpath}: converted size {os.path.getsize(out)} differs from the original {size}\n" + msg
        return 1, msg

    with concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 4) as pool:
        for ok, msg in pool.map(convert, jobs):
            print(msg)
            done += ok
    if a.work:
        print(f"{done} textures written; edited pictures in {work}")
    else:
        shutil.rmtree(work, ignore_errors=True)
        print(f"{done} textures written")


if __name__ == "__main__":
    main()
