#!/usr/bin/env python3
"""Build a prompt style's sprite sheet from an icon pack, and read sheets back.

    python tools/prompt_sheet.py <icon set.json> <pack folder>

The icon set's "source" says which of the pack's pictures each icon comes from and
how it is prepared (once, at full size): the pack's light outer ring removed
("remove_outline"), cropped to what is visible, a "crop" / "rotate" of the picture
first, or {"lighter": [a, b, ...]}: per pixel the lightest of several pictures (the
Xbox pack has no plain d-pad: two with one lit arm each make one). Each icon is scaled
to fit a "cell" x "cell" square (default 240: twelve times the game's 20-pixel
prompts, room for sharper pictures at higher internal resolution) and packed into one
picture, the sheet; the set's "icons" get each one's "cell" rectangle [x, y, w, h].
tools/prompt_paste.py then pastes from the sheet; what depends on the size an icon is
drawn at (L1 / R1 lettering, stretching) stays there.

The sheet is written next to the set under its "sheet" name. A name ending in .bin is
a packed sheet instead of a PNG: the PNG compressed and scrambled with a fixed key,
so it is not a picture a file browser, the repository's web pages or an image search
show (for a pack whose author asks that players get no direct access to the files).
It is not encryption: this file reads it back (load_sheet).

Example (the Xbox sheet from Arks' pack, unzipped):
    python tools/prompt_sheet.py config/prompts/xbox.json "<...>/XBOX BUTTONS - Premium Assets"
Needs Pillow.
"""
import io
import json
import os
import sys
import zlib

from PIL import Image

MAGIC = b"EPPSHEET1\0"


def _key(n):
    """the scrambling key stream: a fixed linear congruential sequence"""
    out = bytearray(n)
    s = 0x2545F491
    for i in range(n):
        s = (s * 1103515245 + 12345) & 0x7FFFFFFF
        out[i] = (s >> 16) & 0xFF
    return bytes(out)


def pack(png_bytes):
    z = zlib.compress(png_bytes, 9)
    k = _key(len(z))
    return MAGIC + bytes(a ^ b for a, b in zip(z, k))


def unpack(data):
    if not data.startswith(MAGIC):
        raise ValueError("not a packed prompt sheet")
    z = data[len(MAGIC):]
    k = _key(len(z))
    return zlib.decompress(bytes(a ^ b for a, b in zip(z, k)))


def load_sheet(path):
    """the sheet as an RGBA picture (a PNG, or a packed .bin)"""
    data = open(path, "rb").read()
    if path.lower().endswith(".bin"):
        data = unpack(data)
    return Image.open(io.BytesIO(data)).convert("RGBA")


def prepare(pack_dir, spec, strip):
    """one icon from the pack, ready for the sheet (full size)"""
    from prompt_paste import crop_alpha, lighter, remove_outline
    if isinstance(spec, str):
        spec = {"path": spec}
    paths = spec["lighter"] if "lighter" in spec else [spec["path"]]
    pics = []
    for p in paths:
        im = Image.open(os.path.join(pack_dir, p)).convert("RGBA")
        if spec.get("crop"):
            im = im.crop(tuple(spec["crop"]))
        if spec.get("rotate"):
            im = im.rotate(spec["rotate"], expand=True)
        if strip:
            im = remove_outline(im)
        pics.append(crop_alpha(im))
    return lighter(pics) if len(pics) > 1 else pics[0]


def build(set_path, pack_dir):
    iset = json.load(open(set_path, encoding="utf-8"))
    src = iset["source"]
    cell = src.get("cell", 240)
    strip = bool(src.get("remove_outline"))
    names = [k for k in src["icons"] if "sheet" not in iset["icons"].get(k, {})]
    pics = {}
    for k in names:
        im = prepare(pack_dir, src["icons"][k], strip)
        s = min(1.0, cell / max(im.width, im.height))
        if s < 1.0:
            # premultiplied area average, as prompt_paste.fit: no colour bleed from
            # transparent pixels, no ringing
            im = im.convert("RGBa").resize((max(1, round(im.width * s)), max(1, round(im.height * s))),
                                           Image.BOX).convert("RGBA")
        pics[k] = im
    cols = 4
    pad = 4
    rows = (len(names) + cols - 1) // cols
    sheet = Image.new("RGBA", (cols * (cell + pad), rows * (cell + pad)), (0, 0, 0, 0))
    for i, k in enumerate(names):
        x, y = (i % cols) * (cell + pad), (i // cols) * (cell + pad)
        sheet.paste(pics[k], (x, y))
        entry = iset["icons"].setdefault(k, {})
        entry["cell"] = [x, y, pics[k].width, pics[k].height]
    for k in list(iset["icons"]):
        if k not in pics and "sheet" not in iset["icons"][k]:   # (an icon from another set's sheet)
            sys.exit(f"{set_path}: icon {k} has no source")
    out = os.path.join(os.path.dirname(os.path.abspath(set_path)), iset["sheet"])
    buf = io.BytesIO()
    sheet.save(buf, "PNG", optimize=True)
    data = buf.getvalue()
    open(out, "wb").write(pack(data) if out.lower().endswith(".bin") else data)
    with open(set_path, "w", newline="\n") as f:
        f.write(json.dumps(iset, indent=1) + "\n")
    print(f"{out}: {len(names)} icons, {sheet.width}x{sheet.height}, {os.path.getsize(out)} bytes")


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    build(sys.argv[1], sys.argv[2])


if __name__ == "__main__":
    main()
