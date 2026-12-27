// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

Texture2D<float4> u_atlas : register(t0, space2);
SamplerState u_sampler    : register(s0, space2);

cbuffer VoxelFragUniforms : register(b0, space3) {
    float4 u_sun_dir;
    float4 u_fog_color;
    float4 u_fog_params;
    float4 u_clip_min;
    float4 u_clip_max;
};

struct PSInput {
    float4 sv_pos  : SV_Position;
    float3 normal  : TEXCOORD0;
    float2 uv      : TEXCOORD1;
    float4 color   : TEXCOORD2;
    float  dist    : TEXCOORD3;
    float3 rel_pos : TEXCOORD4;
};

float4 main(PSInput input) : SV_Target0 {
    // Sample texture and derivatives in uniform control flow BEFORE any conditional discard!
    float4 texel = u_atlas.Sample(u_sampler, input.uv);
    float alpha_fw = fwidth(texel.a);

    if (u_clip_min.w > 0.5) {
        if (input.rel_pos.x < u_clip_min.x || input.rel_pos.x > u_clip_max.x ||
            input.rel_pos.y < u_clip_min.y || input.rel_pos.y > u_clip_max.y ||
            input.rel_pos.z < u_clip_min.z || input.rel_pos.z > u_clip_max.z) {
            discard;
        }
    }

    if (u_sun_dir.w > 0.0 && texel.a < u_sun_dir.w) {
        discard;
    }

    float n_len = length(input.normal);
    float emissive = saturate((n_len - 1.0) * 0.5);
    float3 n = (n_len > 1e-5) ? (input.normal / n_len) : float3(0.0, 1.0, 0.0);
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
    light = lerp(light, 1.0, emissive);

    float3 lit_rgb = texel.rgb * input.color.rgb * light;
    if (u_fog_color.w > 0.5) {
        float fog_t = saturate((input.dist - u_fog_params.x) / max(1.0, u_fog_params.y - u_fog_params.x));
        fog_t = fog_t * fog_t;
        lit_rgb = lerp(lit_rgb, u_fog_color.rgb, fog_t);
    }

    float out_alpha = (u_fog_params.z > 0.5) ? 1.0 : (texel.a * input.color.a);
    if (u_fog_params.w > 0.5) {
        out_alpha = saturate((texel.a - 0.5) / max(alpha_fw, 0.001) + 0.5);
    }
    return float4(lit_rgb, out_alpha);
}
