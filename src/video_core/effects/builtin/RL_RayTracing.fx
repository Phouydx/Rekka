// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Real ray tracing. Rekka collects the triangles that the game draws, and rays follow the light
// between them: corners get darker, bright surfaces throw their color on others, and flat ground
// can mirror. Unlike effects that only look at the picture, this also knows what is behind the
// camera or hidden.

#include "ReShade.fxh"

// 1 traces every pixel, 2 every second one in both directions. 1 costs four times as much.
#ifndef RL_RAY_SCALE
    #define RL_RAY_SCALE 2
#endif
#define RAY_WIDTH ((BUFFER_WIDTH + RL_RAY_SCALE - 1) / RL_RAY_SCALE)
#define RAY_HEIGHT ((BUFFER_HEIGHT + RL_RAY_SCALE - 1) / RL_RAY_SCALE)

uniform float Shade <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.5; ui_step = 0.01;
    ui_label = "Shadow in corners";
> = 0.8;
uniform float Light <
    ui_type = "slider"; ui_min = 0.0; ui_max = 3.0; ui_step = 0.01;
    ui_label = "Light from other surfaces";
> = 1.0;
uniform float Mirror <
    ui_type = "slider"; ui_min = 0.0; ui_max = 1.0; ui_step = 0.01;
    ui_label = "Mirror images";
    ui_tooltip = "Reflections on everything that is flat and level, wet or not.";
> = 0.0;
uniform float Size <
    ui_type = "slider"; ui_min = 0.1; ui_max = 4.0; ui_step = 0.01;
    ui_label = "Size of the shadows";
> = 1.0;
uniform int Rays <
    ui_type = "slider"; ui_min = 1; ui_max = 8;
    ui_label = "Rays for each pixel";
    ui_tooltip = "More rays are steadier and cost more.";
> = 1;
uniform int Scene <
    ui_type = "combo"; ui_items = "Every picture\0Every second picture\0";
    ui_label = "Collect the scene for";
    ui_tooltip = "Collecting the scene is the most expensive part. Every second picture halves "
                 "that. Light from things that move is then up to one picture late.";
> = 0;
uniform int Cleaner <
    ui_type = "combo"; ui_items = "Rekka\0DLSS Ray Reconstruction\0";
    ui_label = "Remove noise with";
    ui_tooltip = "Ray Reconstruction is sharper and calmer. It needs an RTX card and "
                 "nvngx_dlssd.dll in the folder effects/dlss.";
> = 0;
uniform int Show <
    ui_type = "combo"; ui_items = "Finished picture\0Light alone\0Surfaces\0";
    ui_label = "Show";
> = 0;

uniform float4x4 Reprojection < source = "rl_reprojection"; >;
uniform bool HasCamera < source = "rl_has_camera"; >;

// Rekka looks the textures that start with RL_ up by name.
texture RL_RayColor { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA16F; MipLevels = 12; };
texture RL_RayDepth { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = R32F; };
texture RL_RayLight { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA16F; };
texture RL_RayNormal { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA16F; };
texture RL_RayMirror { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA16F; };
// For Ray Reconstruction: movement in pixels, and what the surfaces are made of
texture RL_RayMotion { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RG16F; };
texture RL_RayDiffuse { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA8; };
texture RL_RaySpecular { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA8; };
texture RL_RayReconstructed { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA16F; };
storage wReconstructed { Texture = RL_RayReconstructed; };
storage wLight { Texture = RL_RayLight; };
storage wNormal { Texture = RL_RayNormal; };
storage wMirror { Texture = RL_RayMirror; };

namespace RL_RT
{
sampler sDepth { Texture = RL_RayDepth; MinFilter = POINT; MagFilter = POINT; };
sampler sLight { Texture = RL_RayLight; MinFilter = POINT; MagFilter = POINT; };
sampler sNormal { Texture = RL_RayNormal; MinFilter = POINT; MagFilter = POINT; };
sampler sReconstructed { Texture = RL_RayReconstructed; MinFilter = POINT; MagFilter = POINT; };
sampler sMirror { Texture = RL_RayMirror; };

// Light averaged over time, and per pixel: direction of the surface, depth, number of pictures
texture Sum { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA16F; };
texture Info { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA32F; };
texture OldSum { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA16F; };
texture OldInfo { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA32F; };
texture Blur { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA16F; };
texture Clean { Width = RAY_WIDTH; Height = RAY_HEIGHT; Format = RGBA16F; };
sampler sSum { Texture = Sum; MinFilter = POINT; MagFilter = POINT; };
sampler sInfo { Texture = Info; MinFilter = POINT; MagFilter = POINT; };
sampler sOldSum { Texture = OldSum; MinFilter = POINT; MagFilter = POINT; };
sampler sOldInfo { Texture = OldInfo; MinFilter = POINT; MagFilter = POINT; };
sampler sBlur { Texture = Blur; MinFilter = POINT; MagFilter = POINT; };
sampler sClean { Texture = Clean; MinFilter = POINT; MagFilter = POINT; };

// Every traced pixel stands for the first picture pixel of its square.
static const float2 PICTURE = float2(BUFFER_WIDTH, BUFFER_HEIGHT);
static const int2 LAST = int2(RAY_WIDTH, RAY_HEIGHT) - 1;

float2 PackNormal(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z) + 1e-9;
    const float2 folded = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return n.z >= 0.0 ? n.xy : folded;
}

float3 UnpackNormal(float2 p)
{
    float3 n = float3(p, 1.0 - abs(p.x) - abs(p.y));
    if (n.z < 0.0)
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

void PreparePS(float4 position : SV_Position, float2 texcoord : TEXCOORD,
               out float4 color : SV_Target0, out float depth : SV_Target1,
               out float2 motion : SV_Target2, out float4 diffuse : SV_Target3,
               out float4 specular : SV_Target4)
{
    color = float4(pow(saturate(tex2Dlod(ReShade::BackBuffer, float4(texcoord, 0, 0)).rgb), 2.2), 1.0);
    const int2 pixel = min(int2(position.xy) * RL_RAY_SCALE, int2(BUFFER_WIDTH, BUFFER_HEIGHT) - 1);
    depth = tex2Dfetch(ReShade::DepthBuffer, pixel).x;
    const float2 place = (pixel + 0.5) / PICTURE;
    const float4 previous = mul(Reprojection, float4(place, depth, 1.0));
    motion = HasCamera && previous.w > 0.0
                 ? (previous.xy / previous.w - place) * PICTURE / RL_RAY_SCALE
                 : 0.0;
    // Only light goes through the network, so all surfaces are white and rough.
    diffuse = 1.0;
    specular = 0.0;
}

// Runs when Ray Reconstruction does not, and says so.
[numthreads(8, 8, 1)]
void NotReconstructedCS(uint3 id : SV_DispatchThreadID)
{
    tex2Dstore(wReconstructed, id.xy, -1.0);
}

bool IsReconstructed()
{
    return Cleaner == 1 && tex2Dfetch(sReconstructed, int2(0, 0)).a > -0.5;
}

// Runs only when rays cannot. The picture then stays as it is.
[numthreads(8, 8, 1)]
void NoLightCS(uint3 id : SV_DispatchThreadID)
{
    tex2Dstore(wLight, id.xy, float4(0, 0, 0, 1));
    tex2Dstore(wNormal, id.xy, 0);
    tex2Dstore(wMirror, id.xy, 0);
}

// One ray gives a lot of noise. Points that were seen before keep what they knew.
void SumPS(float4 position : SV_Position, out float4 sum : SV_Target0, out float4 info : SV_Target1)
{
    const int2 pixel = int2(position.xy);
    const float4 light = tex2Dfetch(sLight, pixel);
    const float4 surface = tex2Dfetch(sNormal, pixel);
    const float depth = tex2Dfetch(sDepth, pixel).x;
    sum = light;
    info = float4(PackNormal(surface.xyz), depth, 1.0);
    if (surface.w <= 0.0)
    {
        info.w = 0.0;
        return;
    }
    if (!HasCamera)
        return;

    const float4 previous = mul(Reprojection, float4((pixel * RL_RAY_SCALE + 0.5) / PICTURE, depth, 1.0));
    if (previous.w <= 0.0)
        return;
    const float3 old = previous.xyz / previous.w;
    if (any(old.xy <= 0.0) || any(old.xy >= 1.0))
        return;
    const float2 place = (old.xy * PICTURE - 0.5) / RL_RAY_SCALE;
    const int2 corner = int2(floor(place));
    const float2 part = place - corner;
    float4 history = 0.0;
    float age = 0.0;
    float weights = 0.0;
    [loop]
    for (int i = 0; i < 4; ++i)
    {
        const int2 offset = int2(i % 2, i / 2);
        const int2 at = clamp(corner + offset, 0, LAST);
        const float4 old_info = tex2Dfetch(sOldInfo, at);
        const bool same = old_info.w > 0.0 && abs(old_info.z - old.z) < old.z * 0.05 &&
                          dot(UnpackNormal(old_info.xy), surface.xyz) > 0.7;
        const float2 near = lerp(1.0 - part, part, offset);
        const float weight = same ? near.x * near.y + 0.001 : 0.0;
        history += tex2Dfetch(sOldSum, at) * weight;
        age += old_info.w * weight;
        weights += weight;
    }
    if (weights < 0.01)
        return;
    history /= weights;
    age = min(age / weights + 1.0, 32.0);

    // Things that move change the light, so it may not differ too much from what is there now.
    float4 mean = 0.0;
    float4 square = 0.0;
    [loop]
    for (int y = -2; y <= 2; ++y)
    {
        [loop]
        for (int x = -2; x <= 2; ++x)
        {
            const float4 value = tex2Dfetch(sLight, clamp(pixel + int2(x, y), 0, LAST));
            mean += value;
            square += value * value;
        }
    }
    mean /= 25.0;
    const float4 spread = sqrt(max(square / 25.0 - mean * mean, 0.0)) * 1.5 + 0.02;
    history = clamp(history, mean - spread, mean + spread);
    sum = lerp(history, light, 1.0 / age);
    info.w = age;
}

float4 Smooth(sampler source, float2 position, int step)
{
    const int2 pixel = int2(position);
    const float4 surface = tex2Dfetch(sNormal, pixel);
    const float4 center = tex2Dfetch(source, pixel);
    if (surface.w <= 0.0)
        return center;
    const float slope =
        max(min(abs(tex2Dfetch(sNormal, min(pixel + int2(1, 0), LAST)).w - surface.w),
                abs(tex2Dfetch(sNormal, max(pixel - int2(1, 0), 0)).w - surface.w)),
            min(abs(tex2Dfetch(sNormal, min(pixel + int2(0, 1), LAST)).w - surface.w),
                abs(tex2Dfetch(sNormal, max(pixel - int2(0, 1), 0)).w - surface.w)));
    const float allowed = surface.w * 0.004 + slope * step * 2.0;
    // Light that was seen for a while has little noise left, so it can stay sharp.
    const float settled = saturate((tex2Dfetch(sInfo, pixel).w - 6.0) / 26.0);
    const float share = lerp(1.0, step <= 2 ? 0.8 : step == 4 ? 0.4 : 0.15, settled);
    float4 sum = center * 0.25;
    float weights = 0.25;
    [loop]
    for (int y = -1; y <= 1; ++y)
    {
        [loop]
        for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0)
                continue;
            const int2 at = pixel + int2(x, y) * step;
            if (any(at < 0) || any(at > LAST))
                continue;
            const float4 other = tex2Dfetch(sNormal, at);
            const float weight = (x == 0 || y == 0 ? 0.125 : 0.0625) * share *
                                 pow(saturate(dot(other.xyz, surface.xyz)), 16.0) *
                                 exp(-abs(other.w - surface.w) / allowed) * (other.w > 0.0);
            sum += tex2Dfetch(source, at) * weight;
            weights += weight;
        }
    }
    return sum / weights;
}

float4 Smooth1PS(float4 position : SV_Position) : SV_Target { return Smooth(sSum, position.xy, 1); }
float4 Smooth2PS(float4 position : SV_Position) : SV_Target { return Smooth(sBlur, position.xy, 2); }
float4 Smooth4PS(float4 position : SV_Position) : SV_Target { return Smooth(sClean, position.xy, 4); }
float4 Smooth8PS(float4 position : SV_Position) : SV_Target { return Smooth(sBlur, position.xy, 8); }

void KeepPS(float4 position : SV_Position, out float4 sum : SV_Target0, out float4 info : SV_Target1)
{
    sum = tex2Dfetch(sSum, int2(position.xy));
    info = tex2Dfetch(sInfo, int2(position.xy));
}

float4 FinishPS(float4 position : SV_Position) : SV_Target
{
    const float4 picture = tex2Dfetch(ReShade::BackBuffer, int2(position.xy));
    const float depth = tex2Dfetch(ReShade::DepthBuffer, int2(position.xy)).x;

    // Take the light from the traced pixels that lie on the same surface.
    const float2 place = (position.xy - 0.5) / RL_RAY_SCALE;
    const int2 corner = int2(floor(place));
    const float2 part = place - corner;
    float4 light = 0.0;
    float4 mirror = 0.0;
    float3 surface = 0.0;
    float weights = 0.0;
    const bool reconstructed = IsReconstructed();
    [loop]
    for (int i = 0; i < 4; ++i)
    {
        const int2 offset = int2(i % 2, i / 2);
        const int2 at = clamp(corner + offset, 0, LAST);
        const float2 near = lerp(1.0 - part, part, offset);
        const float difference = abs(tex2Dfetch(sDepth, at).x - depth) / max(depth, 1e-9);
        const float weight = (near.x * near.y + 0.01) / (difference * 100.0 + 0.01);
        // Ray Reconstruction cleans the light, but not how open the place is.
        float4 clean = tex2Dfetch(sClean, at);
        if (reconstructed)
            clean.rgb = tex2Dfetch(sReconstructed, at).rgb;
        light += max(clean, 0.0) * weight;
        mirror += tex2Dfetch(sMirror, at) * weight;
        surface += tex2Dfetch(sNormal, at).xyz * weight;
        weights += weight;
    }
    light /= weights;
    mirror /= weights;
    const float open = saturate(1.0 - (1.0 - light.w) * Shade);
    if (Show == 1)
        return float4(pow(saturate(light.rgb * Light + open * 0.5), 1.0 / 2.2), picture.a);
    if (Show == 2)
        return float4(surface / weights * 0.5 + 0.5, picture.a);

    // Untouched pixels keep their exact color.
    if (light.w >= 0.999 && !any(light.rgb > 0.0005) && mirror.a <= 0.0)
        return picture;
    float3 color = pow(picture.rgb, 2.2);
    // The picture has the color of the surface and the light on it mixed. This is a guess at the
    // first one that stays calm in the dark.
    const float3 paint = color / (dot(color, float3(0.2126, 0.7152, 0.0722)) + 0.25);
    color = color * open + paint * light.rgb * Light;
    color = color * (1.0 - mirror.a) + mirror.rgb;
    return float4(pow(saturate(color), 1.0 / 2.2), picture.a);
}
}

technique RL_RayTracing <
    ui_label = "Ray tracing";
    ui_tooltip = "Light that bounces between surfaces, and soft shadows in corners, for graphics "
                 "cards with ray tracing. Rekka has to find the camera of the game first. Place "
                 "it before the other effects.";
>
{
    pass { VertexShader = PostProcessVS; PixelShader = RL_RT::PreparePS;
           RenderTarget0 = RL_RayColor; RenderTarget1 = RL_RayDepth; RenderTarget2 = RL_RayMotion;
           RenderTarget3 = RL_RayDiffuse; RenderTarget4 = RL_RaySpecular; }
    pass RL_RayTracing
    {
        ComputeShader = RL_RT::NoLightCS;
        DispatchSizeX = (RAY_WIDTH + 7) / 8;
        DispatchSizeY = (RAY_HEIGHT + 7) / 8;
    }
    pass RL_RayReconstruction
    {
        ComputeShader = RL_RT::NotReconstructedCS;
        DispatchSizeX = (RAY_WIDTH + 7) / 8;
        DispatchSizeY = (RAY_HEIGHT + 7) / 8;
    }
    pass { VertexShader = PostProcessVS; PixelShader = RL_RT::SumPS;
           RenderTarget0 = RL_RT::Sum; RenderTarget1 = RL_RT::Info; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_RT::KeepPS;
           RenderTarget0 = RL_RT::OldSum; RenderTarget1 = RL_RT::OldInfo; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_RT::Smooth1PS; RenderTarget = RL_RT::Blur; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_RT::Smooth2PS; RenderTarget = RL_RT::Clean; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_RT::Smooth4PS; RenderTarget = RL_RT::Blur; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_RT::Smooth8PS; RenderTarget = RL_RT::Clean; }
    pass { VertexShader = PostProcessVS; PixelShader = RL_RT::FinishPS; }
}
