// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <metal_stdlib>
using namespace metal;

struct VoxelFragUniforms {
    float4 u_sun_dir;    // xyz = sun dir, w = alpha_cutoff (0.0 or 0.5)
    float4 u_fog_color;  // rgb = fog color, w = fog_enabled (1.0 persp, 0.0 iso)
    float4 u_fog_params; // x = fog_start, y = fog_end, z = force_opaque_alpha, w = a2c_sharpen
    float4 u_clip_min;   // xyz = clip_min - ref_origin, w = clip_enabled (0.0 or 1.0)
    float4 u_clip_max;   // xyz = clip_max - ref_origin, w = 0.0
};

struct PSInput {
    float4 position [[position]];
    float3 v_normal;
    float2 v_uv;
    float4 v_color;
    float  v_dist;
    float3 v_rel_pos;
};

fragment float4 main0(
    PSInput in [[stage_in]],
    texture2d<float> u_atlas [[texture(0)]],
    sampler u_sampler [[sampler(0)]],
    constant VoxelFragUniforms& u [[buffer(0)]])
{
    // Sample texture and derivatives in uniform control flow BEFORE any conditional discard!
    float4 texel = u_atlas.sample(u_sampler, in.v_uv);
    float alpha_fw = fwidth(texel.a);

    if (u.u_clip_min.w > 0.5) {
        if (in.v_rel_pos.x < u.u_clip_min.x || in.v_rel_pos.x > u.u_clip_max.x ||
            in.v_rel_pos.y < u.u_clip_min.y || in.v_rel_pos.y > u.u_clip_max.y ||
            in.v_rel_pos.z < u.u_clip_min.z || in.v_rel_pos.z > u.u_clip_max.z) {
            discard_fragment();
        }
    }

    if (u.u_sun_dir.w > 0.0 && texel.a < u.u_sun_dir.w) {
        discard_fragment();
    }

    float n_len = length(in.v_normal);
    float emissive = clamp((n_len - 1.0) * 0.5, 0.0, 1.0);
    float3 n = (n_len > 1e-5) ? (in.v_normal / n_len) : float3(0.0, 1.0, 0.0);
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

    float ndotl = max(dot(n, normalize(u.u_sun_dir.xyz)), 0.0);
    float light = mix(axis_shade, 0.58 + 0.42 * ndotl, 0.30);
    light = mix(light, 1.0, emissive);

    float3 lit_rgb = texel.rgb * in.v_color.rgb * light;
    if (u.u_fog_color.w > 0.5) {
        float fog_t = clamp((in.v_dist - u.u_fog_params.x) / max(1.0, u.u_fog_params.y - u.u_fog_params.x), 0.0, 1.0);
        fog_t = fog_t * fog_t;
        lit_rgb = mix(lit_rgb, u.u_fog_color.rgb, fog_t);
    }

    float out_alpha = (u.u_fog_params.z > 0.5) ? 1.0 : (texel.a * in.v_color.a);
    if (u.u_fog_params.w > 0.5) {
        out_alpha = clamp((texel.a - 0.5) / max(alpha_fw, 0.001) + 0.5, 0.0, 1.0);
    }
    return float4(lit_rgb, out_alpha);
}
