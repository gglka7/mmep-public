// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors
#version 450

layout(location = 0) in vec3 v_normal;
layout(location = 1) in vec2 v_uv;
layout(location = 2) in vec4 v_color;
layout(location = 3) in float v_dist;
layout(location = 4) in vec3 v_rel_pos;

layout(set = 2, binding = 0) uniform sampler2D u_atlas;

layout(std140, set = 3, binding = 0) uniform VoxelFragUniforms {
    vec4 u_sun_dir;    // xyz = sun dir, w = alpha_cutoff (0.0 or 0.5)
    vec4 u_fog_color;  // rgb = fog color, w = fog_enabled (1.0 persp, 0.0 iso)
    vec4 u_fog_params; // x = fog_start, y = fog_end, z = force_opaque_alpha, w = 0.0
    vec4 u_clip_min;   // xyz = clip_min - ref_origin, w = clip_enabled (0.0 or 1.0)
    vec4 u_clip_max;   // xyz = clip_max - ref_origin, w = 0.0
};

layout(location = 0) out vec4 o_color;

void main() {
    // Sample texture and derivatives in uniform control flow BEFORE any conditional discard!
    // (Prevents broken 2x2 quad derivatives / mipmap seams along clip_to_box boundaries under Vulkan 1.1.)
    vec4 texel = texture(u_atlas, v_uv);
    float alpha_fw = fwidth(texel.a);

    if (u_clip_min.w > 0.5) {
        if (v_rel_pos.x < u_clip_min.x || v_rel_pos.x > u_clip_max.x ||
            v_rel_pos.y < u_clip_min.y || v_rel_pos.y > u_clip_max.y ||
            v_rel_pos.z < u_clip_min.z || v_rel_pos.z > u_clip_max.z) {
            discard;
        }
    }

    if (u_sun_dir.w > 0.0 && texel.a < u_sun_dir.w) {
        discard;
    }

    float n_len = length(v_normal);
    float emissive = clamp((n_len - 1.0) * 0.5, 0.0, 1.0);
    vec3 n = (n_len > 1e-5) ? (v_normal / n_len) : vec3(0.0, 1.0, 0.0);
    // Контрастное погранное затенение (читаемое как в перспективе, так и в изометрии Indev)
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
    float light = mix(axis_shade, 0.58 + 0.42 * ndotl, 0.30);
    light = mix(light, 1.0, emissive);

    vec3 lit_rgb = texel.rgb * v_color.rgb * light;
    if (u_fog_color.w > 0.5) {
        float fog_t = clamp((v_dist - u_fog_params.x) / max(1.0, u_fog_params.y - u_fog_params.x), 0.0, 1.0);
        fog_t = fog_t * fog_t;
        lit_rgb = mix(lit_rgb, u_fog_color.rgb, fog_t);
    }

    float out_alpha = (u_fog_params.z > 0.5) ? 1.0 : (texel.a * v_color.a);
    if (u_fog_params.w > 0.5) {
        // Sharpened alpha for MSAA 4x Alpha-to-Coverage (anti-aliased foliage/grass edges without shimmer)
        out_alpha = clamp((texel.a - 0.5) / max(alpha_fw, 0.001) + 0.5, 0.0, 1.0);
    }
    o_color = vec4(lit_rgb, out_alpha);
}
