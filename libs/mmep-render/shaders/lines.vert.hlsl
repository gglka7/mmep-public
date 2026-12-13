// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

cbuffer LinesVertUniforms : register(b0, space1) {
    float4x4 u_view_proj;
    float4 u_offset;
};

struct VSInput {
    float3 pos   : TEXCOORD0;
    float4 color : TEXCOORD1;
};

struct VSOutput {
    float4 sv_pos : SV_Position;
    float4 color  : TEXCOORD0;
};

VSOutput main(VSInput input) {
    VSOutput o;
    float3 rel_pos = input.pos + u_offset.xyz;
    o.sv_pos = mul(u_view_proj, float4(rel_pos, 1.0));
    o.color  = input.color;
    return o;
}
