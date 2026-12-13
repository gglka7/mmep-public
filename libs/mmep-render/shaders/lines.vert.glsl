// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors
#version 450

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec4 a_color;

layout(std140, set = 1, binding = 0) uniform LinesVertUniforms {
    mat4 u_view_proj;
    vec4 u_offset;
};

layout(location = 0) out vec4 v_color;

void main() {
    vec3 rel_pos = a_pos + u_offset.xyz;
    gl_Position = u_view_proj * vec4(rel_pos, 1.0);
    v_color = a_color;
}
