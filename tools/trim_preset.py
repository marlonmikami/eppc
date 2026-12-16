#!/usr/bin/env python3
"""Trim a whole Mega Bezel preset: the features we never use leave its passes, and everything
outside the TV frame becomes transparent, so the program puts [Video] background there
(docs/SHADERS.md, "Trimmed presets"). tools/make_presets.py runs it for the shipped presets.

    python tools/trim_preset.py <preset.slangp> <out.slangp> [--all] [--keep NAME ...]

Writes the preset and its passes (<out>/../shaders/<name>/). Only parameters of the picture
layers (cabinet, LEDs, decals, night lighting, background) become constants; --all: every
parameter but the --keep ones (an even shorter compile, no sliders); --crt: also the CRT's own
(those not named HSM_...) stay. Passes are cut by
tools/freeze_shader.py; those it would leave as they are stay in place.
"""
import argparse
import os
import re

import freeze_shader as fs

LAYERS = ("BG", "DEVICE", "DEVICELED", "LED", "DECAL", "TOP", "CAB_GLASS")
# parameters of features that are off in all our presets
OFF = re.compile(r"HSM_(%s|AMBIENT\d?|AMBIENT_LIGHTING|VIEWPORT_VIGNETTE|AB_COMPARE|SHOW_PASS|RENDER_SIMPLE|"
                 r"LAYERING_DEBUG|REFLECT_MASK|INTRO|2ND_SCREEN|DUALSCREEN|SINDEN|POTATO|PLACEMENT|"
                 r"USE_IMAGE_FOR_PLACEMENT)(_|$)|HSM_\w*(DUALSCREEN|AMBIENT2?_LIGHTING)\w*" % "|".join(LAYERS))
FORCE = {"HSM_%s_OPACITY" % n: 0.0 for n in LAYERS}
FORCE.update(HSM_REFLECT_MASK_IMAGE_AMOUNT=0.0, HSM_VIEWPORT_VIGNETTE_OPACITY=0.0)
TEXTURES = ["BackgroundImage", "BackgroundVertImage", "NightLightingImage", "NightLighting2Image", "LEDImage",
            "DeviceImage", "DeviceVertImage", "DeviceLEDImage", "DecalImage", "CabinetGlassImage", "TopLayerImage",
            "ReflectionMaskImage"]


def read_preset(path, out=None):
    """key -> value, the files it names as full paths; #reference files first, later lines win"""
    out = {} if out is None else out
    here = os.path.dirname(path)
    for line in open(path, encoding="utf-8", errors="replace"):
        m = re.match(r'\s*#reference\s+"([^"]+)"', line)
        if m:
            f = os.path.normpath(os.path.join(here, m.group(1)))
            if os.path.exists(f):
                read_preset(f, out)
            continue
        m = re.match(r'\s*([A-Za-z_]\w*)\s*=\s*(?:"([^"]*)"|([^\s#]+))', line)
        if m:
            v = m.group(2) if m.group(2) is not None else m.group(3)
            if re.search(r"\.(slang|png|jpg|tga)$", v):
                v = os.path.normpath(os.path.join(here, v))
            out[m.group(1)] = v.strip()
    return out


def num(v):
    try:
        return float(v)
    except ValueError:
        return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("preset")
    ap.add_argument("out")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--crt", action="store_true")
    ap.add_argument("--keep", action="append", default=[])
    ap.add_argument("--note", default="")
    a = ap.parse_args()
    p = read_preset(a.preset)
    n = int(p["shaders"])
    name = os.path.splitext(os.path.basename(a.out))[0]
    root = os.path.dirname(os.path.abspath(a.out))
    folder = os.path.join(root, "shaders", name)
    os.makedirs(folder, exist_ok=True)
    values = {k: num(v) for k, v in p.items() if num(v) is not None}
    values.update(FORCE)

    passes = []                                     # (its settings, source file)
    for i in range(n):
        opts = {}
        for k, v in p.items():
            m = re.match(r"^(shader|alias|filter_linear|wrap_mode|mipmap_input|float_framebuffer|srgb_framebuffer|"
                         r"scale_type_x|scale_type_y|scale_type|scale_x|scale_y|scale|frame_count_mod)%d$" % i, k)
            if m:
                opts[m.group(1)] = v
        if os.path.basename(opts["shader"]) == "bezel-images-over-crt.slang":
            continue                                # draws nothing without its layers
        if os.path.basename(opts["shader"]).startswith("text-"):
            continue                                # resolutions written on screen (a debug option): 7 s to compile
        if os.path.basename(opts["shader"]) == "intro.slang":       # its start-up logo, and that text
            opts["shader"] = os.path.join(os.path.dirname(opts["shader"]), "stock.slang")
        passes.append(opts)

    used, kept, total = set(), {}, 0
    for i, o in enumerate(passes):
        src = re.sub(r"(?m)^\s*#version.*\n?", "", fs.flatten(o["shader"]))
        base = os.path.basename(o["shader"])
        notes = fs.notices(src)
        names = {m.group(1): float(m.group(2)) for m in
                 re.finditer(r'(?m)^\s*#pragma\s+parameter\s+(\w+)\s+"[^"]*"\s+(\S+)', src)}
        keep = {k for k in names if k in a.keep or (not OFF.match(k) and (not a.all and not a.crt or
                                                                          a.crt and not k.startswith("HSM_")))}
        drop = [t for t in TEXTURES if re.search(r"uniform\s+sampler2D\s+%s\s*;" % t, src)]
        repl = []
        vals = dict(values)
        if base.startswith("bezel-images-under-crt"):
            repl.append(("\t\tfrag_color_linear.a = 1;", "\t\tfrag_color_linear.a = clamp(frag_color_linear.a, 0, 1);"))
        if base.startswith("combine-passes"):
            vals["HSM_CACHE_GRAPHICS_ON"] = 0.0     # its last picture has no place for the flag in alpha
            keep.discard("HSM_CACHE_GRAPHICS_ON")
            src = re.sub(r"(?m)^\s*layout\([^)]*\)\s*uniform\s+sampler2D\s+BR_LayersOverCRTPass\s*;.*\n", "", src)
            src = src.replace("texture(BR_LayersOverCRTPass, vTexCoord)", "vec4(0)")
            # shadows as the program blends them: on encoded colours
            repl.append(("FragColor = HSM_Delinearize(FragColor, DEFAULT_SRGB_GAMMA);",
                         "FragColor = vec4(HSM_Delinearize(FragColor, DEFAULT_SRGB_GAMMA).rgb, "
                         "1 - pow(1 - clamp(FragColor.a, 0, 1), 1 / DEFAULT_SRGB_GAMMA));"))
        if drop or repl or len(keep) < len(names):
            left = [t for t in re.findall(r"(?m)^\s*layout\([^)]*\)\s*uniform\s+sampler2D\s+(\w+)", src) if t not in drop]
            for t in drop:
                src = fs.alias_texture(src, t, left[0])
            src, nf, _ = fs.freeze(src, vals, keep, repl)
            total += nf
            f = os.path.join(folder, "%02d-%s" % (i, base))
            with open(f, "w", encoding="ascii", errors="replace", newline="\n") as fh:
                fh.write(fs.HEADER.format(name=base, notices=notes) + src.strip() + "\n")
            o["shader"] = f
        for k in keep:
            kept[k] = names[k]
        used |= set(re.findall(r"uniform\s+sampler2D\s+(\w+)", src))

    rel = lambda f: os.path.relpath(f, root).replace("\\", "/")
    out = ["# %s" % (a.note or name), "# Made by tools/make_presets.py from config/shaders_src: do not edit, make it again.",
           "# Mega_Bezel's TV frame over the program's background (eternal-poison: transparent-outside)",
           "", "shaders = %d" % len(passes)]
    for i, o in enumerate(passes):
        out.append("")
        for k, v in o.items():
            out.append("%s%d = %s" % (k, i, rel(v) if k == "shader" else v))
    tex = [t for t in re.split(r"[;\s]+", p.get("textures", "")) if t and t in used]
    out += ["", 'textures = "%s"' % ";".join(tex)]
    for t in tex:
        out.append("%s = %s" % (t, rel(p[t])))
        out += ["%s%s = %s" % (t, s, p[t + s]) for s in ("_linear", "_mipmap", "_wrap_mode") if t + s in p]
    out.append("")
    out += ['%s = "%s"' % (k, p[k]) for k in p if k in kept and num(p[k]) is not None and num(p[k]) != kept[k]]
    open(a.out, "w", newline="\n").write("\n".join(out) + "\n")
    print("%s: %d passes (of %d), %d textures, %d parameters left" % (name, len(passes), n, len(tex), len(kept)))


if __name__ == "__main__":
    main()
