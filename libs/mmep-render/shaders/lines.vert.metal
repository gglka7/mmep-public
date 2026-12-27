// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <metal_stdlib>
using namespace metal;

struct LinesVertUniforms {
    float4x4 u_view_proj;
    float4 u_offset;
};

struct VSInput {
    float3 a_pos   [[attribute(0)]];
    float4 a_color [[attribute(1)]];
};

struct VSOutput {
    float4 position [[position]];
    float4 v_color;
};

vertex VSOutput main0(
    VSInput in [[stage_in]],
    constant LinesVertUniforms& u [[buffer(0)]])
{
    VSOutput out;
    float3 rel_pos = in.a_pos + u.u_offset.xyz;
    out.position = u.u_view_proj * float4(rel_pos, 1.0);
    out.v_color = in.a_color;
    return out;
}
