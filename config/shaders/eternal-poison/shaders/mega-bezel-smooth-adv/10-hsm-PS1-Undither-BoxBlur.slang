#version 450
// Made by tools/freeze_shader.py from hsm-PS1-Undither-BoxBlur.slang (libretro slang-shaders, Mega Bezel): most parameters as
// constants (docs/SHADERS.md, "Trimmed presets"). Do not edit: run tools/make_presets.py again.
// The notices of the files it was made from:
//Blend 4 pixels together by sampling between them with linear interpolation
layout(push_constant) uniform Push
{
	vec4 SourceSize;
	float PS1_BOX_BLUR_MODE;
	float PS1_BOX_BLUR_BLEND;
} params;

layout(std140, set = 0, binding = 0) uniform UBO
{
	mat4 MVP;
} global;
#pragma parameter PS1_BOXBLUR_TITLE		"[ --- PS1 BOX BLUR --- ]:" 0 0 0.01 0.01

#pragma parameter PS1_BOX_BLUR_MODE     "          Box Blur ON" 0.0 0.0 1.0 1.0
#define PS1_BOX_BLUR_MODE params.PS1_BOX_BLUR_MODE

#pragma parameter PS1_BOX_BLUR_BLEND     "          Blend Amount" 100 0.0 100 10.0
#define PS1_BOX_BLUR_BLEND params.PS1_BOX_BLUR_BLEND / 100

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
layout(set = 0, binding = 2) uniform sampler2D Source;

void main()
{
    vec4 orig_pass_full = texture(Source, vTexCoord);
    if (PS1_BOX_BLUR_MODE < 0.5)
    {
        FragColor = orig_pass_full;
        return;
    }

    vec3 OriginPass  = orig_pass_full.xyz;

    vec2 SquareBlend = (vTexCoord * params.SourceSize.xy - 0.5) * params.SourceSize.zw;

    vec2 HorizoBlend = (vTexCoord * params.SourceSize.xy - vec2(0.5,0.0)) * params.SourceSize.zw;
    vec3 SquarePass  = texture(Source, SquareBlend).xyz;
    vec3 HorizoPass  = texture(Source, HorizoBlend).xyz;

    vec3 SquareEdge = texture(Source, (SquareBlend * params.SourceSize.xy + vec2( 0.0, 1.0)) * params.SourceSize.zw).xyz +
                      texture(Source, (SquareBlend * params.SourceSize.xy + vec2( 1.0, 0.0)) * params.SourceSize.zw).xyz +
                      texture(Source, (SquareBlend * params.SourceSize.xy + vec2( 1.0, 1.0)) * params.SourceSize.zw).xyz;
    SquareEdge      = abs((SquareEdge / 3.0) - SquarePass);

    float SquareEdgeMask = 1.0-pow(1.0-pow(1.0-max(SquareEdge.x,max(SquareEdge.y,SquareEdge.z)),30.0),2.0);

    vec3 HorizoEdge = texture(Source, (HorizoBlend * params.SourceSize.xy + vec2( 0.0, 1.0)) * params.SourceSize.zw).xyz +
                      texture(Source, (HorizoBlend * params.SourceSize.xy + vec2( 1.0, 0.0)) * params.SourceSize.zw).xyz +
                      texture(Source, (HorizoBlend * params.SourceSize.xy + vec2( 1.0, 1.0)) * params.SourceSize.zw).xyz;
    HorizoEdge      = abs((HorizoEdge / 3.0) - HorizoPass);

    float HorizoEdgeMask = 1.0-pow(1.0-pow(1.0-max(HorizoEdge.x,max(HorizoEdge.y,HorizoEdge.z)),10.0),2.0);

    vec3 Result = mix(HorizoPass,SquarePass,SquareEdgeMask);

    Result      = mix(OriginPass,Result,HorizoEdgeMask);

    FragColor = vec4(mix(OriginPass, Result, PS1_BOX_BLUR_BLEND), 1);
}
