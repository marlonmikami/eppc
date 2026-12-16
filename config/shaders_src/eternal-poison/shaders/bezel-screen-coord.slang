#version 450

// Eternal Poison Recomp (2026-12-15): where each window pixel falls on Mega Bezel's
// curved TV screen: xy = the curved coordinate in the game picture, zw = the flat one
// (outside 0..1: not the screen). The bezel versions of our CRT shaders draw with it.
// Uses Mega Bezel's functions (HyperspaceMadness, GPL version 3 or later; this file too).

#define IS_NO_REFLECT_PRESET
#include "../../bezel/Mega_Bezel/shaders/base/common/globals-and-screen-scale-params.inc"
#include "../../bezel/Mega_Bezel/shaders/base/common/common-functions.inc"

#pragma format R32G32B32A32_SFLOAT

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
layout(set = 0, binding = 1) uniform sampler2D InfoCachePass;

void main()
{
    HSM_UpdateGlobalScreenValuesFromCache(InfoCachePass, vTexCoord);
    vec2 curved = vec2(0.5);
    vec2 pos = HSM_GetCrtShaderFinalCoord(SCREEN_COORD, SCREEN_SCALE, 0.5, curved);
    FragColor = vec4(pos, SCREEN_COORD);
}
