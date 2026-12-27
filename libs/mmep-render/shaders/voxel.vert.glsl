// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors
#version 450

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec4 a_color;

layout(std140, set = 1, binding = 0) uniform VoxelVertUniforms {
    mat4 u_view_proj;
    vec4 u_mesh_offset; // xyz = mesh_origin - camera_eye (camera-relative)
};

layout(location = 0) out vec3 v_normal;
layout(location = 1) out vec2 v_uv;
layout(location = 2) out vec4 v_color;
layout(location = 3) out float v_dist;
layout(location = 4) out vec3 v_rel_pos;

void main() {
    vec3 rel_pos = a_pos + u_mesh_offset.xyz;
    gl_Position = u_view_proj * vec4(rel_pos, 1.0);
    v_normal = a_normal;
    v_uv = a_uv;
    v_color = a_color;
    v_dist = length(rel_pos);
    v_rel_pos = rel_pos;
}
