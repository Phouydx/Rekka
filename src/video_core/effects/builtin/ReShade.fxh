// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// The names that ReShade effects expect from "ReShade.fxh". A shader pack that brings its own
// copy uses that one instead.

#pragma once

#ifndef RESHADE_DEPTH_INPUT_IS_UPSIDE_DOWN
    #define RESHADE_DEPTH_INPUT_IS_UPSIDE_DOWN 0
#endif
// Rekka always hands depth over with 1 at the camera and 0 far away.
#ifndef RESHADE_DEPTH_INPUT_IS_REVERSED
    #define RESHADE_DEPTH_INPUT_IS_REVERSED 1
#endif
#ifndef RESHADE_DEPTH_INPUT_IS_LOGARITHMIC
    #define RESHADE_DEPTH_INPUT_IS_LOGARITHMIC 0
#endif
#ifndef RESHADE_DEPTH_LINEARIZATION_FAR_PLANE
    #define RESHADE_DEPTH_LINEARIZATION_FAR_PLANE 1000.0
#endif
#ifndef RESHADE_DEPTH_MULTIPLIER
    #define RESHADE_DEPTH_MULTIPLIER 1
#endif

#define BUFFER_PIXEL_SIZE float2(BUFFER_RCP_WIDTH, BUFFER_RCP_HEIGHT)
#define BUFFER_SCREEN_SIZE float2(BUFFER_WIDTH, BUFFER_HEIGHT)
#define BUFFER_ASPECT_RATIO (BUFFER_WIDTH * BUFFER_RCP_HEIGHT)

namespace ReShade
{
    static const float AspectRatio = BUFFER_ASPECT_RATIO;
    static const float2 PixelSize = BUFFER_PIXEL_SIZE;
    static const float2 ScreenSize = BUFFER_SCREEN_SIZE;

    texture BackBufferTex : COLOR;
    texture DepthBufferTex : DEPTH;
    sampler BackBuffer { Texture = BackBufferTex; };
    sampler DepthBuffer { Texture = DepthBufferTex; };

    float2 GetAspectRatio() { return AspectRatio; }
    float2 GetPixelSize() { return PixelSize; }
    float2 GetScreenSize() { return ScreenSize; }

    // 0 at the camera, 1 at the far plane.
    float GetLinearizedDepth(float2 texcoord)
    {
#if RESHADE_DEPTH_INPUT_IS_UPSIDE_DOWN
        texcoord.y = 1.0 - texcoord.y;
#endif
        float depth = tex2Dlod(DepthBuffer, float4(texcoord, 0, 0)).x * RESHADE_DEPTH_MULTIPLIER;
#if RESHADE_DEPTH_INPUT_IS_LOGARITHMIC
        depth = (exp(depth * log(0.01 + 1.0)) - 1.0) / 0.01;
#endif
#if RESHADE_DEPTH_INPUT_IS_REVERSED
        depth = 1.0 - depth;
#endif
        return depth / (RESHADE_DEPTH_LINEARIZATION_FAR_PLANE -
                        depth * (RESHADE_DEPTH_LINEARIZATION_FAR_PLANE - 1.0));
    }
}

// One triangle that covers the screen.
void PostProcessVS(in uint id : SV_VertexID, out float4 position : SV_Position,
                   out float2 texcoord : TEXCOORD)
{
    texcoord.x = (id == 2) ? 2.0 : 0.0;
    texcoord.y = (id == 1) ? 2.0 : 0.0;
    position = float4(texcoord * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
