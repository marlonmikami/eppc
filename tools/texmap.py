#!/usr/bin/env python3
"""The texture map: which sprites each screen ("page") uses, and where each sprite
sheet area is used. Built from runs with EP_TEXMAP=1 (runtime/src/gs/texmap.c),
kept in config/texture_map.json (paths, rectangles and page names only: no game
pixels). docs/TEXTURE_MAP.md has the walkthrough.

    python tools/texmap.py collect <run dir>... [--label ws_town]   add runs; report known / new
    python tools/texmap.py pages                                      every page
    python tools/texmap.py page <page>                                the sprites a page uses
    python tools/texmap.py uses <sheet> [x,y,w,h]                     the pages using a sheet (area)
    python tools/texmap.py layout [config/prompt_layout.json]         the pages each prompt place shows on
    python tools/texmap.py free <sheet> [--size 24x24]                room for a new sprite; unused entries
    python tools/texmap.py name <page> "<name>"                       name a page

Sprites: a sheet with a sprite table (<sheet>.uad next to the .tm2: one rectangle
per entry, the game asks for entries by number) is keyed "<sheet>#<entry>"; other
rectangles "<sheet>@x,y,w,h". Pages are told apart by their sprites (and the
folders of their 3D map textures): a shot whose set is close enough (Jaccard >=
0.6) to a known page is that page, else a new one.

<sheet> may be a full game path (/status/sys040.tm2) or a unique part (sys040).
Game-neutral apart from the sprite-table reader (uad_entries).
"""
import argparse
import glob
import json
import os
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import dat_extract  # noqa: E402

DB_PATH = os.path.join(ROOT, "config", "texture_map.json")
DATA = os.path.join(ROOT, "dist", "data", "DATA")
ANNOTATE = os.path.join(ROOT, "logs", "texmap")      # annotated screenshots (game pixels: never committed)
SAME_PAGE = 0.6


# ---- game files -------------------------------------------------------------------
_files = None


def game_files(data_dir=DATA):
    """game path (lower case) -> (archive .DAT, offset, size)"""
    global _files
    if _files is None:
        _files = {}
        if os.path.isdir(data_dir):
            for fn in sorted(os.listdir(data_dir)):
                if not fn.upper().endswith(".HED"):
                    continue
                dat = os.path.join(data_dir, fn[:-4] + ".DAT")
                if not os.path.exists(dat):
                    continue
                hed = open(os.path.join(data_dir, fn), "rb").read()
                try:
                    paths = dat_extract.read_paths(hed, fn[:-4])
                    index = dat_extract.read_index(hed)
                except ValueError:
                    continue
                for k, name, off, size, h in index:
                    if k in paths:
                        _files[paths[k].lower()] = (dat, off, size)
    return _files


def read_game_file(path):
    f = game_files().get(path.lower())
    if not f:
        return None
    with open(f[0], "rb") as fh:
        fh.seek(f[1])
        return fh.read(f[2])


_uad = {}


def uad_entries(sheet):
    """the sprite table next to a sheet: list of (x, y, w, h), or None"""
    if sheet in _uad:
        return _uad[sheet]
    out = None
    if sheet.lower().endswith(".tm2"):
        b = read_game_file(sheet[:-4] + ".uad")
        if b and b[:3] == b"UAD":
            n = b[5]
            out = []
            for k in range(n):
                if 16 + 32 * k + 8 > len(b):
                    break
                x, y, w, h = (v / 256 for v in struct.unpack_from("<4H", b, 16 + 32 * k))
                out.append((int(x), int(y), int(w), int(h)))
    _uad[sheet] = out
    return out


# ---- the database -----------------------------------------------------------------
def load_db():
    if os.path.exists(DB_PATH):
        return json.load(open(DB_PATH, encoding="utf-8"))
    return {"pages": {}, "sheets": {}}


def save_db(db):
    with open(DB_PATH, "w", encoding="utf-8", newline="\n") as f:
        json.dump(db, f, indent=1, sort_keys=True)
        f.write("\n")


def inside(r, e, tol=1):
    x, y, w, h = r
    ex, ey, ew, eh = e
    return x >= ex - tol and y >= ey - tol and x + w <= ex + ew + tol and y + h <= ey + eh + tol


def sprite_key(src, rect):
    """'<sheet>#<entry>' (smallest table entry holding the rectangle) or '<sheet>@x,y,w,h'"""
    ents = uad_entries(src)
    if ents:
        best = None
        for k, e in enumerate(ents):
            if inside(rect, e) and (best is None or e[2] * e[3] < ents[best][2] * ents[best][3]):
                best = k
        if best is not None:
            return f"{src}#{best}"
    return f"{src}@{rect[0]},{rect[1]},{rect[2]},{rect[3]}"


def key_rect(key):
    if "#" in key:
        sheet, k = key.rsplit("#", 1)
        ents = uad_entries(sheet) or []
        return sheet, (ents[int(k)] if int(k) < len(ents) else None)
    sheet, r = key.rsplit("@", 1)
    return sheet, tuple(int(v) for v in r.split(","))


def is_sprite_source(src):
    """sheets with a sprite table count for telling pages apart"""
    return not src.startswith(("target:", "vram:", "upload:")) and uad_entries(src) is not None


def classify(shot):
    """-> sprites {key: [screen boxes]}, other {file: draws}, signature set"""
    sprites, other = {}, {}
    sig = set()
    for s in shot["sprites"]:
        src = s["src"]
        if is_sprite_source(src):
            k = sprite_key(src, s["rect"])
            sprites.setdefault(k, []).append(s["screen"])
            sig.add(k)
        else:
            other[src] = other.get(src, 0) + s["n"]
            if src.startswith("/") and src.lower().endswith(".tm2"):
                sig.add("dir:" + src.rsplit("/", 1)[0])      # 3D scenes: the folder of their textures
    return sprites, other, sig


def jaccard(a, b):
    return len(a & b) / len(a | b) if a | b else 0.0


def page_sig(p):
    return set(p["sprites"]) | {"dir:" + d for d in p.get("dirs", [])}


def find_page(db, sig):
    best, score = None, 0.0
    for pid, p in db["pages"].items():
        j = jaccard(sig, page_sig(p))
        if j > score:
            best, score = pid, j
    return (best, score) if score >= SAME_PAGE else (None, score)


def resolve_sheet(db, name):
    if name.startswith("/"):
        return name
    hits = sorted({s for s in db["sheets"] if name.lower() in s.lower()})
    if len(hits) == 1:
        return hits[0]
    if not hits:
        sys.exit(f"no sheet matching {name!r} in the map")
    sys.exit(f"{name!r} matches several sheets: " + ", ".join(hits))


def resolve_page(db, name):
    if name in db["pages"]:
        return name
    hits = [pid for pid, p in db["pages"].items() if name.lower() in p["name"].lower()]
    if len(hits) == 1:
        return hits[0]
    sys.exit(f"no single page for {name!r}" + (": " + ", ".join(hits) if hits else ""))


def page_label(db, pid):
    return f"{pid} ({db['pages'][pid]['name']})"


# ---- commands ---------------------------------------------------------------------
def annotate(run, k, shot, pid, name):
    """the screenshot with a box and key for every sprite (logs/texmap/<page>.png)"""
    try:
        from PIL import Image, ImageDraw
    except ImportError:
        return
    png = os.path.join(run, f"shot_{k}.png")
    if not os.path.exists(png):
        return
    im = Image.open(png).convert("RGB")
    big = im.resize((im.width * 2, im.height * 2), Image.NEAREST)
    d = ImageDraw.Draw(big)
    for s in shot["sprites"]:
        if not is_sprite_source(s["src"]):
            continue
        x, y, w, h = s["screen"]
        key = sprite_key(s["src"], s["rect"]).rsplit("/", 1)[-1]
        d.rectangle([2 * x, 2 * y, 2 * (x + w) - 1, 2 * (y + h) - 1], outline=(255, 40, 40))
        d.text((2 * x + 2, 2 * y + 1), key, fill=(255, 255, 0))
    d.text((4, 4), f"{pid}: {name}", fill=(0, 255, 255))
    os.makedirs(ANNOTATE, exist_ok=True)
    big.save(os.path.join(ANNOTATE, f"{pid}.png"))


def cmd_collect(a):
    db = load_db()
    known_sprites = {k for p in db["pages"].values() for k in p["sprites"]}
    for run in a.runs:
        label = a.label or os.path.basename(os.path.normpath(run))
        shots = sorted(glob.glob(os.path.join(run, "texmap_shot_*.json")),
                       key=lambda p: int(re.search(r"_(\d+)\.json$", p).group(1)))
        if not shots:
            print(f"{run}: no texmap_shot_*.json (run with EP_TEXMAP=1)")
        for path in shots:
            k = int(re.search(r"_(\d+)\.json$", path).group(1))
            shot = json.load(open(path, encoding="utf-8"))
            sprites, other, sig = classify(shot)
            if not sig:
                print(f"{label} shot {k}: nothing mapped")
                continue
            pid, score = find_page(db, sig)
            new_page = pid is None
            if new_page:
                pid = "p%03d" % (max([int(p[1:]) for p in db["pages"]] + [0]) + 1)
                db["pages"][pid] = {"name": f"{label} shot {k}", "sprites": {}, "dirs": [], "other": {}, "seen": []}
            p = db["pages"][pid]
            fresh = [s for s in sprites if s not in known_sprites]
            new_here = [s for s in sprites if s not in p["sprites"]]
            for s, boxes in sprites.items():
                e = p["sprites"].setdefault(s, {"shots": 0, "screen": boxes[0]})
                e["shots"] += 1
                sheet, rect = key_rect(s)
                db["sheets"].setdefault(sheet, {"sprites": {}})["sprites"].setdefault(s.rsplit("/", 1)[-1], rect)
                known_sprites.add(s)
            p["dirs"] = sorted(set(p["dirs"]) | {x[4:] for x in sig if x.startswith("dir:")})
            for f, n in other.items():
                p["other"][f] = p["other"].get(f, 0) + n
            where = f"{label} shot {k}"
            if where not in p["seen"]:
                p["seen"].append(where)
            annotate(run, k, shot, pid, p["name"])
            if new_page:
                print(f"{where}: NEW page {pid}, {len(sprites)} sprites ({len(fresh)} never seen before)")
            else:
                print(f"{where}: {page_label(db, pid)} (match {score:.2f}), {len(sprites)} sprites"
                      + (f", {len(new_here)} new on this page" if new_here else "")
                      + (f" ({len(fresh)} never seen before)" if fresh else ""))
            for s in fresh:
                print(f"    new sprite {s}")
    save_db(db)
    print(f"map: {len(db['pages'])} pages, {sum(len(s['sprites']) for s in db['sheets'].values())} sprites "
          f"in {len(db['sheets'])} sheets -> {os.path.relpath(DB_PATH, ROOT)}"
          f"; annotated screenshots in {os.path.relpath(ANNOTATE, ROOT)}")


def cmd_pages(a):
    db = load_db()
    for pid in sorted(db["pages"]):
        p = db["pages"][pid]
        print(f"{pid}  {p['name']:<40} {len(p['sprites']):3} sprites  seen: {', '.join(p['seen'][:3])}")


def cmd_page(a):
    db = load_db()
    pid = resolve_page(db, a.page)
    p = db["pages"][pid]
    print(f"{page_label(db, pid)}; seen in {', '.join(p['seen'])}")
    by_sheet = {}
    for s, e in p["sprites"].items():
        sheet, rect = key_rect(s)
        by_sheet.setdefault(sheet, []).append((s, rect, e))
    for sheet in sorted(by_sheet):
        print(f"  {sheet}")
        for s, rect, e in sorted(by_sheet[sheet], key=lambda t: t[1] or (0,)):
            others = [q for q, pp in db["pages"].items() if q != pid and s in pp["sprites"]]
            print(f"    {s.rsplit('/', 1)[-1]:<18} sheet {rect}  screen {e['screen']}"
                  + (f"  also on {len(others)} other pages" if others else "  only here"))
    if p["other"]:
        print("  other textures (3D scenes, fonts, made at run time): "
              + ", ".join(f"{f} ({n})" for f, n in sorted(p["other"].items(), key=lambda t: -t[1])[:8]))
    print(f"  picture: {os.path.relpath(os.path.join(ANNOTATE, pid + '.png'), ROOT)} (after collect)")


def users(db, sheet, area=None):
    """sprite key -> pages, for the sprites of a sheet (touching an area)"""
    out = {}
    for pid, p in db["pages"].items():
        for s in p["sprites"]:
            sh, rect = key_rect(s)
            if sh != sheet or rect is None:
                continue
            if area:
                x, y, w, h = area
                if rect[0] >= x + w or x >= rect[0] + rect[2] or rect[1] >= y + h or y >= rect[1] + rect[3]:
                    continue
            out.setdefault(s, []).append(pid)
    return out


def cmd_uses(a):
    db = load_db()
    sheet = resolve_sheet(db, a.sheet)
    area = tuple(int(v) for v in a.area.split(",")) if a.area else None
    u = users(db, sheet, area)
    if not u:
        print(f"{sheet}{' ' + str(area) if area else ''}: on no mapped page")
    for s in sorted(u, key=lambda s: key_rect(s)[1] or (0,)):
        print(f"{s.rsplit('/', 1)[-1]:<18} {key_rect(s)[1]}  on: " + "; ".join(page_label(db, q) for q in sorted(u[s])))
    pages = sorted({q for v in u.values() for q in v})
    if area:
        print(f"changing {sheet} at {area} changes {len(pages)} mapped pages: " + ", ".join(pages))


def cmd_layout(a):
    db = load_db()
    lay = json.load(open(a.layout, encoding="utf-8"))
    for tex, places in lay["textures"].items():
        for pl in places:
            u = users(db, tex, tuple(pl["rect"]))
            pages = sorted({q for v in u.values() for q in v})
            print(f"{tex} {pl['icon']:<9} {pl['rect']}: "
                  + ("; ".join(page_label(db, q) for q in pages) if pages else "not on a mapped page"))


def cmd_free(a):
    db = load_db()
    sheet = resolve_sheet(db, a.sheet)
    data = read_game_file(sheet)
    ents = uad_entries(sheet) or []
    seen = {int(s.rsplit("#", 1)[1]) for s in users(db, sheet) if "#" in s}
    unused = [k for k in range(len(ents)) if k not in seen]
    print(f"{sheet}: {len(ents)} table entries; not seen on a mapped page yet (maybe on pages not mapped, or a "
          f"state not shown, e.g. a highlighted word; not free): "
          + (", ".join(f"#{k} {ents[k]}" for k in unused) if unused else "none"))
    if data is None:
        print("  (sheet pixels not found: give the extracted DATA folder with --data)")
        return
    import tim2png
    im = tim2png.decode(data)[0]
    W, H = im.size
    used = [[False] * W for _ in range(H)]
    for r in ents + [key_rect(s)[1] for s in users(db, sheet) if "@" in s]:
        x, y, w, h = r
        for yy in range(max(0, y), min(H, y + h)):
            for xx in range(max(0, x), min(W, x + w)):
                used[yy][xx] = True
    alpha = im.getchannel("A").load()
    fw, fh = (int(v) for v in a.size.lower().split("x"))
    found = []
    for y in range(0, H - fh + 1, 4):
        for x in range(0, W - fw + 1, 4):
            if any(used[yy][xx] or alpha[xx, yy] for yy in range(y, y + fh) for xx in range(x, x + fw)):
                continue
            if not any(abs(x - fx) < fw and abs(y - fy) < fh for fx, fy in found):
                found.append((x, y))
    print(f"  free {fw}x{fh} places (transparent, in no table entry): "
          + (", ".join(f"{x},{y}" for x, y in found[:12]) if found else "none"))


def cmd_name(a):
    db = load_db()
    pid = resolve_page(db, a.page)
    db["pages"][pid]["name"] = a.name
    save_db(db)
    print(page_label(db, pid))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--data", default=DATA, help="the extracted DATA folder (sprite tables, sheet pixels)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("collect"); c.add_argument("runs", nargs="+"); c.add_argument("--label", default="")
    sub.add_parser("pages")
    c = sub.add_parser("page"); c.add_argument("page")
    c = sub.add_parser("uses"); c.add_argument("sheet"); c.add_argument("area", nargs="?")
    c = sub.add_parser("layout"); c.add_argument("layout", nargs="?", default=os.path.join(ROOT, "config", "prompt_layout.json"))
    c = sub.add_parser("free"); c.add_argument("sheet"); c.add_argument("--size", default="24x24")
    c = sub.add_parser("name"); c.add_argument("page"); c.add_argument("name")
    a = ap.parse_args()
    game_files(a.data)
    {"collect": cmd_collect, "pages": cmd_pages, "page": cmd_page, "uses": cmd_uses, "layout": cmd_layout,
     "free": cmd_free, "name": cmd_name}[a.cmd](a)


if __name__ == "__main__":
    main()
