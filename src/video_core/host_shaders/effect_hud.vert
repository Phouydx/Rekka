// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#version 460 core

layout (binding = 1) uniform sampler2D shown;
layout (binding = 2) uniform sampler2D without;

layout (location = 0) out vec2 texcoord;
layout (location = 1) flat out float strength;

void main() {
    texcoord = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(texcoord * 2.0 - 1.0, 0.0, 1.0);

    // An interface covers a part of the screen. When nearly everything changed, it was something
    // else, such as a fade or a vignette, and effects should still work on that.
    const ivec2 points = ivec2(32, 18);
    int changed = 0;
    for (int y = 0; y < points.y; ++y) {
        for (int x = 0; x < points.x; ++x) {
            const vec2 position = (vec2(x, y) + 0.5) / vec2(points);
            const vec3 change = abs(textureLod(shown, position, 0.0).rgb -
                                    textureLod(without, position, 0.0).rgb);
            changed += int(max(change.r, max(change.g, change.b)) > 1.5 / 255.0);
        }
    }
    strength = 1.0 - smoothstep(0.6, 0.8, float(changed) / float(points.x * points.y));
}
