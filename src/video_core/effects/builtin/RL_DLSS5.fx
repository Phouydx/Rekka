// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Lets DLSS 5 (neural rendering) improve light, materials and surfaces in the finished picture.
// The network works on a smaller copy. Only what it changed is added to the full picture, so the
// game's own sharpness stays.

#include "ReShade.fxh"

// The height the network works at. Higher costs more, 1080 takes about twice as long as 720.
#ifndef RL_DLSS5_HEIGHT
    #define RL_DLSS5_HEIGHT 720
#endif
#if RL_DLSS5_HEIGHT < BUFFER_HEIGHT && RL_DLSS5_HEIGHT >= 256
    #define MODEL_HEIGHT RL_DLSS5_HEIGHT
    #define MODEL_WIDTH ((BUFFER_WIDTH * RL_DLSS5_HEIGHT / BUFFER_HEIGHT + 1) / 2 * 2)
#else
    #define MODEL_HEIGHT BUFFER_HEIGHT
    #define MODEL_WIDTH BUFFER_WIDTH
#endif

uniform float Strength <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Strength";
    ui_tooltip = "How much of the DLSS 5 picture is used.";
> = 0.7;

uniform int Model <
    ui_type = "combo"; ui_items = "A, best quality\0B, fast\0";
    ui_label = "Model";
> = 1;

uniform float Detail <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Surface detail";
> = 0.8;

uniform float Light <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Light";
> = 0.5;

uniform float Skin <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Faces and skin";
> = 0.5;

uniform bool History <
    ui_label = "Use earlier frames";
    ui_tooltip = "Steadier picture. Only has an effect when Rekka found the game's camera.";
> = true;

uniform int Every <
    ui_type = "combo"; ui_items = "Every picture\0Every second picture\0";
    ui_label = "Runs for";
    ui_tooltip = "Every second picture costs about half as much on average. The improvement then "
                 "moves along with the camera for one picture. Things that move by themselves can "
                 "trail a little. Only has an effect when Rekka found the game's camera.";
> = 0;

// Moves screen position and depth to where the point was in the last picture that the network saw.
uniform float4x4 Reprojection < source = "rl_neural_reprojection"; >;
// The network rests in this picture.
uniform bool Skipped < source = "rl_neural_skipped"; >;

// Rekka looks these four textures up by name.
texture RL_NeuralColor { Width = MODEL_WIDTH; Height = MODEL_HEIGHT; Format = RGBA16F; };
texture RL_NeuralDepth { Width = MODEL_WIDTH; Height = MODEL_HEIGHT; Format = R32F; };
texture RL_NeuralMotion { Width = MODEL_WIDTH; Height = MODEL_HEIGHT; Format = RG16F; };
texture RL_NeuralOutput { Width = MODEL_WIDTH; Height = MODEL_HEIGHT; Format = RGBA16F; };
sampler sNeuralColor { Texture = RL_NeuralColor; };
sampler sNeuralOutput { Texture = RL_NeuralOutput; };
storage wNeuralOutput { Texture = RL_NeuralOutput; };

namespace RL_NR
{
// What the network changed, with depth, and the picture that it saw
texture Change { Width = MODEL_WIDTH; Height = MODEL_HEIGHT; Format = RGBA16F; };
texture Guide { Width = MODEL_WIDTH; Height = MODEL_HEIGHT; Format = RGBA8; };
texture Depth { Width = MODEL_WIDTH; Height = MODEL_HEIGHT; Format = R32F; };
sampler sChange { Texture = Change; MinFilter = POINT; MagFilter = POINT; };
sampler sGuide { Texture = Guide; MinFilter = POINT; MagFilter = POINT; };
sampler sDepth { Texture = Depth; MinFilter = POINT; MagFilter = POINT; };
}
sampler sNeuralDepth { Texture = RL_NeuralDepth; MinFilter = POINT; MagFilter = POINT; };

void PreparePS(float4 position : SV_Position, float2 texcoord : TEXCOORD,
               out float4 color : SV_Target0, out float depth : SV_Target1,
               out float2 motion : SV_Target2)
{
    // Four samples keep fine lines from flickering when the copy is smaller.
    const float2 offset = 0.25 / float2(MODEL_WIDTH, MODEL_HEIGHT);
    color.rgb = (tex2D(ReShade::BackBuffer, texcoord + offset * float2(-1, -1)).rgb +
                 tex2D(ReShade::BackBuffer, texcoord + offset * float2(1, -1)).rgb +
                 tex2D(ReShade::BackBuffer, texcoord + offset * float2(-1, 1)).rgb +
                 tex2D(ReShade::BackBuffer, texcoord + offset * float2(1, 1)).rgb) * 0.25;
    color.a = 1.0;
    depth = tex2Dlod(ReShade::DepthBuffer, float4(texcoord, 0, 0)).x;
    const float4 previous = mul(Reprojection, float4(texcoord, depth, 1.0));
    motion = previous.w > 0.0
                 ? (previous.xy / previous.w - texcoord) * float2(MODEL_WIDTH, MODEL_HEIGHT)
                 : 0.0;
}

// Runs only when DLSS 5 cannot. The picture then stays as it is.
[numthreads(8, 8, 1)]
void CopyCS(uint3 id : SV_DispatchThreadID)
{
    tex2Dstore(wNeuralOutput, id.xy, tex2Dfetch(sNeuralColor, id.xy));
}

void KeepPS(float4 position : SV_Position, out float4 change : SV_Target0,
            out float4 guide : SV_Target1, out float depth : SV_Target2)
{
    if (Skipped)
        discard;
    const int2 pixel = int2(position.xy);
    guide = tex2Dfetch(sNeuralColor, pixel);
    change = float4(tex2Dfetch(sNeuralOutput, pixel).rgb - guide.rgb, 1.0);
    depth = tex2Dfetch(sNeuralDepth, pixel).x;
}

// The change is coarser than the picture. Each pixel takes it from the neighbors that look like
// the pixel and are as far away, or light would leak over outlines.
float3 CompositePS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    const float3 color = tex2Dfetch(ReShade::BackBuffer, int2(position.xy)).rgb;
    float depth = tex2Dfetch(ReShade::DepthBuffer, int2(position.xy)).x;
    float2 from = texcoord;
    if (Skipped)
    {
        const float4 previous = mul(Reprojection, float4(texcoord, depth, 1.0));
        from = previous.xy / max(previous.w, 1e-9);
        // Nothing is known about what just came into the picture.
        if (previous.w <= 0.0 || any(from < 0.0) || any(from > 1.0))
            return color;
        depth = previous.z / previous.w;
    }
    const int2 last = int2(MODEL_WIDTH, MODEL_HEIGHT) - 1;
    const float2 place = from * float2(MODEL_WIDTH, MODEL_HEIGHT) - 0.5;
    const int2 corner = int2(floor(place));
    const float2 part = place - corner;
    float3 change = 0.0;
    float weights = 0.0;
    [loop]
    for (int i = 0; i < 4; ++i)
    {
        const int2 offset = int2(i % 2, i / 2);
        const int2 at = clamp(corner + offset, 0, last);
        const float2 share = lerp(1.0 - part, part, offset);
        const float3 other = tex2Dfetch(RL_NR::sGuide, at).rgb - color;
        const float apart = abs(tex2Dfetch(RL_NR::sDepth, at).x - depth) / max(depth, 1e-6);
        const float weight = (share.x * share.y + 1e-4) *
                             (exp(-dot(other, other) * 40.0 - min(apart * 20.0, 8.0)) + 1e-3);
        change += tex2Dfetch(RL_NR::sChange, at).rgb * weight;
        weights += weight;
    }
    return saturate(color + change / weights * Strength);
}

technique RL_DLSS5 <
    ui_label = "DLSS 5 neural rendering";
    ui_tooltip = "Better light, materials and faces on RTX cards. Needs nvngx_dlssnr.dll in the "
                 "folder effects/dlss. Place it before the other effects.";
>
{
    pass { VertexShader = PostProcessVS; PixelShader = PreparePS;
           RenderTarget0 = RL_NeuralColor; RenderTarget1 = RL_NeuralDepth;
           RenderTarget2 = RL_NeuralMotion; }
    pass RL_NeuralRendering
    {
        ComputeShader = CopyCS;
        DispatchSizeX = (MODEL_WIDTH + 7) / 8;
        DispatchSizeY = (MODEL_HEIGHT + 7) / 8;
    }
    pass { VertexShader = PostProcessVS; PixelShader = KeepPS;
           RenderTarget0 = RL_NR::Change; RenderTarget1 = RL_NR::Guide;
           RenderTarget2 = RL_NR::Depth; }
    pass { VertexShader = PostProcessVS; PixelShader = CompositePS; }
}
