// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Hides color steps in skies and fog, and adds an optional vignette and film grain.

#include "ReShade.fxh"

uniform float Deband <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Smooth color steps";
> = 0.5;
uniform float Vignette <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Vignette";
> = 0.0;
uniform float Grain <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Film grain";
> = 0.0;
uniform int FrameCount < source = "framecount"; >;

float Noise(float2 position, float offset)
{
    position += 5.588238 * offset;
    return frac(52.9829189 * frac(dot(position, float2(0.06711056, 0.00583715))));
}

float3 FinishPS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    float3 color = tex2D(ReShade::BackBuffer, texcoord).rgb;
    const float noise = Noise(position.xy, FrameCount % 64);

    if (Deband > 0.0)
    {
        // Average a ring of random size, but only where the area is already almost flat.
        float sine, cosine;
        sincos(noise * 6.2831853, sine, cosine);
        const float2 offset = float2(cosine, sine) * BUFFER_PIXEL_SIZE *
                              lerp(4.0, 16.0, Noise(position.yx, 17.0));
        const float3 a = tex2D(ReShade::BackBuffer, texcoord + offset).rgb;
        const float3 b = tex2D(ReShade::BackBuffer, texcoord - offset).rgb;
        const float3 c = tex2D(ReShade::BackBuffer, texcoord + float2(-offset.y, offset.x)).rgb;
        const float3 d = tex2D(ReShade::BackBuffer, texcoord + float2(offset.y, -offset.x)).rgb;
        const float3 spread = max(max(abs(a - color), abs(b - color)),
                                  max(abs(c - color), abs(d - color)));
        const float limit = Deband * 4.0 / 255.0;
        color = lerp(color, (a + b + c + d) * 0.25, step(spread, limit.xxx));
    }

    const float2 centered = (texcoord - 0.5) * float2(BUFFER_ASPECT_RATIO, 1.0);
    color *= 1.0 - Vignette * smoothstep(0.2, 1.1, dot(centered, centered) * 1.4);

    const float level = dot(color, 0.3333);
    color += (noise - 0.5) * Grain * 0.15 * (1.0 - level * 0.7);
    // Spread rounding errors over neighbours, so that the result has no new steps.
    return saturate(color + (noise - 0.5) / 255.0);
}

technique RL_Finish <
    ui_label = "Smooth gradients, vignette and grain";
    ui_tooltip = "Hides color steps in skies and fog. Place it last.";
>
{
    pass { VertexShader = PostProcessVS; PixelShader = FinishPS; }
}
