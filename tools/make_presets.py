#!/usr/bin/env python3
"""Make the four shipped presets with a TV frame (config/shaders/eternal-poison) from their full
versions in config/shaders_src (docs/SHADERS.md, "Trimmed presets").

    python tools/make_presets.py [slang-shaders]       default: build/slang-shaders

Run it after a change in config/shaders_src, never edit the made files. The full versions use
Mega Bezel's passes as they are and take 13-28 s to compile; the made ones 1-2 s, with the
same picture. How: tools/freeze_shader.py (one pass), tools/trim_preset.py (a Mega Bezel preset).
Works in build/shader_stage (deleted at the end).
"""
import os
import re
import shutil
import subprocess
import sys

import shader_pack

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)
SRC = os.path.join(REPO, "config", "shaders_src")
DST = os.path.join(REPO, "config", "shaders", "eternal-poison")
STAGE = os.path.join(REPO, "build", "shader_stage")
FULL = os.path.join(STAGE, "eternal-poison")        # the full versions; the collection beside them
MADE = os.path.join(STAGE, "made")                  # same depth: ../bezel/... stays right
BASE = os.path.join(STAGE, "bezel", "Mega_Bezel", "shaders", "base")

CRT = ["crt-consumer", "crt-lottes"]
MEGA = {"mega-bezel-std": "Mega Bezel STD-NO-REFLECT (its preset 4; lighter), the owner's settings",
        "mega-bezel-smooth-adv": "Mega Bezel SMOOTH-ADV (its preset 0), the owner's settings"}
# the TV frame's sliders that stay in the settings menu
KEEP = ["HSM_" + n for n in (
    "VIEWPORT_ZOOM GLOBAL_CORNER_RADIUS CURVATURE_2D_SCALE_LONG_AXIS CURVATURE_2D_SCALE_SHORT_AXIS "
    "BZL_WIDTH BZL_HEIGHT BZL_BRIGHTNESS BZL_COLOR_HUE BZL_COLOR_SATURATION BZL_COLOR_VALUE "
    "BZL_NOISE BZL_HIGHLIGHT FRM_THICKNESS FRM_TEXTURE_OPACITY").split()]
FRAME_PICTURE = "FrameTextureImage"
# Mega Bezel's last pass also lays the tube over the frame here (its own combine pass is gone), and
# writes the frame's coverage as alpha, for blending on encoded colours by the program
OVER_FRAME = """uniform sampler2D BR_LayersUnderCRTPass;
vec4 over_frame(vec4 tube)
{
	vec4 under = texture(BR_LayersUnderCRTPass, vTexCoord);
	under.rgb *= HSM_GLOBAL_GRAPHICS_BRIGHTNESS;
	under.a = max(under.a, 0);
	vec4 c = HSM_PreMultAlphaBlend(under, tube);
	return vec4(HSM_Delinearize(c, DEFAULT_SRGB_GAMMA).rgb, 1 - pow(1 - clamp(c.a, 0, 1), 1 / DEFAULT_SRGB_GAMMA));
}"""


def tool(name, *args):
    subprocess.run([sys.executable, os.path.join(TOOLS, name), *args], check=True)


def flags(flag, values):
    return [x for v in values for x in (flag, v)]


def freeze(src, out, sets=(), textures=(), replaces=()):
    tool("freeze_shader.py", os.path.join(FULL, "crt-consumer.slangp"), src,
         os.path.join(MADE, "shaders", "crt-tv", out + ".slang"), *flags("--set", ["HSM_BG_OPACITY=0", *sets]),
         *flags("--keep", KEEP), *flags("--texture", textures),
         *flags("--replace", ["global.DerezedPassSize=>global.OriginalSize", *replaces]))


def crt_passes():
    """the TV frame both CRT presets share (5 passes instead of 12), and the two CRT shaders"""
    os.makedirs(os.path.join(MADE, "shaders", "crt-tv"))
    freeze(os.path.join(BASE, "cache-info-no-reflect-params.slang"), "cache", textures=["ScreenPlacementImage=Source"])
    freeze(os.path.join(FULL, "shaders", "bezel-screen-coord.slang"), "coord")
    off = "DEVICE DEVICELED LED DECAL TOP CAB_GLASS".split()
    pictures = ("Background BackgroundVert NightLighting NightLighting2 LED Device DeviceVert DeviceLED Decal "
                "CabinetGlass TopLayer ReflectionMask").split()
    freeze(os.path.join(BASE, "bezel-images-under-crt.slang"), "under",
           sets=["HSM_%s_OPACITY=0" % n for n in off],
           textures=["%sImage=%s" % (n, FRAME_PICTURE) for n in pictures],
           replaces=["\t\tfrag_color_linear.a = 1;=>\t\tfrag_color_linear.a = clamp(frag_color_linear.a, 0, 1);"])
    pictures = ("TubeDiffuseImage TubeShadowImage TubeColoredGelImage TubeStaticReflectionImage BackgroundImage "
                "BackgroundVertImage NightLightingImage NightLighting2Image DerezedPass").split()
    freeze(os.path.join(BASE, "post-crt-prep-no-reflect.slang"), "combine",
           textures=[n + "=Source" for n in pictures],
           replaces=["uniform sampler2D PostCRTPassFeedback;=>" + OVER_FRAME,
                     "#define PassFeedback PostCRTPassFeedback=>#define PassFeedback Source",
                     "\t\t\tFragColor = vec4(0);=>\t\t\tFragColor = over_frame(vec4(0));",
                     "\tFragColor = HSM_GetPostCrtPreppedColor(=>\tFragColor = over_frame(HSM_GetPostCrtPreppedColor(",
                     "Source, Source);=>Source, Source));"])
    for name in CRT:                                # they read the game's picture, not the pass before
        s = open(os.path.join(FULL, "shaders", name + "-bezel.slang"), encoding="utf-8").read()
        s = s.replace("uniform sampler2D Source;", "uniform sampler2D Original;").replace("texture(Source", "texture(Original")
        s = re.sub(r"(?m)^.*vec4 OriginalSize;.*\n", "", s).replace("SourceSize", "OriginalSize")
        s = s.replace("#version 450\n", "#version 450\n// Made by tools/make_presets.py from config/shaders_src: "
                      "do not edit, make it again.\n", 1)
        write(os.path.join(MADE, "shaders", "crt-tv", name + ".slang"), s)


def crt_preset(name):
    full = open(os.path.join(FULL, name + ".slangp"), encoding="utf-8").read()
    settings = full[full.index("# The same size as our Mega Bezel"):]
    passes = [("cache", "source", "InfoCachePass", False, name == "crt-consumer"),
              ("coord", "viewport", "ScreenCoordPass", False, False),
              ("under", "viewport", "BR_LayersUnderCRTPass", True, False),
              (name, "viewport", "CRTPass", True, False),       # right before combine: its Source
              ("combine", "viewport", "", False, True)]
    out = ["# %s inside Mega_Bezel's TV frame, without its reflection (owner, 2026-12-15)." %
           {"crt-consumer": "CRT Consumer", "crt-lottes": "CRT Lottes"}[name],
           "# Made by tools/make_presets.py from config/shaders_src: do not edit, make it again.",
           "# Outside the TV the program's background shows (eternal-poison: transparent-outside).",
           "", "shaders = %d" % len(passes)]
    for i, (s, scale, alias, is_float, linear) in enumerate(passes):
        out += ["", "shader%d = shaders/crt-tv/%s.slang" % (i, s), "scale_type%d = %s" % (i, scale),
                "filter_linear%d = %s" % (i, "true" if linear else "false")]
        out += ["alias%d = %s" % (i, alias)] if alias else []
        out += ["float_framebuffer%d = true" % i] if is_float else []
    out += ["", 'textures = "%s"' % FRAME_PICTURE,
            FRAME_PICTURE + " = ../bezel/Mega_Bezel/shaders/textures/FrameTexture_2800x2120.png",
            FRAME_PICTURE + "_linear = true", FRAME_PICTURE + "_mipmap = true", ""]
    write(os.path.join(MADE, name + ".slangp"), "\n".join(out) + "\n" + settings)


def write(path, text):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def main():
    collection = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(REPO, "build", "slang-shaders"))
    if not os.path.isdir(os.path.join(collection, "bezel", "Mega_Bezel")):
        sys.exit("no Mega Bezel in %s: give the folder of the libretro slang-shaders collection" % collection)
    shutil.rmtree(STAGE, ignore_errors=True)
    for name in CRT + list(MEGA):
        for rel, f in shader_pack.closure("eternal-poison/%s.slangp" % name, [SRC, collection]).items():
            dst = os.path.join(STAGE, rel)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copyfile(f, dst)
    crt_passes()
    for name in CRT:
        crt_preset(name)
    for name, note in MEGA.items():
        tool("trim_preset.py", "--crt", *flags("--keep", KEEP + ["HSM_REFLECT_GLOBAL_AMOUNT"]), "--note", note,
             os.path.join(FULL, name + ".slangp"), os.path.join(MADE, name + ".slangp"))
    shutil.rmtree(os.path.join(DST, "shaders"), ignore_errors=True)     # only made files in there
    shutil.copytree(MADE, DST, dirs_exist_ok=True)
    shutil.rmtree(STAGE)
    print("made %s in %s" % (", ".join(CRT + list(MEGA)), os.path.relpath(DST, REPO)))


if __name__ == "__main__":
    main()
