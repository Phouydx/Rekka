// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Darkens corners and creases, from the depth of the picture.

#include "ReShade.fxh"

uniform float Strength <
    ui_type = "slider"; ui_min = 0.0; ui_max = 2.0; ui_step = 0.01;
    ui_label = "Strength";
> = 0.8;
uniform float Size <
    ui_type = "slider"; ui_min = 0.1; ui_max = 4.0; ui_step = 0.01;
    ui_label = "Size";
> = 1.0;
uniform float FadeOut <
    ui_type = "slider"; ui_min = 0.05; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Distance";
    ui_tooltip = "Where the effect fades away, as a part of the view distance.";
> = 0.4;
uniform bool ShowOnly <
    ui_label = "Show the shading alone";
> = false;

namespace RL_AO
{
texture Shade { Width = BUFFER_WIDTH / 2; Height = BUFFER_HEIGHT / 2; Format = RG16F; };
sampler sShade { Texture = Shade; };
texture Blur { Width = BUFFER_WIDTH / 2; Height = BUFFER_HEIGHT / 2; Format = RG16F; };
sampler sBlur { Texture = Blur; };

static const float SLOPE = 0.577; // Half of a 60 degree field of view

float3 ViewPosition(float2 texcoord)
{
    const float depth = ReShade::GetLinearizedDepth(texcoord) *
                        RESHADE_DEPTH_LINEARIZATION_FAR_PLANE;
    return float3((texcoord * 2.0 - 1.0) * float2(BUFFER_ASPECT_RATIO, 1.0) * SLOPE, 1.0) * depth;
}

float2 ShadePS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    const float3 origin = ViewPosition(texcoord);
    const float distance = origin.z / RESHADE_DEPTH_LINEARIZATION_FAR_PLANE;
    if (distance >= FadeOut)
        return float2(0.0, origin.z);

    // Take the smaller step on each side, so that the normal is right at outlines.
    const float2 p = BUFFER_PIXEL_SIZE;
    const float3 right = ViewPosition(texcoord + float2(p.x, 0)) - origin;
    const float3 left = origin - ViewPosition(texcoord - float2(p.x, 0));
    const float3 down = ViewPosition(texcoord + float2(0, p.y)) - origin;
    const float3 up = origin - ViewPosition(texcoord - float2(0, p.y));
    const float3 dx = abs(right.z) < abs(left.z) ? right : left;
    const float3 dy = abs(down.z) < abs(up.z) ? down : up;
    const float3 normal = normalize(cross(dy, dx));

    const float radius = Size * max(origin.z * 0.04, 0.02);
    // Exactly on the near plane the division would be infinite; every other depth is unchanged.
    const float depth = origin.z == 0.0 ? 1e-6 : origin.z;
    const float2 screen = radius / (depth * SLOPE * 2.0) / float2(BUFFER_ASPECT_RATIO, 1.0);
    const float turn = frac(52.9829189 * frac(dot(position.xy, float2(0.06711056, 0.00583715))));

    float sum = 0.0;
    [loop]
    for (int i = 0; i < 12; ++i)
    {
        float sine, cosine;
        sincos((i + turn) * 2.3999632, sine, cosine);
        const float2 offset = float2(cosine, sine) * sqrt((i + 0.5) / 12.0);
        const float3 difference = ViewPosition(texcoord + offset * screen) - origin;
        const float squared = dot(difference, difference);
        const float above = dot(difference, normal) / sqrt(squared + 1e-6);
        sum += saturate(above - 0.1) * saturate(1.0 - squared / (radius * radius * 4.0));
    }
    const float fade = saturate((FadeOut - distance) / (FadeOut * 0.3));
    return float2(saturate(sum / 12.0 * 2.0) * fade, origin.z);
}

float2 Smooth(sampler source, float2 texcoord, float2 direction)
{
    const float2 center = tex2Dlod(source, float4(texcoord, 0, 0)).xy;
    float sum = center.x;
    float weights = 1.0;
    [loop]
    for (int i = -3; i <= 3; ++i)
    {
        if (i == 0)
            continue;
        const float2 value = tex2Dlod(source, float4(texcoord + direction * i, 0, 0)).xy;
        const float weight = exp(-i * i * 0.15) *
                             saturate(1.0 - abs(value.y - center.y) / (center.y * 0.05 + 1e-4));
        sum += value.x * weight;
        weights += weight;
    }
    return float2(sum / weights, center.y);
}

float2 BlurXPS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    return Smooth(sShade, texcoord, float2(BUFFER_RCP_WIDTH * 2.0, 0));
}

float3 ApplyPS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    const float shade = Smooth(sBlur, texcoord, float2(0, BUFFER_RCP_HEIGHT * 2.0)).x;
    const float light = saturate(1.0 - shade * Strength);
    const float3 color = tex2D(ReShade::BackBuffer, texcoord).rgb;
    return ShowOnly ? light.xxx : color * light;
}
}

technique RL_AmbientOcclusion <
    ui_label = "Ambient occlusion";
    ui_tooltip = "Darkens corners and creases. Needs a game whose depth Rekka can read.";
>
{
    pass { VertexShader = PostProcessVS; PixelShader = RL_AO::ShadePS; RenderTarget = RL_AO::Shade; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_AO::BlurXPS; RenderTarget = RL_AO::Blur; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_AO::ApplyPS; }
}
