#version 450
// Made by tools/freeze_shader.py from hsm-drez-none.slang (libretro slang-shaders, Mega Bezel): most parameters as
// constants (docs/SHADERS.md, "Trimmed presets"). Do not edit: run tools/make_presets.py again.
// The notices of the files it was made from:
/*
    Mega Bezel - Creates a graphic treatment for the game play area to give a retro feel
    Copyright (C) 2019-2022 HyperspaceMadness - HyperspaceMadness@outlook.com

    Incorporates much great feedback from the libretro forum, and thanks
    to Hunterk who helped me get started

    See more at the libretro forum
    https://forums.libretro.com/t/hsm-mega-bezel-reflection-shader-feedback-and-updates

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see [http://www.gnu.org/licenses/].
*/

// Non integer scale is set to 82.97 so that cores which output 224px will have integer scale by default
// This is 8x integer scale at 3840x2160 and 6x integer scale at 1920x1080
layout(std140, set = 0, binding = 0) uniform UBO
{
	mat4 MVP;
	float HSM_VIEWPORT_ZOOM;
	float iscans;
	float vga_mode;
	float hiscan;
	float HSM_CURVATURE_2D_SCALE_LONG_AXIS;
	float HSM_CURVATURE_2D_SCALE_SHORT_AXIS;
	float HSM_GLOBAL_CORNER_RADIUS;
	float HSM_BZL_WIDTH;
	float HSM_BZL_HEIGHT;
	float GAMMA_INPUT;
	float gamma_out;
	float post_br;
	float post_br_affect_black_level;
} global;

#define DEFAULT_CRT_GAMMA 2.4
#define DEFAULT_SRGB_GAMMA 2.2

#define DEFAULT_SCREEN_HEIGHT 0.8297
#define DEFAULT_SCREEN_HEIGHT_PORTRAIT_MULTIPLIER (DEFAULT_SCREEN_HEIGHT - 0.4792) / DEFAULT_SCREEN_HEIGHT

#define SHOW_ON_DUALSCREEN_MODE_BOTH 0
#define SHOW_ON_DUALSCREEN_MODE_SCREEN_1 1
#define SHOW_ON_DUALSCREEN_MODE_SCREEN_2 2

#define FOLLOW_LAYER_VIEWPORT 0
#define FOLLOW_LAYER_TUBE_DIFFUSE 1
#define FOLLOW_LAYER_BEZEL_OUTSIDE 2
#define FOLLOW_LAYER_BG 3
#define FOLLOW_LAYER_DEVICE 4
#define FOLLOW_LAYER_DECAL 5
#define FOLLOW_LAYER_CAB_GLASS 6
#define FOLLOW_LAYER_TOP 7

const float FOLLOW_MODE_SCALE_AND_POS = 0;
const float FOLLOW_MODE_EXACT = 1;

#define TEXTURE_ASPECT_MODE_VIEWPORT 0
#define TEXTURE_ASPECT_MODE_EXPLICIT 1
#define TEXTURE_ASPECT_MODE_4_3 2
#define TEXTURE_ASPECT_MODE_3_4 3
#define TEXTURE_ASPECT_MODE_16_9 4
#define TEXTURE_ASPECT_MODE_9_16 5

const float NEGATIVE_CROP_EXPAND_MULTIPLIER = 0.5;
const float MAX_NEGATIVE_CROP = 0.5;

#define DEFAULT_UNCORRECTED_SCREEN_SCALE vec2(1.10585, 0.8296)
#define DEFAULT_UNCORRECTED_BEZEL_SCALE vec2(1.2050, 0.9110)

float DEFAULT_SCREEN_ASPECT = DEFAULT_UNCORRECTED_SCREEN_SCALE.x / DEFAULT_UNCORRECTED_SCREEN_SCALE.y;
float DEFAULT_BEZEL_ASPECT = DEFAULT_UNCORRECTED_BEZEL_SCALE.x / DEFAULT_UNCORRECTED_BEZEL_SCALE.y;

vec2 DEFAULT_SCREEN_SCALE = vec2(0);
vec2 DEFAULT_BEZEL_SCALE = vec2(0);

#define DEFAULT_SCREEN_CORNER_RADIUS 10

int INFOCACHE_MAX_INDEX = 4;

bool CACHE_INFO_CHANGED = false;
const float CURRENT_FRAME_FROM_CACHE_INFO = 0;

const float TUBE_DIFFUSE_MASK = 0;
const float TUBE_MASK = 0;
const float BEZEL_MASK = 0;
const float INSIDE_BEZEL_MASK = 0;
const float OUTSIDE_TUBE_MASK_FOR_IMAGE = 0;
const float FRAME_MASK = 0;
const float FRAME_MASK_FOR_IMAGE = 0;
const float OUTSIDE_BEZEL_MASK = 0;
const float OUTSIDE_FRAME_MASK_FOR_IMAGE = 0;
const float OUTSIDE_FRAME_MASK = 0;
const float CUTOUT_MASK = 0;

const float SCREEN_INDEX = 1;

const float SCREEN_ASPECT = 1;
vec2 SCREEN_SCALE = vec2(1);
vec2 SCREEN_SCALE_WITH_ZOOM = vec2(1);
vec2 SCREEN_POS_OFFSET = vec2(0.15);
vec2 SCREEN_SCALE_2ND_SCREEN = vec2(1);

vec2 SCREEN_POS_OFFSET_1ST_SCREEN = vec2(0.15);
vec2 SCREEN_POS_OFFSET_2ND_SCREEN = vec2(0.15);

vec2 VIEWPORT_SCALE = vec2(1);
vec2 VIEWPORT_POS = vec2(1);
vec2 TUBE_SCALE = vec2(1);
vec2 TUBE_DIFFUSE_SCALE = vec2(1);
const float TUBE_DIFFUSE_ASPECT = 1;

vec2 TUBE_DIFFUSE_SCALE_1ST_SCREEN = vec2(1);
vec2 TUBE_DIFFUSE_SCALE_2ND_SCREEN = vec2(1);

vec2 FRAME_SCALE = vec2(1);

vec2 BEZEL_OUTSIDE_SCALE = vec2(0.5);
vec2 BACKGROUND_SCALE = vec2(0.5);
vec2 LED_SCALE = vec2(0.5);
vec2 DEVICE_SCALE = vec2(0.5);
vec2 DEVICELED_SCALE = vec2(0.5);
vec2 DECAL_SCALE = vec2(0.5);
vec2 CAB_GLASS_SCALE = vec2(0.5);
vec2 TOP_IMAGE_SCALE = vec2(0.5);

const float AVERAGE_LUMA = 0;
const float USE_VERTICAL_SCANLINES = 0;
const float SAMPLING_SCANLINE_DIR_MULT = 0;
const float SAMPLING_OPPOSITE_DIR_MULT = 0;

vec2 CORE_SIZE = vec2(1);

vec2 ROTATED_CORE_ORIGINAL_SIZE = vec2(1);
vec2 ROTATED_CORE_PREPPED_SIZE = vec2(1);
vec2 ROTATED_DEREZED_SIZE = vec2(1);

vec2 CROPPED_UNROTATED_SIZE = vec2(1);
vec2 CROPPED_UNROTATED_SIZE_WITH_RES_MULT = vec2(1);
vec2 CROPPED_ROTATED_SIZE = vec2(1);
vec2 CROPPED_ROTATED_SIZE_WITH_RES_MULT = vec2(1);
vec2 CROPPED_ROTATED_SIZE_WITH_RES_MULT_FEEDBACK = vec2(1);
vec2 SAMPLE_AREA_START_PIXEL_COORD = vec2(1);

vec2 SCREEN_SIZE = vec2(1);

vec2 VIEWPORT_UNSCALED_COORD = vec2(0.5);
vec2 SCREEN_COORD = vec2(0.5);
vec2 TUBE_COORD = vec2(0.5);
vec2 TUBE_DIFFUSE_COORD = vec2(0.5);
vec2 TUBE_DIFFUSE_COORD_MIXED_POS = vec2(0.5);
vec2 BEZEL_OUTSIDE_COORD = vec2(0.5);
vec2 BACKGROUND_COORD = vec2(0.5);
vec2 DEVICE_COORD = vec2(0.5);
vec2 DEVICELED_COORD = vec2(0.5);
vec2 LED_COORD = vec2(0.5);
vec2 DECAL_COORD = vec2(0.5);
vec2 CAB_GLASS_COORD = vec2(0.5);
vec2 TOP_IMAGE_COORD = vec2(0.5);

vec2 SCREEN_CURVED_COORD = vec2(0.5);
vec2 TUBE_CURVED_COORD = vec2(0.5);
vec2 TUBE_DIFFUSE_CURVED_COORD = vec2(0.5);
vec2 BEZEL_OUTSIDE_CURVED_COORD = vec2(0.5);
vec2 FRAME_OUTSIDE_CURVED_COORD = vec2(0.5);

vec2 BACKGROUND_CURVED_COORD = vec2(0.5);
vec2 LED_CURVED_COORD = vec2(0.5);
vec2 DEVICE_CURVED_COORD = vec2(0.5);
vec2 DEVICELED_CURVED_COORD = vec2(0.5);
vec2 DECAL_CURVED_COORD = vec2(0.5);
vec2 CAB_GLASS_CURVED_COORD = vec2(0.5);
vec2 TOP_IMAGE_CURVED_COORD = vec2(0.5);
const float HSM_RESOLUTION_DEBUG_ON = (0.0);

#pragma parameter GAMMA_INPUT   							"          Gamma In (Game Embedded Gamma) Def 2.4" 2.4 0.1 5 0.05
#define GAMMA_INPUT global.GAMMA_INPUT

#pragma parameter gamma_out   								"          Gamma Out (Electron Gun Gamma) Def 2.4" 2.4 0.1 5 0.05
#define HSM_GAMMA_OUT_CRT global.gamma_out

#pragma parameter post_br                                   "          Post CRT Brightness" 1 0.01 5 0.01
#define HSM_POST_CRT_BRIGHTNESS global.post_br

#pragma parameter post_br_affect_black_level                "          Post CRT Brightness Affects Grade Black Level" 100 0 100 10
#define HSM_POST_CRT_BRIGHTNESS_AFFECT_BLACK_LEVEL global.post_br_affect_black_level / 100
const float HSM_GLOBAL_GRAPHICS_BRIGHTNESS = (100.0) / 100;
const float HSM_STATIC_LAYERS_GAMMA = (1.0);
const float HSM_AMBIENT_LIGHTING_OPACITY = (0.0) / 100;
const float HSM_AMBIENT1_OPACITY = (100.0) / 100 * (0.0) / 100;
const float HSM_AMBIENT2_OPACITY = (100.0) / 100 * (0.0) / 100;
const float HSM_AMBIENT_LIGHTING_SWAP_IMAGE_MODE = (0.0);
const float HSM_SINDEN_BORDER_ON = (0.0);
const float HSM_SINDEN_BORDER_BRIGHTNESS = (60.0) / 100;
const float HSM_SINDEN_BORDER_THICKNESS = (2.0) / 100;
const float HSM_SINDEN_BORDER_EMPTY_TUBE_COMPENSATION = (0.0);

#pragma parameter HSM_VIEWPORT_ZOOM									"          Viewport Zoom"  100 10 500 0.2
float HSM_VIEWPORT_ZOOM = global.HSM_VIEWPORT_ZOOM / 100;
const float HSM_VIEWPORT_ZOOM_MASK = (0.0);
const float HSM_VIEWPORT_POSITION_X = -1 * (0.0) / 1000;
const float HSM_VIEWPORT_POSITION_Y = -1 * (0.0) / 1000;
const float HSM_FLIP_VIEWPORT_VERTICAL = -((0.0) * 2 - 1);
const float HSM_FLIP_VIEWPORT_HORIZONTAL = -((0.0) * 2 - 1);

const float HSM_FLIP_CORE_VERTICAL = -((0.0) * 2 - 1);

const float HSM_FLIP_CORE_HORIZONTAL = -((0.0) * 2 - 1);
const float HSM_ROTATE_CORE_IMAGE = (0.0);
const float HSM_ASPECT_RATIO_ORIENTATION = (0.0);
const float HSM_ASPECT_RATIO_MODE = (0.0);
const float HSM_ASPECT_RATIO_EXPLICIT = (1.3333);
#define HSM_INT_SCALE_MODE (0.0)
const float HSM_VERTICAL_PRESET = (0.0);
const float HSM_INT_SCALE_MAX_HEIGHT = (89.0) / 100;
#define HSM_INT_SCALE_MULTIPLE_OFFSET (0.0)
#define HSM_INT_SCALE_MULTIPLE_OFFSET_LONG (0.0)
const float HSM_NON_INTEGER_SCALE = (82.97) / 100;
const float HSM_USE_PHYSICAL_SIZE_FOR_NON_INTEGER = (0.0);
const float HSM_PHYSICAL_MONITOR_ASPECT_RATIO = (1.77);
const float HSM_PHYSICAL_MONITOR_DIAGONAL_SIZE = (27.0);
const float HSM_PHYSICAL_SIM_TUBE_DIAGONAL_SIZE = (18.1);
const float HSM_USE_IMAGE_FOR_PLACEMENT = (0.0);
const float HSM_PLACEMENT_IMAGE_USE_HORIZONTAL = (0.0);
const float HSM_PLACEMENT_IMAGE_MODE = (0.0);
const float HSM_NON_INTEGER_SCALE_OFFSET = (100.0) / 100;
const float HSM_USE_SNAP_TO_CLOSEST_INT_SCALE = (0.0);
const float HSM_SNAP_TO_CLOSEST_INT_SCALE_TOLERANCE = HSM_USE_SNAP_TO_CLOSEST_INT_SCALE > 0.5 ? (20.0) / 100 : 0;
const float HSM_SCREEN_POSITION_X = (0.0) / 1000;
const float HSM_SCREEN_POSITION_Y = -1 * (0.0) / 1000;
const float HSM_CROP_MODE = (2.0);
const float HSM_CROP_PERCENT_ZOOM = (0.0) / 100;
const float HSM_CROP_PERCENT_TOP = (0.0) / 100;
const float HSM_CROP_PERCENT_BOTTOM = (0.0) / 100;
const float HSM_CROP_PERCENT_LEFT = (0.0) / 100;
const float HSM_CROP_PERCENT_RIGHT = (0.0) / 100;
const float HSM_CROP_BLACK_THRESHOLD = (0.0) / 100;
#pragma parameter GSHARP_DREZ_TITLE 	    "[ --- DREZ DOWNSAMPLE FILTER - GUEST.R G-SHARP RESAMPLER --- ]:"  0 0 0.01 0.01
const float HSM_CORE_RES_SAMPLING_MULT_SCANLINE_DIR = (600.0) / 100;
const float HSM_DOWNSAMPLE_BLUR_SCANLINE_DIR = (0.0) / 100;
const float HSM_CORE_RES_SAMPLING_MULT_OPPOSITE_DIR = (100.0) / 100;
const float HSM_DOWNSAMPLE_BLUR_OPPOSITE_DIR = (30.0) / 100;

#pragma parameter SHARPEN_EMPTY_LINE							" " 0 0 0.001 0.001
#pragma parameter SHARPEN_TITLE  	"[ FAST SHARPEN - GUEST.R ]:"         			0.00 0.0 2.00 0.05
#pragma parameter SHARPEN_ON  		"          FSharpen - ON"       		1 0 1 1
#pragma parameter CSHARPEN          "          FSharpen - Sharpen strength"         0.00 0.0 5.00 0.10
#pragma parameter CCONTR            "          FSharpen - Sharpen Contrast/Ringing" 0.05 0.0 0.25 0.01
#pragma parameter CDETAILS          "          FSharpen - Details sharpened"        1.00 0.0 1.00 0.05
#pragma parameter DEBLUR            "          FSharpen - Deblur Strength (For NTSC Only)"          1.00 1.0 7.00 0.25
const float HSM_SCANLINE_DIRECTION = (0.0);

#pragma parameter hiscan "          High Resolution Scanlines (ScaleFx or XBR Only)" 0.0 0.0 1.0 1.0
#define hiscan        global.hiscan

#pragma parameter no_scanlines                                      "          No-Scanline Mode (Guest Advanced Only)" 0.0 0.0 1.5 0.05
#define HSM_INTERLACE_MODE (4.0)
#define HSM_INTERLACE_TRIGGER_RES (375.0)
#define HSM_INTERLACE_EFFECT_SMOOTHNESS_INTERS (0.0) / 200
#define HSM_INTERLACE_SCANLINE_EFFECT (0.2) / 100

#pragma parameter iscans 				                            "          Interlace (Scanline) Saturation" 0.25 0 1 0.05
#define iscans global.iscans

#pragma parameter vga_mode                                          "          VGA Single/Double Scan mode" 0.0 0.0 1.0 1.0
#define vga_mode  global.vga_mode
#define HSM_FAKE_SCANLINE_MODE (2.0)
#define HSM_FAKE_SCANLINE_OPACITY (0.0) / 100
#define HSM_FAKE_SCANLINE_RES_MODE (1.0)
#define HSM_FAKE_SCANLINE_RES (240.0)
#define HSM_FAKE_SCANLINE_INT_SCALE (1.0)
#define HSM_FAKE_SCANLINE_ROLL (0.0) / 100
#define HSM_FAKE_SCANLINE_CURVATURE (0.0) / 100

#ifndef HSM_FAKE_SCANLINE_BRIGHTNESS_CUTOFF
	#define HSM_FAKE_SCANLINE_BRIGHTNESS_CUTOFF 3
#endif
#define HSM_OVERSCAN_AMOUNT        ((0.0) / 100)
#define HSM_OVERSCAN_X        (HSM_OVERSCAN_AMOUNT + (0.0) / 100)
#define HSM_OVERSCAN_Y        (HSM_OVERSCAN_AMOUNT + (0.0) / 100)
#define HSM_OVERSCAN_RASTER_BLOOM_ON        (0.0)
#define HSM_OVERSCAN_RASTER_BLOOM_MODE           (2.0)
#define HSM_OVERSCAN_RASTER_BLOOM_AMOUNT        (5.0) / 100
#define HSM_OVERSCAN_RASTER_BLOOM_NEUTRAL_RANGE           (0.3)
#define HSM_OVERSCAN_RASTER_BLOOM_NEUTRAL_RANGE_CENTER           (0.5)

const float HSM_USE_GEOM = 0;
const float HSM_CURVATURE_MODE = (1.0);

#pragma parameter HSM_CURVATURE_2D_SCALE_LONG_AXIS 					"          2D Curvature on Long Axis" 100 5 400 5
#define HSM_CURVATURE_2D_SCALE_LONG_AXIS global.HSM_CURVATURE_2D_SCALE_LONG_AXIS / 100

#pragma parameter HSM_CURVATURE_2D_SCALE_SHORT_AXIS 				"          2D Curvature on Short Axis" 100 5 400 5
#define HSM_CURVATURE_2D_SCALE_SHORT_AXIS global.HSM_CURVATURE_2D_SCALE_SHORT_AXIS / 100
const float HSM_CURVATURE_3D_RADIUS = (200.0) / 100;
const float HSM_CURVATURE_3D_VIEW_DIST = (150.0) / 100;
const float HSM_CURVATURE_3D_TILT_ANGLE_X = (0.0) / 100;
const float HSM_CURVATURE_3D_TILT_ANGLE_Y = (0.0) / 100;
const float HSM_CRT_CURVATURE_SCALE = (100.0) / 100;
#define HSM_SIGNAL_NOISE_ON (0.0)
#define HSM_SIGNAL_NOISE_AMOUNT (0.2)
#define HSM_SIGNAL_NOISE_BLACK_LEVEL (100.0) / 100
#define HSM_SIGNAL_NOISE_SIZE_MODE (0.0)
#define HSM_SIGNAL_NOISE_SIZE_MULT (0.5)
#define HSM_SIGNAL_NOISE_TYPE (0.0)
#define HSM_ANTI_FLICKER_ON (0.0)
#define HSM_ANTI_FLICKER_THRESHOLD (25.0) / 100
const float HSM_CACHE_GRAPHICS_ON = (1.0);
const float HSM_CACHE_UPDATE_INDICATOR_MODE = (2.0);
const float HSM_AB_COMPARE_SHOW_MODE = (0.0);
const float HSM_AB_COMPARE_AREA = (0.0);
const float HSM_AB_COMPARE_SPLIT_POSITION = (50.0) / 100;
const float HSM_AB_COMPARE_FREEZE_CRT_TUBE = (0.0);
const float HSM_AB_COMPARE_FREEZE_GRAPHICS = (0.0);
const float HSM_SHOW_PASS_INDEX = (0.0);
const float HSM_SHOW_PASS_APPLY_SCREEN_COORD = (1.0);
const float HSM_SHOW_PASS_ALPHA = (0.0);
#define HSM_SCREEN_VIGNETTE_ON (1.0)
const float HSM_SCREEN_VIGNETTE_DUALSCREEN_VIS_MODE = (0.0);
#define HSM_SCREEN_VIGNETTE_STRENGTH (1 - (40.0) / 100) * 50
#define HSM_SCREEN_VIGNETTE_POWER (26.0) / 100
#define HSM_SCREEN_VIGNETTE_IN_REFLECTION (100.0) / 100
#define HSM_MONOCHROME_MODE (0.0)
#define HSM_MONOCHROME_BRIGHTNESS (100.0) / 100
#define HSM_MONOCHROME_GAMMA (1.0)
#define HSM_MONOCHROME_HUE_OFFSET ((0.0) / 360)
#define HSM_MONOCHROME_SATURATION ((100.0) / 100)
const float HSM_MONOCHROME_DUALSCREEN_VIS_MODE = (0.0);
#define HSM_TUBE_DIFFUSE_FORCE_ASPECT (1.0)
#define HSM_TUBE_EXPLICIT_ASPECT (1.3333)
#define HSM_TUBE_EMPTY_THICKNESS (0.7 * (0.0) / 100)
#define HSM_TUBE_EMPTY_THICKNESS_X_SCALE ((100.0) / 100)
#define HSM_SCREEN_CORNER_RADIUS_SCALE ((100.0) / 100)
const float HSM_TUBE_DIFFUSE_MODE = (0.0);
const float HSM_TUBE_DIFFUSE_IMAGE_AMOUNT = (100.0) / 100;
const float HSM_TUBE_DIFFUSE_IMAGE_DUALSCREEN_VIS_MODE = (0.0);
const float HSM_TUBE_DIFFUSE_IMAGE_COLORIZE_ON = (0.0);
const float HSM_TUBE_DIFFUSE_IMAGE_HUE = (0.0) / 360;
const float HSM_TUBE_DIFFUSE_IMAGE_SATURATION = (100.0) / 100;
const float HSM_TUBE_DIFFUSE_IMAGE_BRIGHTNESS = (15.0) / 100;
const float HSM_TUBE_DIFFUSE_IMAGE_GAMMA = (1.0);
const float HSM_TUBE_DIFFUSE_IMAGE_AMBIENT_LIGHTING = (100.0) / 100;
const float HSM_TUBE_DIFFUSE_IMAGE_AMBIENT2_LIGHTING = (0.0) / 100;
const float HSM_TUBE_DIFFUSE_IMAGE_SCALE = (140.0) / 100;
const float HSM_TUBE_DIFFUSE_IMAGE_SCALE_X = (100.0) / 100;
const float HSM_TUBE_DIFFUSE_IMAGE_ROTATION = (0.0);
const float HSM_TUBE_SHADOW_IMAGE_ON = (1.0);
const float HSM_TUBE_SHADOW_IMAGE_OPACITY = (60.0) / 100;
const float HSM_TUBE_SHADOW_IMAGE_POS_X = (0.0) / 100;
const float HSM_TUBE_SHADOW_IMAGE_POS_Y = (9.0) / 100;
const float HSM_TUBE_SHADOW_IMAGE_SCALE_X = (122.0) / 100;
const float HSM_TUBE_SHADOW_IMAGE_SCALE_Y = (130.0) / 100;
const float HSM_TUBE_SHADOW_CURVATURE_SCALE = (300.0) / 100;
const float HSM_TUBE_STATIC_REFLECTION_IMAGE_ON = (0.0);
const float HSM_TUBE_STATIC_REFLECTION_IMAGE_DUALSCREEN_VIS_MODE = (0.0);
const float HSM_TUBE_STATIC_REFLECTION_IMAGE_OPACITY = (14.0) / 100;
const float HSM_TUBE_STATIC_OPACITY_DIFFUSE_MULTIPLY = (25.0) / 100;
const float HSM_TUBE_STATIC_BLACK_LEVEL = (25.0) / 1000 + 1;
const float HSM_TUBE_STATIC_AMBIENT_LIGHTING = (60.0) / 100;
const float HSM_TUBE_STATIC_AMBIENT2_LIGHTING = (0.0) / 100;
const float HSM_TUBE_STATIC_SCALE = (120.0) / 100.0;
const float HSM_TUBE_STATIC_SCALE_X = (100.0) / 100.0;
const float HSM_TUBE_STATIC_POS_X = (10.0) / -1000;
const float HSM_TUBE_STATIC_POS_Y = (10.0) / 1000;
const float HSM_TUBE_STATIC_SHADOW_OPACITY = (0.0) / 100;
const float HSM_TUBE_STATIC_DITHER_SAMPLES = (0.0);
const float HSM_TUBE_STATIC_DITHER_DISTANCE = (5.0);
const float HSM_TUBE_STATIC_DITHER_AMOUNT = (0.6);
const float HSM_TUBE_OPACITY = (100.0) / 100;
#define HSM_CRT_BLEND_MODE (1.0)
#define HSM_CRT_BLEND_AMOUNT (100.0) / 100
const float HSM_TUBE_COLORED_GEL_IMAGE_ON = (0.0);
const float HSM_TUBE_COLORED_GEL_IMAGE_SCALE = (100.0) / 100;
const float HSM_TUBE_COLORED_GEL_IMAGE_FLIP_HORIZONTAL = -((0.0) * 2 - 1);
const float HSM_TUBE_COLORED_GEL_IMAGE_FLIP_VERTICAL = -((0.0) * 2 - 1);
const float HSM_TUBE_COLORED_GEL_IMAGE_DUALSCREEN_VIS_MODE = (0.0);
const float HSM_TUBE_COLORED_GEL_IMAGE_MULTIPLY_AMOUNT = (90.0) / 100;
const float HSM_TUBE_COLORED_GEL_IMAGE_ADDITIVE_AMOUNT = (0.0) / 100;
const float HSM_TUBE_COLORED_GEL_IMAGE_NORMAL_AMOUNT = (15.0) / 100;
const float HSM_TUBE_COLORED_GEL_IMAGE_TRANSPARENCY_THRESHOLD = (23.0) / 100;
const float HSM_TUBE_COLORED_GEL_IMAGE_NORMAL_BRIGHTNESS = (100.0) / 100;
const float HSM_TUBE_COLORED_GEL_IMAGE_NORMAL_VIGNETTE = (0.0) / 100;
const float HSM_TUBE_COLORED_GEL_IMAGE_FAKE_SCANLINE_AMOUNT = (0.0) / 100;
const float HSM_TUBE_COLORED_GEL_IMAGE_AMBIENT_LIGHTING = (100.0) / 100;
const float HSM_TUBE_COLORED_GEL_IMAGE_AMBIENT2_LIGHTING = (0.0) / 100;

const float HSM_SHOW_CRT_ON_TOP_OF_COLORED_GEL = 0;

#pragma parameter HSM_GLOBAL_CORNER_RADIUS 							"          Global Corner Radius - Def 10" 10 4 500 2
#define HSM_GLOBAL_CORNER_RADIUS global.HSM_GLOBAL_CORNER_RADIUS
#define HSM_TUBE_BLACK_EDGE_CORNER_RADIUS_SCALE (100.0) / 100
#define HSM_TUBE_BLACK_EDGE_SHARPNESS (70.0) / 100
#define HSM_TUBE_BLACK_EDGE_CURVATURE_SCALE (100.0) / 100
#define HSM_TUBE_BLACK_EDGE_THICKNESS (0.7 * (100.0) / 100)
#define HSM_TUBE_BLACK_EDGE_THICKNESS_X_SCALE ((100.0) / 100)
const float HSM_DUALSCREEN_MODE = (0.0);
const float HSM_DUALSCREEN_CORE_IMAGE_SPLIT_MODE = (1.0);
const float HSM_DUALSCREEN_CORE_IMAGE_SWAP_SCREENS = (0.0);
const float HSM_DUALSCREEN_CORE_IMAGE_SPLIT_OFFSET = (0.0) / 1000;
const float HSM_DUALSCREEN_VIEWPORT_SPLIT_LOCATION = (0.0) / 1000;
const float HSM_DUALSCREEN_SHIFT_POSITION_WITH_SCALE = (1.0);
const float HSM_DUALSCREEN_POSITION_OFFSET_BETWEEN_SCREENS = (0.0) / 1000;
const float HSM_2ND_SCREEN_ASPECT_RATIO_MODE = (0.0);
const float HSM_2ND_SCREEN_INDEPENDENT_SCALE = (0.0);
const float HSM_2ND_SCREEN_SCALE_OFFSET = (100.0) / 100;
const float HSM_2ND_SCREEN_POS_X = (0.0) / 1000;
const float HSM_2ND_SCREEN_POS_Y = (0.0) / 1000;
const float HSM_2ND_SCREEN_CROP_PERCENT_ZOOM = (0.0) / 100;
const float HSM_2ND_SCREEN_CROP_PERCENT_TOP = (0.0) / 100;
const float HSM_2ND_SCREEN_CROP_PERCENT_BOTTOM = (0.0) / 100;
const float HSM_2ND_SCREEN_CROP_PERCENT_LEFT = (0.0) / 100;
const float HSM_2ND_SCREEN_CROP_PERCENT_RIGHT = (0.0) / 100;
const float HSM_SCREEN_REFLECTION_SCALE = (100.0) / 100;
const float HSM_SCREEN_REFLECTION_POS_X = (0.0) / 600;
const float HSM_SCREEN_REFLECTION_POS_Y = (0.0) / 600;
const float HSM_AMBIENT1_HUE = (0.0) / 360;
const float HSM_AMBIENT1_SATURATION = (100.0) / 100;
const float HSM_AMBIENT1_VALUE = (120.0) / 100;
const float HSM_AMBIENT1_CONTRAST = (100.0) / 100;
const float HSM_AMBIENT1_SCALE_KEEP_ASPECT = (1.0);
const float HSM_AMBIENT1_SCALE_INHERIT_MODE = (2.0);
const float HSM_AMBIENT1_SCALE = (250.0) / 100;
const float HSM_AMBIENT1_SCALE_X = (100.0) / 100;
const float HSM_AMBIENT1_ROTATE = (0.0);
const float HSM_AMBIENT1_MIRROR_HORZ = (0.0);
const float HSM_AMBIENT1_POS_INHERIT_MODE = (1.0);
const float HSM_AMBIENT1_POSITION_X = (0.0) / -1000;
const float HSM_AMBIENT1_POSITION_Y = -1 * (0.0) / -1000;

const float HSM_AMBIENT1_DITHERING_SAMPLES = 0;
const float HSM_AMBIENT2_HUE = (0.0) / 360;
const float HSM_AMBIENT2_SATURATION = (100.0) / 100;
const float HSM_AMBIENT2_VALUE = (100.0) / 100;
const float HSM_AMBIENT2_CONTRAST = (100.0) / 100;
const float HSM_AMBIENT2_SCALE_KEEP_ASPECT = (0.0);
const float HSM_AMBIENT2_SCALE_INHERIT_MODE = (1.0);
const float HSM_AMBIENT2_SCALE = (100.0) / 100;
const float HSM_AMBIENT2_SCALE_X = (100.0) / 100;
const float HSM_AMBIENT2_ROTATE = (0.0);
const float HSM_AMBIENT2_MIRROR_HORZ = (0.0);
const float HSM_AMBIENT2_POS_INHERIT_MODE = (1.0);
const float HSM_AMBIENT2_POSITION_X = (0.0) / -1000;
const float HSM_AMBIENT2_POSITION_Y = -1 * (0.0) / -1000;
#define HSM_BZL_USE_INDEPENDENT_SCALE (0.0)
#define HSM_BZL_INDEPENDENT_SCALE (82.97) / 100
#define HSM_BZL_USE_INDEPENDENT_CURVATURE (0.0)
#define HSM_BZL_INDEPENDENT_CURVATURE_SCALE_LONG_AXIS (100.0) / 100
#define HSM_BZL_INDEPENDENT_CURVATURE_SCALE_SHORT_AXIS (100.0) / 100
const float HSM_BZL_OPACITY = (100.0) / 100;
const float HSM_BZL_BLEND_MODE = (1.0);

#pragma parameter HSM_BZL_WIDTH 						            "          Width - Def 125" 125 -250 5000 1
float HSM_BZL_WIDTH = global.HSM_BZL_WIDTH * 0.0008624;

#pragma parameter HSM_BZL_HEIGHT 					                "          Height" 100 -250 5000 1
float HSM_BZL_HEIGHT = global.HSM_BZL_HEIGHT * 0.0008732;
#define HSM_BZL_SCALE_OFFSET (100.0) / 100
#define HSM_BZL_INNER_CURVATURE_SCALE (100.0) / 100
const float HSM_BZL_INNER_CORNER_RADIUS_SCALE = (80.0) / 100;

#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
layout(location = 0) out vec2 vTexCoord;

void main()
{
   gl_Position = global.MVP * Position;
   vTexCoord = TexCoord;
}

#pragma stage fragment
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
layout(set = 0, binding = 2) uniform sampler2D Original;

void main()
{
	FragColor = texture(Original, vTexCoord);
	return;
}
