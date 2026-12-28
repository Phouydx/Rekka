// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Glow around bright areas. The picture is halved several times and added back up, which gives a
// wide, soft glow for little work.

#include "ReShade.fxh"

uniform float Intensity <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Strength";
> = 0.25;
uniform float Threshold <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Threshold";
    ui_tooltip = "Only areas brighter than this glow.";
> = 0.7;
uniform float Radius <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Size";
> = 0.6;

namespace RL_Bloom
{
texture Down1 { Width = BUFFER_WIDTH / 2; Height = BUFFER_HEIGHT / 2; Format = RG11B10F; };
sampler sDown1 { Texture = Down1; };
texture Down2 { Width = BUFFER_WIDTH / 4; Height = BUFFER_HEIGHT / 4; Format = RG11B10F; };
sampler sDown2 { Texture = Down2; };
texture Down3 { Width = BUFFER_WIDTH / 8; Height = BUFFER_HEIGHT / 8; Format = RG11B10F; };
sampler sDown3 { Texture = Down3; };
texture Down4 { Width = BUFFER_WIDTH / 16; Height = BUFFER_HEIGHT / 16; Format = RG11B10F; };
sampler sDown4 { Texture = Down4; };
texture Down5 { Width = BUFFER_WIDTH / 32; Height = BUFFER_HEIGHT / 32; Format = RG11B10F; };
sampler sDown5 { Texture = Down5; };
texture Up1 { Width = BUFFER_WIDTH / 2; Height = BUFFER_HEIGHT / 2; Format = RG11B10F; };
sampler sUp1 { Texture = Up1; };
texture Up2 { Width = BUFFER_WIDTH / 4; Height = BUFFER_HEIGHT / 4; Format = RG11B10F; };
sampler sUp2 { Texture = Up2; };
texture Up3 { Width = BUFFER_WIDTH / 8; Height = BUFFER_HEIGHT / 8; Format = RG11B10F; };
sampler sUp3 { Texture = Up3; };
texture Up4 { Width = BUFFER_WIDTH / 16; Height = BUFFER_HEIGHT / 16; Format = RG11B10F; };
sampler sUp4 { Texture = Up4; };

float3 Shrink(sampler source, float2 texcoord, float scale)
{
    const float2 p = BUFFER_PIXEL_SIZE * scale;
    float3 sum = tex2D(source, texcoord).rgb * 4.0;
    sum += tex2D(source, texcoord + float2(-p.x, -p.y)).rgb;
    sum += tex2D(source, texcoord + float2(p.x, -p.y)).rgb;
    sum += tex2D(source, texcoord + float2(-p.x, p.y)).rgb;
    sum += tex2D(source, texcoord + float2(p.x, p.y)).rgb;
    return sum / 8.0;
}

float3 Grow(sampler small, sampler same, float2 texcoord, float scale)
{
    const float2 p = BUFFER_PIXEL_SIZE * scale;
    float3 sum = tex2D(small, texcoord + float2(-p.x, 0)).rgb * 2.0;
    sum += tex2D(small, texcoord + float2(p.x, 0)).rgb * 2.0;
    sum += tex2D(small, texcoord + float2(0, -p.y)).rgb * 2.0;
    sum += tex2D(small, texcoord + float2(0, p.y)).rgb * 2.0;
    sum += tex2D(small, texcoord + float2(-p.x, -p.y)).rgb;
    sum += tex2D(small, texcoord + float2(p.x, -p.y)).rgb;
    sum += tex2D(small, texcoord + float2(-p.x, p.y)).rgb;
    sum += tex2D(small, texcoord + float2(p.x, p.y)).rgb;
    return lerp(tex2D(same, texcoord).rgb, sum / 12.0, 0.3 + 0.6 * Radius);
}

float3 BrightPS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    const float3 color = pow(abs(Shrink(ReShade::BackBuffer, texcoord, 1.0)), 2.2);
    const float level = max(color.r, max(color.g, color.b));
    const float limit = pow(abs(Threshold), 2.2);
    return color * smoothstep(limit * 0.6, limit * 1.2 + 0.001, level);
}
float3 Down2PS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    return Shrink(sDown1, texcoord, 2.0);
}
float3 Down3PS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    return Shrink(sDown2, texcoord, 4.0);
}
float3 Down4PS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    return Shrink(sDown3, texcoord, 8.0);
}
float3 Down5PS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    return Shrink(sDown4, texcoord, 16.0);
}
float3 Up4PS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    return Grow(sDown5, sDown4, texcoord, 32.0);
}
float3 Up3PS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    return Grow(sUp4, sDown3, texcoord, 16.0);
}
float3 Up2PS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    return Grow(sUp3, sDown2, texcoord, 8.0);
}
float3 Up1PS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    return Grow(sUp2, sDown1, texcoord, 4.0);
}

float3 CombinePS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    const float3 color = pow(abs(tex2D(ReShade::BackBuffer, texcoord).rgb), 2.2);
    const float3 glow = tex2D(sUp1, texcoord).rgb * Intensity * 2.0;
    // Screen blending never clips to flat white.
    const float3 result = 1.0 - (1.0 - saturate(color)) * exp(-glow);
    return pow(abs(result), 1.0 / 2.2);
}
}

technique RL_Bloom <
    ui_label = "Bloom";
    ui_tooltip = "Soft glow around bright areas.";
>
{
    pass { VertexShader = PostProcessVS; PixelShader = RL_Bloom::BrightPS; RenderTarget = RL_Bloom::Down1; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_Bloom::Down2PS; RenderTarget = RL_Bloom::Down2; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_Bloom::Down3PS; RenderTarget = RL_Bloom::Down3; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_Bloom::Down4PS; RenderTarget = RL_Bloom::Down4; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_Bloom::Down5PS; RenderTarget = RL_Bloom::Down5; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_Bloom::Up4PS; RenderTarget = RL_Bloom::Up4; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_Bloom::Up3PS; RenderTarget = RL_Bloom::Up3; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_Bloom::Up2PS; RenderTarget = RL_Bloom::Up2; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_Bloom::Up1PS; RenderTarget = RL_Bloom::Up1; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_Bloom::CombinePS; }
}
