// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#version 460 core

layout (location = 0) out vec2 texcoord;

void main() {
    texcoord = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(texcoord * 2.0 - 1.0, 0.0, 1.0);
}
