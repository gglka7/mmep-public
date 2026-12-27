// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <metal_stdlib>
using namespace metal;

struct VoxelVertUniforms {
    float4x4 u_view_proj;
    float4 u_mesh_offset;
};

struct VSInput {
    float3 a_pos    [[attribute(0)]];
    float3 a_normal [[attribute(1)]];
    float2 a_uv     [[attribute(2)]];
    float4 a_color  [[attribute(3)]];
};

struct VSOutput {
    float4 position [[position]];
    float3 v_normal;
    float2 v_uv;
    float4 v_color;
    float  v_dist;
    float3 v_rel_pos;
};

vertex VSOutput main0(
    VSInput in [[stage_in]],
    constant VoxelVertUniforms& u [[buffer(0)]])
{
    VSOutput out;
    float3 rel_pos = in.a_pos + u.u_mesh_offset.xyz;
    out.position = u.u_view_proj * float4(rel_pos, 1.0);
    out.v_normal = in.a_normal;
    out.v_uv = in.a_uv;
    out.v_color = in.a_color;
    out.v_dist = length(rel_pos);
    out.v_rel_pos = rel_pos;
    return out;
}
