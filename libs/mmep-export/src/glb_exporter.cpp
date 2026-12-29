// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/export/glb_exporter.hpp"
#include "mmep/export/png_encode.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"
#include "texture_atlas_packer.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mmep::exporter {
namespace {

std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv.size(), '\0');
    for (std::size_t i = 0; i < sv.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(sv[i]);
        out[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    }
    return out;
}

float finite_or_zero(float v) noexcept {
    return std::isfinite(v) ? v : 0.0f;
}

std::array<float, 3> normalize_or_up(std::array<float, 3> n) noexcept {
    const float nx = finite_or_zero(n[0]);
    const float ny = finite_or_zero(n[1]);
    const float nz = finite_or_zero(n[2]);
    const float len2 = nx * nx + ny * ny + nz * nz;
    if (!std::isfinite(len2) || len2 < 1e-12f) {
        return {0.0f, 1.0f, 0.0f};
    }
    const float inv_len = 1.0f / std::sqrt(len2);
    return {nx * inv_len, ny * inv_len, nz * inv_len};
}

void write_le32(std::vector<std::uint8_t>& dst, std::uint32_t v) {
    dst.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    dst.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    dst.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    dst.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

void pad_buffer_4(std::vector<std::uint8_t>& buf, std::uint8_t pad_byte) {
    while ((buf.size() % 4U) != 0U) {
        buf.push_back(pad_byte);
    }
}

bool batch_has_vertex_tint(const mesher::MeshBatch& batch) noexcept {
    for (const auto& v : batch.vertices) {
        if (v.color[0] != 255 || v.color[1] != 255 || v.color[2] != 255 || v.color[3] != 255) {
            return true;
        }
    }
    return false;
}

struct GlbMaterialKey {
    std::uint32_t texture_index = 0xFFFFFFFFU; // 0xFFFFFFFFU for shared atlas layer materials
    assets::AlphaClass alpha = assets::AlphaClass::Opaque;
    bool tinted = false;

    [[nodiscard]] friend bool operator==(const GlbMaterialKey&, const GlbMaterialKey&) noexcept = default;
    [[nodiscard]] friend auto operator<=>(const GlbMaterialKey&, const GlbMaterialKey&) noexcept = default;
};

struct PrimitiveAccum {
    GlbMaterialKey mat_key{};
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> uvs;
    std::vector<std::uint16_t> colors; // Normalized 16-bit linear RGBA (VEC4 UNSIGNED_SHORT), only when tinted == true
    std::vector<std::uint32_t> indices;
    std::array<float, 3> pos_min = {
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max()
    };
    std::array<float, 3> pos_max = {
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest()
    };
};

struct NodeGroupAccum {
    std::string name;
    nlohmann::json extras; // null if none
    std::map<GlbMaterialKey, PrimitiveAccum> primitives;
};

std::size_t append_bin_view(
    std::vector<std::uint8_t>& bin,
    nlohmann::json& buffer_views,
    const void* src,
    std::size_t byte_len,
    int gl_target) {
    pad_buffer_4(bin, 0);
    const std::size_t offset = bin.size();
    bin.resize(offset + byte_len);
    if (byte_len > 0) {
        std::memcpy(bin.data() + offset, src, byte_len);
    }

    const std::size_t view_idx = buffer_views.size();
    nlohmann::json bv = {
        {"buffer", 0},
        {"byteOffset", offset},
        {"byteLength", byte_len}
    };
    if (gl_target != 0) {
        bv["target"] = gl_target;
    }
    buffer_views.push_back(std::move(bv));
    return view_idx;
}

} // namespace

io::Result<GlbExportStats> export_mesh_to_glb(
    const mesher::MeshResult& mesh,
    assets::TextureRegistry& textures,
    const std::filesystem::path& glb_path,
    const GlbExportOptions& options) {
    if (!std::isfinite(options.scale) || options.scale <= 0.0f) {
        return io::make_error("Invalid GLB export scale: must be finite and > 0");
    }
    if (!std::isfinite(options.root_translation[0]) ||
        !std::isfinite(options.root_translation[1]) ||
        !std::isfinite(options.root_translation[2])) {
        return io::make_error("Invalid GLB export root_translation: must be finite");
    }

    std::error_code ec;
    const auto out_dir = glb_path.has_parent_path() ? glb_path.parent_path() : std::filesystem::path(".");
    std::filesystem::create_directories(out_dir, ec);
    if (ec) {
        return io::make_error("Failed creating GLB output directory: " + ec.message());
    }

    const GeometrySplitMode split_mode = options.split_mode;
    const TextureExportMode tex_mode = options.texture_mode;
    const bool use_atlas = (tex_mode == TextureExportMode::Atlas);
    const bool use_individual = (tex_mode == TextureExportMode::IndividualPngs);
    const bool use_solid = (tex_mode == TextureExportMode::SolidColors);
    const bool emit_uvs = !use_solid;

    // 1. Discover all actually referenced texture_index values across static batches & separated objects.
    std::vector<bool> used_tex(mesh.texture_ids.size(), false);
    for (const auto& batch : mesh.batches) {
        if (!batch.vertices.empty() && !batch.indices.empty() && batch.texture_index < used_tex.size()) {
            used_tex[batch.texture_index] = true;
        }
    }
    for (const auto& sep : mesh.separated_objects) {
        for (const auto& batch : sep.batches) {
            if (!batch.vertices.empty() && !batch.indices.empty() && batch.texture_index < used_tex.size()) {
                used_tex[batch.texture_index] = true;
            }
        }
    }

    std::vector<std::uint8_t> bin;
    nlohmann::json buffer_views = nlohmann::json::array();
    nlohmann::json accessors = nlohmann::json::array();
    nlohmann::json materials = nlohmann::json::array();
    nlohmann::json meshes = nlohmann::json::array();
    nlohmann::json nodes = nlohmann::json::array();
    nlohmann::json images = nlohmann::json::array();
    nlohmann::json gltf_textures = nlohmann::json::array();
    nlohmann::json samplers = nlohmann::json::array();

    GlbExportStats stats;

    // 2. Prepare textures / atlas / solid average colors according to TextureExportMode.
    detail::PackedAtlasResult atlas;
    std::vector<int> tex_index_to_gltf_tex(mesh.texture_ids.size(), -1);
    std::vector<std::array<std::uint8_t, 4>> avg_rgba_by_tex(
        mesh.texture_ids.size(), std::array<std::uint8_t, 4>{200U, 40U, 200U, 255U});

    if (use_atlas) {
        std::vector<detail::AtlasTileInput> tile_inputs;
        for (std::uint32_t idx = 0; idx < mesh.texture_ids.size(); ++idx) {
            if (!used_tex[idx]) continue;
            auto img = detail::resolve_texture_image(mesh.texture_ids[idx], textures);
            avg_rgba_by_tex[idx] = img.average_rgba;
            tile_inputs.push_back(detail::AtlasTileInput{idx, img.width, img.height, std::move(img.rgba)});
        }
        auto atlas_res = detail::pack_rgba_atlas(std::move(tile_inputs), mesh.texture_ids.size(), options.atlas_gutter_px);
        if (!atlas_res) {
            return atlas_res.error();
        }
        atlas = std::move(atlas_res.value());
        stats.atlas_width = atlas.width;
        stats.atlas_height = atlas.height;
        for (const auto& t : atlas.tiles_by_key) {
            if (t.width > 0 && t.height > 0) {
                ++stats.textures_packed;
            }
        }

        auto atlas_png_res = encode_rgba_to_png(atlas.width, atlas.height, atlas.rgba);
        if (!atlas_png_res) {
            return atlas_png_res.error();
        }
        // Release uncompressed RGBA atlas immediately after PNG encoding
        atlas.rgba.clear();
        atlas.rgba.shrink_to_fit();

        if (options.embed_textures) {
            const auto img_bv = append_bin_view(
                bin, buffer_views, atlas_png_res.value().data(), atlas_png_res.value().size(), 0);
            images.push_back({
                {"bufferView", img_bv},
                {"mimeType", "image/png"},
                {"name", "MMEP_Atlas"}
            });
        } else {
            const std::string atlas_name = io::path_to_utf8(glb_path.stem()) + "_atlas.png";
            const auto atlas_path = out_dir / io::path_from_utf8(atlas_name);
            auto wr = io::write_file_atomic_durable(atlas_path, atlas_png_res.value());
            if (!wr) {
                return wr.error();
            }
            images.push_back({
                {"uri", detail::percent_encode_uri_component(atlas_name)},
                {"name", "MMEP_Atlas"}
            });
        }
        samplers.push_back({
            {"magFilter", 9728}, // GL_NEAREST -> Closest in Blender!
            {"minFilter", 9728},
            {"wrapS", 33071},
            {"wrapT", 33071}
        });
        gltf_textures.push_back({{"sampler", 0}, {"source", 0}});
    } else if (use_individual) {
        std::unordered_map<std::string, std::string> png_owner_raw;
        const auto textures_dir = out_dir / "textures";
        bool created_tex_dir = false;
        for (std::uint32_t idx = 0; idx < mesh.texture_ids.size(); ++idx) {
            if (!used_tex[idx]) continue;
            const std::string& tex_id = mesh.texture_ids[idx];
            auto img = detail::resolve_texture_image(tex_id, textures);
            avg_rgba_by_tex[idx] = img.average_rgba;
            auto png_res = encode_rgba_to_png(img.width, img.height, img.rgba);
            if (!png_res) {
                return png_res.error();
            }

            std::string file_name = detail::sanitize_png_filename(tex_id);
            std::string lower_key = to_lower_ascii(file_name);
            if (auto it = png_owner_raw.find(lower_key); it != png_owner_raw.end() && it->second != tex_id) {
                char hbuf[24];
                std::snprintf(hbuf, sizeof(hbuf), "_h%08x.png", detail::fnv1a_32(tex_id));
                file_name = file_name.substr(0, file_name.size() - 4) + hbuf;
                lower_key = to_lower_ascii(file_name);
                png_owner_raw.emplace(lower_key, tex_id);
            } else {
                png_owner_raw.emplace(lower_key, tex_id);
            }

            const std::size_t img_idx = images.size();
            const std::string img_label = detail::sanitize_identifier(tex_id, "mmep_missing");
            if (options.embed_textures) {
                const auto img_bv = append_bin_view(
                    bin, buffer_views, png_res.value().data(), png_res.value().size(), 0);
                images.push_back({
                    {"bufferView", img_bv},
                    {"mimeType", "image/png"},
                    {"name", img_label}
                });
            } else {
                if (!created_tex_dir) {
                    std::error_code tec;
                    std::filesystem::create_directories(textures_dir, tec);
                    if (tec) {
                        return io::make_error("Failed creating GLB textures directory: " + tec.message());
                    }
                    created_tex_dir = true;
                }
                const auto dst_png = textures_dir / io::path_from_utf8(file_name);
                auto wr = io::write_file_atomic_durable(dst_png, png_res.value());
                if (!wr) {
                    return wr.error();
                }
                images.push_back({
                    {"uri", "textures/" + detail::percent_encode_uri_component(file_name)},
                    {"name", img_label}
                });
            }
            const int gtex_idx = static_cast<int>(gltf_textures.size());
            gltf_textures.push_back({{"sampler", 0}, {"source", img_idx}});
            tex_index_to_gltf_tex[idx] = gtex_idx;
            ++stats.textures_packed;
        }
        if (!gltf_textures.empty()) {
            samplers.push_back({
                {"magFilter", 9728}, // GL_NEAREST -> Closest in Blender!
                {"minFilter", 9728},
                {"wrapS", 10497},    // GL_REPEAT for individual textures (supports tiled mod/OBJ UVs)
                {"wrapT", 10497}
            });
        }
    } else {
        // SolidColors: resolve average RGBA per used texture; zero images/textures/samplers!
        for (std::uint32_t idx = 0; idx < mesh.texture_ids.size(); ++idx) {
            if (!used_tex[idx]) continue;
            auto img = detail::resolve_texture_image(mesh.texture_ids[idx], textures);
            avg_rgba_by_tex[idx] = img.average_rgba;
        }
    }

    // 3. Coordinate transform: Y-rotation (CW around +Y) followed by optional Y-up -> Z-up (+90 deg around +X, det=+1).
    const float sc = options.scale;
    const int rot_turns = ((options.rotate_y_turns % 4) + 4) % 4;
    auto transform_vec = [&](float x, float y, float z) noexcept -> std::array<float, 3> {
        float rx = x, ry = y, rz = z;
        for (int t = 0; t < rot_turns; ++t) {
            const float nx = -rz;
            const float nz = rx;
            rx = nx;
            rz = nz;
        }
        if (options.up_axis_z) {
            return {rx, -rz, ry};
        }
        return {rx, ry, rz};
    };

    const float inv_aw = (atlas.width > 0) ? (1.0f / static_cast<float>(atlas.width)) : 1.0f;
    const float inv_ah = (atlas.height > 0) ? (1.0f / static_cast<float>(atlas.height)) : 1.0f;

    // 4. Material table builder (strictly separates tinted vs untinted materials for Blender Cycles/EEVEE safety).
    const bool share_atlas_layer_materials = (use_atlas && split_mode != GeometrySplitMode::SplitByMaterial);
    std::map<GlbMaterialKey, int> mat_index_by_key;
    std::unordered_map<std::string, std::string> mat_name_owner;
    std::map<GlbMaterialKey, std::string> mat_name_by_key;

    auto make_unique_mat_name = [&](const std::string& raw_tex_id, assets::AlphaClass alpha, bool tinted) -> std::string {
        const std::string base = detail::make_material_base_name(raw_tex_id, alpha, tinted);
        const std::string owner = raw_tex_id + "|" + std::to_string(static_cast<int>(alpha)) + (tinted ? "|t" : "|u");
        auto it = mat_name_owner.find(base);
        if (it == mat_name_owner.end()) {
            mat_name_owner.emplace(base, owner);
            return base;
        }
        if (it->second == owner) {
            return base;
        }
        char hbuf[16];
        std::snprintf(hbuf, sizeof(hbuf), "_h%08x", detail::fnv1a_32(owner));
        return base + hbuf;
    };

    auto make_mat_key = [&](std::uint32_t tex_idx, assets::AlphaClass alpha, bool tinted) noexcept -> GlbMaterialKey {
        if (share_atlas_layer_materials) {
            return GlbMaterialKey{0xFFFFFFFFU, alpha, tinted};
        }
        return GlbMaterialKey{tex_idx, alpha, tinted};
    };

    auto get_or_create_material = [&](const GlbMaterialKey& key) -> int {
        if (auto it = mat_index_by_key.find(key); it != mat_index_by_key.end()) {
            return it->second;
        }
        const int mat_id = static_cast<int>(materials.size());
        nlohmann::json mat;

        if (share_atlas_layer_materials) {
            mat = {
                {"pbrMetallicRoughness", {
                    {"baseColorTexture", {{"index", 0}}},
                    {"metallicFactor", 0.0},
                    {"roughnessFactor", 1.0}
                }}
            };
            if (key.alpha == assets::AlphaClass::Opaque) {
                mat["name"] = key.tinted ? "MMEP_Opaque_Tinted" : "MMEP_Opaque";
                mat["alphaMode"] = "OPAQUE";
                mat["doubleSided"] = false;
            } else if (key.alpha == assets::AlphaClass::Cutout) {
                mat["name"] = key.tinted ? "MMEP_Cutout_Tinted" : "MMEP_Cutout";
                mat["alphaMode"] = "MASK";
                mat["alphaCutoff"] = 0.5;
                mat["doubleSided"] = options.double_sided_transparent;
            } else {
                mat["name"] = key.tinted ? "MMEP_Translucent_Tinted" : "MMEP_Translucent";
                mat["alphaMode"] = "BLEND";
                mat["doubleSided"] = options.double_sided_transparent;
            }
        } else {
            const std::string raw_tex_id = (key.texture_index < mesh.texture_ids.size())
                ? mesh.texture_ids[key.texture_index]
                : std::string{};
            const std::string mname = make_unique_mat_name(raw_tex_id, key.alpha, key.tinted);
            mat_name_by_key.emplace(key, mname);
            mat["name"] = mname;

            if (use_solid) {
                const auto avg = (key.texture_index < avg_rgba_by_tex.size())
                    ? avg_rgba_by_tex[key.texture_index]
                    : std::array<std::uint8_t, 4>{200U, 40U, 200U, 255U};
                const float r_lin = detail::srgb_u8_to_linear_f32(avg[0]);
                const float g_lin = detail::srgb_u8_to_linear_f32(avg[1]);
                const float b_lin = detail::srgb_u8_to_linear_f32(avg[2]);
                float a_fac = 1.0f;
                if (key.alpha == assets::AlphaClass::Translucent) {
                    a_fac = (avg[3] >= 250U)
                        ? 0.65f
                        : std::clamp(static_cast<float>(avg[3]) / 255.0f, 0.25f, 0.90f);
                }
                mat["pbrMetallicRoughness"] = {
                    {"baseColorFactor", {r_lin, g_lin, b_lin, a_fac}},
                    {"metallicFactor", 0.0},
                    {"roughnessFactor", (key.alpha == assets::AlphaClass::Translucent) ? 0.15 : 0.92}
                };
                if (key.alpha == assets::AlphaClass::Translucent) {
                    mat["alphaMode"] = "BLEND";
                    mat["doubleSided"] = options.double_sided_transparent;
                } else if (key.alpha == assets::AlphaClass::Cutout) {
                    // SolidColors has no alpha mask texture; keep cutout foliage/plants solid and double-sided
                    mat["alphaMode"] = "OPAQUE";
                    mat["doubleSided"] = options.double_sided_transparent;
                } else {
                    mat["alphaMode"] = "OPAQUE";
                    mat["doubleSided"] = false;
                }
            } else {
                const int gtex_idx = use_atlas
                    ? 0
                    : ((key.texture_index < tex_index_to_gltf_tex.size() && tex_index_to_gltf_tex[key.texture_index] >= 0)
                           ? tex_index_to_gltf_tex[key.texture_index]
                           : 0);
                nlohmann::json pbr = {
                    {"metallicFactor", 0.0},
                    {"roughnessFactor", 1.0}
                };
                if (!gltf_textures.empty()) {
                    pbr["baseColorTexture"] = {{"index", gtex_idx}};
                }
                mat["pbrMetallicRoughness"] = std::move(pbr);
                if (key.alpha == assets::AlphaClass::Opaque) {
                    mat["alphaMode"] = "OPAQUE";
                    mat["doubleSided"] = false;
                } else if (key.alpha == assets::AlphaClass::Cutout) {
                    mat["alphaMode"] = "MASK";
                    mat["alphaCutoff"] = 0.5;
                    mat["doubleSided"] = options.double_sided_transparent;
                } else {
                    mat["alphaMode"] = "BLEND";
                    mat["doubleSided"] = options.double_sided_transparent;
                }
            }
        }

        materials.push_back(std::move(mat));
        mat_index_by_key.emplace(key, mat_id);
        return mat_id;
    };

    auto append_batch_into_primitive = [&](PrimitiveAccum& dst, const mesher::MeshBatch& batch) {
        const auto base_v = static_cast<std::uint32_t>(dst.positions.size() / 3);
        const detail::PackedAtlasTile tile =
            (use_atlas && batch.texture_index < atlas.tiles_by_key.size())
                ? atlas.tiles_by_key[batch.texture_index]
                : detail::PackedAtlasTile{};

        for (const auto& v : batch.vertices) {
            const float px = finite_or_zero(v.pos[0]) * sc;
            const float py = finite_or_zero(v.pos[1]) * sc;
            const float pz = finite_or_zero(v.pos[2]) * sc;
            auto tp = transform_vec(px, py, pz);
            tp[0] = finite_or_zero(tp[0]);
            tp[1] = finite_or_zero(tp[1]);
            tp[2] = finite_or_zero(tp[2]);
            const auto tn = normalize_or_up(transform_vec(
                finite_or_zero(v.normal[0]),
                finite_or_zero(v.normal[1]),
                finite_or_zero(v.normal[2])));
            dst.positions.push_back(tp[0]);
            dst.positions.push_back(tp[1]);
            dst.positions.push_back(tp[2]);
            dst.pos_min[0] = std::min(dst.pos_min[0], tp[0]);
            dst.pos_min[1] = std::min(dst.pos_min[1], tp[1]);
            dst.pos_min[2] = std::min(dst.pos_min[2], tp[2]);
            dst.pos_max[0] = std::max(dst.pos_max[0], tp[0]);
            dst.pos_max[1] = std::max(dst.pos_max[1], tp[1]);
            dst.pos_max[2] = std::max(dst.pos_max[2], tp[2]);

            dst.normals.push_back(tn[0]);
            dst.normals.push_back(tn[1]);
            dst.normals.push_back(tn[2]);

            if (emit_uvs) {
                const float raw_u = finite_or_zero(v.uv[0]);
                const float raw_v = finite_or_zero(v.uv[1]);
                if (use_atlas) {
                    float cu = std::clamp(raw_u, 0.0f, 1.0f);
                    float cv = std::clamp(raw_v, 0.0f, 1.0f);
                    if (options.atlas_gutter_px == 0) {
                        if (tile.width > 0) {
                            const float eps_u = std::min(1e-4f, 0.25f) / static_cast<float>(tile.width);
                            cu = std::clamp(cu, eps_u, 1.0f - eps_u);
                        }
                        if (tile.height > 0) {
                            const float eps_v = std::min(1e-4f, 0.25f) / static_cast<float>(tile.height);
                            cv = std::clamp(cv, eps_v, 1.0f - eps_v);
                        }
                    }
                    const float au = (static_cast<float>(tile.atlas_x) + cu * static_cast<float>(tile.width)) * inv_aw;
                    const float av = (static_cast<float>(tile.atlas_y) + cv * static_cast<float>(tile.height)) * inv_ah;
                    dst.uvs.push_back(au);
                    dst.uvs.push_back(av);
                } else {
                    dst.uvs.push_back(raw_u);
                    dst.uvs.push_back(raw_v);
                }
            }

            if (dst.mat_key.tinted) {
                dst.colors.push_back(detail::srgb_u8_to_linear_u16(v.color[0]));
                dst.colors.push_back(detail::srgb_u8_to_linear_u16(v.color[1]));
                dst.colors.push_back(detail::srgb_u8_to_linear_u16(v.color[2]));
                dst.colors.push_back(static_cast<std::uint16_t>(static_cast<std::uint32_t>(v.color[3]) * 257U));
            }
        }

        for (std::uint32_t idx : batch.indices) {
            dst.indices.push_back(base_v + idx);
        }
    };

    auto finalize_primitives_json = [&](std::map<GlbMaterialKey, PrimitiveAccum>& prim_map) -> nlohmann::json {
        nlohmann::json primitives = nlohmann::json::array();
        for (auto& [mkey, b] : prim_map) {
            if (b.indices.empty()) continue;
            const std::size_t vcount = b.positions.size() / 3;
            const std::size_t icount = b.indices.size();

            const auto pos_bv = append_bin_view(bin, buffer_views, b.positions.data(), b.positions.size() * sizeof(float), 34962);
            const auto nrm_bv = append_bin_view(bin, buffer_views, b.normals.data(), b.normals.size() * sizeof(float), 34962);

            for (int k = 0; k < 3; ++k) {
                if (!std::isfinite(b.pos_min[k]) || !std::isfinite(b.pos_max[k]) || b.pos_min[k] > b.pos_max[k]) {
                    b.pos_min[k] = 0.0f;
                    b.pos_max[k] = 0.0f;
                }
            }
            const std::size_t pos_acc = accessors.size();
            accessors.push_back({
                {"bufferView", pos_bv}, {"componentType", 5126}, {"count", vcount}, {"type", "VEC3"},
                {"min", {b.pos_min[0], b.pos_min[1], b.pos_min[2]}},
                {"max", {b.pos_max[0], b.pos_max[1], b.pos_max[2]}}
            });
            const std::size_t nrm_acc = accessors.size();
            accessors.push_back({{"bufferView", nrm_bv}, {"componentType", 5126}, {"count", vcount}, {"type", "VEC3"}});

            nlohmann::json attrs = {
                {"POSITION", pos_acc},
                {"NORMAL", nrm_acc}
            };
            if (emit_uvs && !b.uvs.empty()) {
                const auto uv_bv = append_bin_view(bin, buffer_views, b.uvs.data(), b.uvs.size() * sizeof(float), 34962);
                const std::size_t uv_acc = accessors.size();
                accessors.push_back({{"bufferView", uv_bv}, {"componentType", 5126}, {"count", vcount}, {"type", "VEC2"}});
                attrs["TEXCOORD_0"] = uv_acc;
            }
            if (b.mat_key.tinted && !b.colors.empty()) {
                const auto col_bv = append_bin_view(
                    bin, buffer_views, b.colors.data(), b.colors.size() * sizeof(std::uint16_t), 34962);
                const std::size_t col_acc = accessors.size();
                accessors.push_back({
                    {"bufferView", col_bv}, {"componentType", 5123}, {"count", vcount}, {"type", "VEC4"}, {"normalized", true}
                });
                attrs["COLOR_0"] = col_acc;
            }

            const auto idx_bv = append_bin_view(bin, buffer_views, b.indices.data(), b.indices.size() * sizeof(std::uint32_t), 34963);
            const std::size_t idx_acc = accessors.size();
            accessors.push_back({{"bufferView", idx_bv}, {"componentType", 5125}, {"count", icount}, {"type", "SCALAR"}});

            const int mat_idx = get_or_create_material(mkey);
            primitives.push_back({
                {"attributes", std::move(attrs)},
                {"indices", idx_acc},
                {"material", mat_idx}
            });

            stats.vertices_written += vcount;
            stats.triangles_written += icount / 3;
            b = PrimitiveAccum{}; // Release intermediate buffers immediately
        }
        return primitives;
    };

    // Node 0 is the parent container "MMEP_World"
    nodes.push_back({{"name", "MMEP_World"}});
    nlohmann::json child_node_indices = nlohmann::json::array();

    // 5. Group static mesh.batches according to GeometrySplitMode.
    if (split_mode == GeometrySplitMode::Monolithic) {
        static constexpr std::array<const char*, 6> kLayerNames = {
            "MMEP_Opaque",
            "MMEP_Opaque_Tinted",
            "MMEP_Cutout",
            "MMEP_Cutout_Tinted",
            "MMEP_Translucent",
            "MMEP_Translucent_Tinted",
        };
        std::array<NodeGroupAccum, 6> groups;
        for (std::size_t i = 0; i < 6; ++i) {
            groups[i].name = kLayerNames[i];
        }
        for (const auto& batch : mesh.batches) {
            if (batch.vertices.empty() || batch.indices.empty()) continue;
            const bool is_tinted = batch_has_vertex_tint(batch);
            const std::size_t slot = static_cast<std::size_t>(batch.bucket) * 2U + (is_tinted ? 1U : 0U);
            const GlbMaterialKey mkey = make_mat_key(batch.texture_index, batch.bucket, is_tinted);
            auto& prim = groups[slot].primitives[mkey];
            prim.mat_key = mkey;
            append_batch_into_primitive(prim, batch);
        }
        for (auto& g : groups) {
            if (g.primitives.empty()) continue;
            nlohmann::json primitives = finalize_primitives_json(g.primitives);
            if (primitives.empty()) continue;
            const std::size_t mesh_idx = meshes.size();
            meshes.push_back({{"name", g.name}, {"primitives", std::move(primitives)}});
            const std::size_t node_idx = nodes.size();
            nodes.push_back({{"name", g.name}, {"mesh", mesh_idx}});
            child_node_indices.push_back(node_idx);
            ++stats.objects_written;
        }
    } else if (split_mode == GeometrySplitMode::SplitByMaterial) {
        std::map<GlbMaterialKey, NodeGroupAccum> mat_groups;
        for (const auto& batch : mesh.batches) {
            if (batch.vertices.empty() || batch.indices.empty()) continue;
            const bool is_tinted = batch_has_vertex_tint(batch);
            const GlbMaterialKey mkey{batch.texture_index, batch.bucket, is_tinted};
            auto& grp = mat_groups[mkey];
            if (grp.name.empty()) {
                const std::string raw_tex_id = (batch.texture_index < mesh.texture_ids.size())
                    ? mesh.texture_ids[batch.texture_index]
                    : std::string{};
                const std::string mname = make_unique_mat_name(raw_tex_id, batch.bucket, is_tinted);
                grp.name = "MMEP_Mat_" + mname;
                grp.extras = {
                    {"mmep_split_mode", "material"},
                    {"mmep_texture", raw_tex_id}
                };
            }
            auto& prim = grp.primitives[mkey];
            prim.mat_key = mkey;
            append_batch_into_primitive(prim, batch);
        }
        for (auto& [mkey, g] : mat_groups) {
            (void)mkey;
            nlohmann::json primitives = finalize_primitives_json(g.primitives);
            if (primitives.empty()) continue;
            const std::size_t mesh_idx = meshes.size();
            meshes.push_back({{"name", g.name}, {"primitives", std::move(primitives)}});
            const std::size_t node_idx = nodes.size();
            nodes.push_back({
                {"name", g.name},
                {"mesh", mesh_idx},
                {"extras", std::move(g.extras)}
            });
            child_node_indices.push_back(node_idx);
            ++stats.objects_written;
        }
    } else {
        // GeometrySplitMode::SplitByBlockType
        std::map<std::string, NodeGroupAccum> block_groups;
        std::unordered_map<std::string, std::string> block_node_owner;
        for (const auto& batch : mesh.batches) {
            if (batch.vertices.empty() || batch.indices.empty()) continue;
            std::string block_id;
            if (!mesh.block_type_ids.empty() && batch.block_type_index < mesh.block_type_ids.size()) {
                block_id = mesh.block_type_ids[batch.block_type_index];
            } else if (batch.texture_index < mesh.texture_ids.size()) {
                block_id = mesh.texture_ids[batch.texture_index];
            } else {
                block_id = "mmep:unknown";
            }

            auto& grp = block_groups[block_id];
            if (grp.name.empty()) {
                std::string safe = "MMEP_Block_" + detail::sanitize_identifier(block_id, "unknown");
                if (auto it = block_node_owner.find(safe); it != block_node_owner.end() && it->second != block_id) {
                    char hbuf[16];
                    std::snprintf(hbuf, sizeof(hbuf), "_h%08x", detail::fnv1a_32(block_id));
                    safe += hbuf;
                } else {
                    block_node_owner.emplace(safe, block_id);
                }
                grp.name = std::move(safe);
                grp.extras = {
                    {"mmep_split_mode", "block_type"},
                    {"mmep_block_type", block_id}
                };
            }
            const bool is_tinted = batch_has_vertex_tint(batch);
            const GlbMaterialKey mkey = make_mat_key(batch.texture_index, batch.bucket, is_tinted);
            auto& prim = grp.primitives[mkey];
            prim.mat_key = mkey;
            append_batch_into_primitive(prim, batch);
        }
        for (auto& [bid, g] : block_groups) {
            (void)bid;
            nlohmann::json primitives = finalize_primitives_json(g.primitives);
            if (primitives.empty()) continue;
            const std::size_t mesh_idx = meshes.size();
            meshes.push_back({{"name", g.name}, {"primitives", std::move(primitives)}});
            const std::size_t node_idx = nodes.size();
            nodes.push_back({
                {"name", g.name},
                {"mesh", mesh_idx},
                {"extras", std::move(g.extras)}
            });
            child_node_indices.push_back(node_idx);
            ++stats.objects_written;
        }
    }

    // 6. Emit separated animatable / missing / display-entity objects (each with its own local hinge/base pivot)
    if (!mesh.separated_objects.empty()) {
        nlohmann::json anim_children = nlohmann::json::array();
        for (const auto& sep : mesh.separated_objects) {
            std::map<GlbMaterialKey, PrimitiveAccum> sep_prims;
            for (const auto& batch : sep.batches) {
                if (batch.vertices.empty() || batch.indices.empty()) continue;
                const bool is_tinted = batch_has_vertex_tint(batch);
                const GlbMaterialKey mkey = make_mat_key(batch.texture_index, batch.bucket, is_tinted);
                auto& prim = sep_prims[mkey];
                prim.mat_key = mkey;
                append_batch_into_primitive(prim, batch);
            }
            nlohmann::json primitives = finalize_primitives_json(sep_prims);
            if (primitives.empty()) continue;

            const std::size_t mesh_idx = meshes.size();
            meshes.push_back({{"name", sep.name}, {"primitives", std::move(primitives)}});
            const auto piv = transform_vec(
                finite_or_zero(sep.pivot_local[0]) * sc,
                finite_or_zero(sep.pivot_local[1]) * sc,
                finite_or_zero(sep.pivot_local[2]) * sc);
            const std::size_t node_idx = nodes.size();
            const bool is_missing_grp = (sep.category == "MissingBlocks");
            const bool is_display_grp = (sep.category == "DisplayEntities");
            nlohmann::json extras = {
                {"mmep_category", sep.category},
                {"block_pos", {sep.block_pos.x, sep.block_pos.y, sep.block_pos.z}}
            };
            if (is_missing_grp) {
                extras["mmep_missing_blocks"] = true;
            } else if (is_display_grp) {
                extras["mmep_display_entities"] = true;
            } else {
                extras["mmep_animatable"] = true;
            }
            nodes.push_back({
                {"name", sep.name},
                {"mesh", mesh_idx},
                {"translation", {piv[0], piv[1], piv[2]}},
                {"extras", std::move(extras)}
            });
            ++stats.objects_written;
            if (is_missing_grp || is_display_grp) {
                child_node_indices.push_back(node_idx);
            } else {
                anim_children.push_back(node_idx);
            }
        }
        if (!anim_children.empty()) {
            const std::size_t anim_root_idx = nodes.size();
            nodes.push_back({{"name", "MMEP_Animatable"}, {"children", std::move(anim_children)}});
            child_node_indices.push_back(anim_root_idx);
        }
    }

    if (options.root_translation[0] != 0.0f || options.root_translation[1] != 0.0f || options.root_translation[2] != 0.0f) {
        const auto rt = transform_vec(
            options.root_translation[0] * sc,
            options.root_translation[1] * sc,
            options.root_translation[2] * sc);
        nodes[0]["translation"] = {rt[0], rt[1], rt[2]};
    }
    if (!child_node_indices.empty()) {
        nodes[0]["children"] = std::move(child_node_indices);
    }
    stats.materials_written = materials.size();

    pad_buffer_4(bin, 0);

    nlohmann::json gltf = {
        {"asset", {
            {"version", "2.0"},
            {"generator", "MMEP"},
            {"extras", {
                {"origin", {mesh.origin.x, mesh.origin.y, mesh.origin.z}},
                {"up_axis", options.up_axis_z ? "Z" : "Y"},
                {"rotate_y_deg", rot_turns * 90},
                {"split_mode", std::string(geometry_split_mode_name(split_mode))},
                {"texture_mode", std::string(texture_export_mode_name(tex_mode))},
                {"notice", "Exported by MMEP. Game and third-party mod assets remain subject to their respective licenses."}
            }}
        }},
        {"scene", 0},
        {"scenes", nlohmann::json::array({{{"name", "MMEP_Scene"}, {"nodes", {0}}}})},
        {"nodes", std::move(nodes)}
    };
    if (!samplers.empty()) {
        gltf["samplers"] = std::move(samplers);
    }
    if (!images.empty()) {
        gltf["images"] = std::move(images);
    }
    if (!gltf_textures.empty()) {
        gltf["textures"] = std::move(gltf_textures);
    }
    if (!meshes.empty()) {
        gltf["meshes"] = std::move(meshes);
    }
    if (!materials.empty()) {
        gltf["materials"] = std::move(materials);
    }
    if (!bin.empty()) {
        gltf["buffers"] = nlohmann::json::array({{{"byteLength", bin.size()}}});
        if (!buffer_views.empty()) {
            gltf["bufferViews"] = std::move(buffer_views);
        }
        if (!accessors.empty()) {
            gltf["accessors"] = std::move(accessors);
        }
    }

    std::string json_str;
    try {
        json_str = gltf.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    } catch (const std::exception& ex) {
        return io::make_error(std::string("Failed serializing GLB JSON chunk: ") + ex.what());
    }
    std::vector<std::uint8_t> json_bytes(json_str.begin(), json_str.end());
    pad_buffer_4(json_bytes, 0x20U);

    const std::uint64_t bin_chunk_size = bin.empty() ? 0ULL : (8ULL + bin.size());
    const std::uint64_t total_size = 12ULL + 8ULL + json_bytes.size() + bin_chunk_size;
    if (total_size >= 0xFFFFFFFFULL) {
        return io::make_error("GLB output exceeds 4 GiB binary glTF limit; export a smaller selection");
    }

    std::vector<std::uint8_t> hdr;
    hdr.reserve(20);
    write_le32(hdr, 0x46546C67U);
    write_le32(hdr, 2U);
    write_le32(hdr, static_cast<std::uint32_t>(total_size));
    write_le32(hdr, static_cast<std::uint32_t>(json_bytes.size()));
    write_le32(hdr, 0x4E4F534AU);

    const std::filesystem::path tmp_path = io::make_unique_temp_sibling(glb_path);
    {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            return io::make_error("Cannot open temporary GLB file for writing: " + io::path_to_utf8(tmp_path));
        }
        out.write(reinterpret_cast<const char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
        out.write(reinterpret_cast<const char*>(json_bytes.data()), static_cast<std::streamsize>(json_bytes.size()));
        if (!bin.empty()) {
            std::vector<std::uint8_t> bin_hdr;
            bin_hdr.reserve(8);
            write_le32(bin_hdr, static_cast<std::uint32_t>(bin.size()));
            write_le32(bin_hdr, 0x004E4942U);
            out.write(reinterpret_cast<const char*>(bin_hdr.data()), static_cast<std::streamsize>(bin_hdr.size()));
            out.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
        }
        out.flush();
        if (!out) {
            out.close();
            std::error_code rm_ec;
            std::filesystem::remove(tmp_path, rm_ec);
            return io::make_error("Failed writing GLB file: " + io::path_to_utf8(glb_path));
        }
    }
    auto ren = io::rename_file_atomic_durable(tmp_path, glb_path);
    if (!ren) {
        return ren.error();
    }
    io::add_session_bytes_written(total_size);

    stats.glb_bytes = static_cast<std::size_t>(total_size);
    return stats;
}

} // namespace mmep::exporter
