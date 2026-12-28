// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Shows the depth that Rekka found, to check whether depth effects can work in a game.

#include "ReShade.fxh"

float3 DepthPS(float4 position : SV_Position, float2 texcoord : TEXCOORD) : SV_Target
{
    return pow(saturate(ReShade::GetLinearizedDepth(texcoord)), 0.4545).xxx;
}

technique RL_DepthView <
    ui_label = "Show depth";
    ui_tooltip = "Near is dark, far is bright. A flat picture means no depth was found.";
>
{
    pass { VertexShader = PostProcessVS; PixelShader = DepthPS; }
}
