// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

cbuffer VoxelVertUniforms : register(b0, space1) {
    float4x4 u_view_proj;
    float4 u_mesh_offset;
};

struct VSInput {
    float3 pos    : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float2 uv     : TEXCOORD2;
    float4 color  : TEXCOORD3;
};

struct VSOutput {
    float4 sv_pos  : SV_Position;
    float3 normal  : TEXCOORD0;
    float2 uv      : TEXCOORD1;
    float4 color   : TEXCOORD2;
    float  dist    : TEXCOORD3;
    float3 rel_pos : TEXCOORD4;
};

VSOutput main(VSInput input) {
    VSOutput o;
    float3 rel_pos = input.pos + u_mesh_offset.xyz;
    o.sv_pos = mul(u_view_proj, float4(rel_pos, 1.0));
    o.normal = input.normal;
    o.uv     = input.uv;
    o.color  = input.color;
    o.dist   = length(rel_pos);
    o.rel_pos = rel_pos;
    return o;
}
