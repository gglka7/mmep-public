// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

Texture2D<float4> u_atlas : register(t0, space2);
SamplerState u_sampler    : register(s0, space2);

cbuffer VoxelFragUniforms : register(b0, space3) {
    float4 u_sun_dir;
    float4 u_fog_color;
    float4 u_fog_params;
};

struct PSInput {
    float4 sv_pos : SV_Position;
    float3 normal : TEXCOORD0;
    float2 uv     : TEXCOORD1;
    float4 color  : TEXCOORD2;
    float  dist   : TEXCOORD3;
};

float4 main(PSInput input) : SV_Target0 {
    float4 texel = u_atlas.Sample(u_sampler, input.uv);
    if (u_sun_dir.w > 0.0 && texel.a < u_sun_dir.w) {
        discard;
    }

    float3 n = normalize(input.normal);
    float axis_shade = 0.72;
    if (n.y > 0.55) {
        axis_shade = 1.00;
    } else if (n.y < -0.55) {
        axis_shade = 0.52;
    } else if (abs(n.z) >= abs(n.x)) {
        axis_shade = 0.84;
    } else {
        axis_shade = 0.68;
    }

    float ndotl = max(dot(n, normalize(u_sun_dir.xyz)), 0.0);
    float light = lerp(axis_shade, 0.58 + 0.42 * ndotl, 0.30);

    float3 lit_rgb = texel.rgb * input.color.rgb * light;
    if (u_fog_color.w > 0.5) {
        float fog_t = saturate((input.dist - u_fog_params.x) / max(1.0, u_fog_params.y - u_fog_params.x));
        fog_t = fog_t * fog_t;
        lit_rgb = lerp(lit_rgb, u_fog_color.rgb, fog_t);
    }

    float out_alpha = (u_fog_params.z > 0.5) ? 1.0 : (texel.a * input.color.a);
    return float4(lit_rgb, out_alpha);
}
