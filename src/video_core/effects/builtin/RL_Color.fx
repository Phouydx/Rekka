// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Exposure, contrast, white balance and color strength in one pass.

#include "ReShade.fxh"

uniform float Exposure <
    ui_type = "slider"; ui_min = -2.0; ui_max = 2.0; ui_step = 0.01;
    ui_label = "Exposure"; ui_category = "Light";
> = 0.0;
uniform float Contrast <
    ui_type = "slider"; ui_min = -1.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Contrast"; ui_category = "Light";
> = 0.0;
uniform float Shadows <
    ui_type = "slider"; ui_min = -1.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Shadows"; ui_category = "Light";
> = 0.0;
uniform float Highlights <
    ui_type = "slider"; ui_min = -1.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Highlights"; ui_category = "Light";
> = 0.0;
uniform float Temperature <
    ui_type = "slider"; ui_min = -1.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Temperature"; ui_category = "Color";
    ui_tooltip = "Left is cooler, right is warmer.";
> = 0.0;
uniform float Tint <
    ui_type = "slider"; ui_min = -1.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Tint"; ui_category = "Color";
    ui_tooltip = "Left is greener, right is more magenta.";
> = 0.0;
uniform float Vibrance <
    ui_type = "slider"; ui_min = -1.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Vibrance"; ui_category = "Color";
    ui_tooltip = "Strengthens pale colors first and leaves strong ones alone.";
> = 0.15;
uniform float Saturation <
    ui_type = "slider"; ui_min = 0.0; ui_max = 2.0; ui_step = 0.01;
    ui_label = "Saturation"; ui_category = "Color";
> = 1.0;

static const float3 LUMA = float3(0.2126, 0.7152, 0.0722);

float3 ColorPS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    float3 color = tex2D(ReShade::BackBuffer, texcoord).rgb;

    float3 light = pow(abs(color), 2.2);
    light *= exp2(Exposure);
    light *= float3(1.0 + Temperature * 0.2, 1.0 - Tint * 0.15, 1.0 - Temperature * 0.2);
    color = pow(abs(light), 1.0 / 2.2);

    const float level = saturate(dot(color, LUMA));
    color += color * Shadows * 0.6 * (1.0 - level) * (1.0 - level);
    color += color * Highlights * 0.4 * level * level;

    // An S curve that keeps black and white where they are.
    color = saturate(color);
    const float3 curve = color * color * (3.0 - 2.0 * color);
    color = lerp(color, Contrast >= 0.0 ? curve : 2.0 * color - curve, abs(Contrast));

    const float luma = dot(color, LUMA);
    const float spread = max(color.r, max(color.g, color.b)) - min(color.r, min(color.g, color.b));
    color = lerp(luma.xxx, color, Saturation * (1.0 + Vibrance * (1.0 - spread)));
    return saturate(color);
}

technique RL_Color <
    ui_label = "Color and light";
    ui_tooltip = "Exposure, contrast, white balance and color strength.";
>
{
    pass { VertexShader = PostProcessVS; PixelShader = ColorPS; }
}
