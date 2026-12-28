// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#version 460 core

// Blends a picture over another one where the game drew its interface.

layout (binding = 0) uniform sampler2D picture;
layout (binding = 1) uniform sampler2D shown;   // As the game made it
layout (binding = 2) uniform sampler2D without; // The same before the interface was drawn

layout (location = 0) in vec2 texcoord;
layout (location = 1) flat in float strength;
layout (location = 0) out vec4 color;

void main() {
    float change = 0.0;
    // The neighbors count as well, for soft edges and for anti-aliasing that came later.
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const ivec2 offset = ivec2(x, y);
            const vec2 position = texcoord + vec2(offset) / vec2(textureSize(shown, 0));
            const vec3 difference = abs(textureLod(shown, position, 0.0).rgb -
                                        textureLod(without, position, 0.0).rgb);
            change = max(change, max(difference.r, max(difference.g, difference.b)));
        }
    }
    const float mask = smoothstep(0.5 / 255.0, 6.0 / 255.0, change) * strength;
    if (mask == 0.0) {
        discard;
    }
    color = vec4(textureLod(picture, texcoord, 0.0).rgb, mask);
}
