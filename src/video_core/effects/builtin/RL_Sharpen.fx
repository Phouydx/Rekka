// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Sharpens fine detail and holds back near strong edges, so outlines do not glow.

#include "ReShade.fxh"

uniform float Strength <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Strength";
> = 0.4;

uniform float EdgeProtection <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Edge protection";
    ui_tooltip = "Higher values keep outlines and text from getting halos.";
> = 0.7;

float3 SharpenPS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    const float2 p = BUFFER_PIXEL_SIZE;
    const float3 center = tex2D(ReShade::BackBuffer, texcoord).rgb;
    const float3 up = tex2D(ReShade::BackBuffer, texcoord + float2(0, -p.y)).rgb;
    const float3 down = tex2D(ReShade::BackBuffer, texcoord + float2(0, p.y)).rgb;
    const float3 left = tex2D(ReShade::BackBuffer, texcoord + float2(-p.x, 0)).rgb;
    const float3 right = tex2D(ReShade::BackBuffer, texcoord + float2(p.x, 0)).rgb;

    const float3 low = min(center, min(min(up, down), min(left, right)));
    const float3 high = max(center, max(max(up, down), max(left, right)));
    const float3 detail = center - (up + down + left + right) * 0.25;

    // Little local contrast means texture, a lot means an outline.
    const float contrast = dot(high - low, 0.3333);
    const float amount = Strength * 2.0 * lerp(1.0, saturate(1.0 - contrast * 1.5), EdgeProtection);
    const float3 result = center + detail * amount;

    // Allow a small overshoot only.
    const float3 margin = (high - low) * 0.15 * Strength;
    return saturate(clamp(result, low - margin, high + margin));
}

technique RL_Sharpen <
    ui_label = "Sharpen";
    ui_tooltip = "Sharpens fine detail without halos around outlines.";
>
{
    pass { VertexShader = PostProcessVS; PixelShader = SharpenPS; }
}
