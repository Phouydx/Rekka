// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#version 460 core

layout (binding = 0) uniform sampler2D source;

layout (push_constant) uniform PushConstants {
    vec2 uv_scale; // The part of the source that holds the picture
    float scale;   // -1 and 1 below flip a depth buffer
    float offset;
};

layout (location = 0) in vec2 texcoord;
layout (location = 0) out vec4 color;

void main() {
    color = textureLod(source, texcoord * uv_scale, 0.0) * scale + offset;
}
