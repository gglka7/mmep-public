// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/export/obj_exporter.hpp"
#include "mmep/export/png_encode.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"
#include "texture_atlas_packer.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace mmep::exporter {
namespace {

std::atomic<std::uint64_t> g_obj_tmp_seq{1};

std::uint32_t pack_rgb_key(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept {
    return (static_cast<std::uint32_t>(r) << 16U) |
           (static_cast<std::uint32_t>(g) << 8U) |
           static_cast<std::uint32_t>(b);
}

std::uint32_t quantize_rgb_key(const std::array<std::uint8_t, 4>& c) noexcept {
    if (c[0] >= 254U && c[1] >= 254U && c[2] >= 254U) {
        return pack_rgb_key(255U, 255U, 255U);
    }
    const auto q = [](std::uint8_t v) noexcept -> std::uint8_t {
        const int stepped = (static_cast<int>(v) + 2) / 4 * 4;
        return static_cast<std::uint8_t>(std::clamp(stepped, 0, 255));
    };
    return pack_rgb_key(q(c[0]), q(c[1]), q(c[2]));
}

struct ObjFace {
    bool is_quad = false;
    std::size_t idx[4]{};
};

} // namespace

io::Result<ObjExportStats> export_mesh_to_obj(
    const mesher::MeshResult& mesh,
    assets::TextureRegistry& textures,
    const std::filesystem::path& obj_path,
    const ObjExportOptions& options) {
    std::error_code ec;
    const auto out_dir = obj_path.has_parent_path() ? obj_path.parent_path() : std::filesystem::path(".");
    std::filesystem::create_directories(out_dir, ec);
    if (ec) {
        return io::make_error("Failed creating export directory: " + ec.message());
    }

    const GeometrySplitMode split_mode = options.split_mode;
    const TextureExportMode tex_mode = options.export_textures
        ? options.texture_mode
        : TextureExportMode::SolidColors;
    const bool use_atlas = (tex_mode == TextureExportMode::Atlas);
    const bool use_solid = (tex_mode == TextureExportMode::SolidColors);
    const bool emit_uvs = !use_solid;

    auto mtl_path = obj_path;
    mtl_path.replace_extension(".mtl");
    const std::string mtl_filename = io::path_to_utf8(mtl_path.filename());
    const std::string stem_utf8 = io::path_to_utf8(obj_path.stem());

    const std::uint64_t tmp_seq = g_obj_tmp_seq.fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path obj_tmp = obj_path;
    obj_tmp += "." + std::to_string(tmp_seq) + ".mmep.tmp";
    std::filesystem::path mtl_tmp = mtl_path;
    mtl_tmp += "." + std::to_string(tmp_seq) + ".mmep.tmp";
    auto cleanup_tmps = [&]() {
        std::error_code rm_ec;
        std::filesystem::remove(obj_tmp, rm_ec);
        std::filesystem::remove(mtl_tmp, rm_ec);
    };

    ObjExportStats stats;
    std::uint64_t obj_bytes = 0;
    std::uint64_t mtl_bytes = 0;

    // Pre-build shared RGBA texture atlas when TextureExportMode::Atlas is active.
    // Pack each unique (texture_index, quantized_rgb_key) so biome tints bake cleanly into the single atlas!
    detail::PackedAtlasResult obj_atlas;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> atlas_tile_key_map;
    std::string atlas_png_name;
    std::string atlas_cutout_alpha_name;
    std::string atlas_blend_alpha_name;
    bool has_cutout_faces = false;
    bool has_blend_faces = false;

    if (use_atlas) {
        std::map<std::pair<std::uint32_t, std::uint32_t>, bool> used_pairs;
        auto scan_batches = [&](const std::vector<mesher::MeshBatch>& blist) {
            for (const auto& b : blist) {
                if (b.vertices.empty() || b.indices.empty()) continue;
                if (b.bucket == assets::AlphaClass::Cutout) has_cutout_faces = true;
                if (b.bucket == assets::AlphaClass::Translucent) has_blend_faces = true;
                for (const auto& v : b.vertices) {
                    used_pairs.emplace(std::make_pair(b.texture_index, quantize_rgb_key(v.color)), true);
                }
            }
        };
        scan_batches(mesh.batches);
        for (const auto& sep : mesh.separated_objects) {
            scan_batches(sep.batches);
        }

        std::unordered_map<std::uint32_t, detail::ResolvedTextureImage> base_imgs;
        std::vector<detail::AtlasTileInput> tile_inputs;
        tile_inputs.reserve(used_pairs.size());
        std::uint32_t next_key = 0;
        for (const auto& [pair_key, _] : used_pairs) {
            const std::uint32_t tidx = pair_key.first;
            const std::uint32_t rgb_key = pair_key.second;
            auto bit = base_imgs.find(tidx);
            if (bit == base_imgs.end()) {
                const std::string tex_id = (tidx < mesh.texture_ids.size()) ? mesh.texture_ids[tidx] : std::string{};
                bit = base_imgs.emplace(tidx, detail::resolve_texture_image(tex_id, textures)).first;
            }
            const auto& src_img = bit->second;
            std::vector<std::uint8_t> rgba = src_img.rgba;
            const std::uint8_t kr = static_cast<std::uint8_t>((rgb_key >> 16U) & 0xFFU);
            const std::uint8_t kg = static_cast<std::uint8_t>((rgb_key >> 8U) & 0xFFU);
            const std::uint8_t kb = static_cast<std::uint8_t>(rgb_key & 0xFFU);
            if (kr < 254U || kg < 254U || kb < 254U) {
                const float fr = static_cast<float>(kr) / 255.0f;
                const float fg = static_cast<float>(kg) / 255.0f;
                const float fb = static_cast<float>(kb) / 255.0f;
                for (std::size_t pi = 0; pi + 3 < rgba.size(); pi += 4) {
                    rgba[pi + 0] = static_cast<std::uint8_t>(static_cast<float>(rgba[pi + 0]) * fr);
                    rgba[pi + 1] = static_cast<std::uint8_t>(static_cast<float>(rgba[pi + 1]) * fg);
                    rgba[pi + 2] = static_cast<std::uint8_t>(static_cast<float>(rgba[pi + 2]) * fb);
                }
            }
            const std::uint32_t k = next_key++;
            atlas_tile_key_map.emplace(pair_key, k);
            tile_inputs.push_back(detail::AtlasTileInput{k, src_img.width, src_img.height, std::move(rgba)});
        }

        auto atlas_res = detail::pack_rgba_atlas(std::move(tile_inputs), next_key, options.atlas_gutter_px);
        if (!atlas_res) {
            return atlas_res.error();
        }
        obj_atlas = std::move(atlas_res.value());
        stats.atlas_width = obj_atlas.width;
        stats.atlas_height = obj_atlas.height;

        atlas_png_name = stem_utf8 + "_atlas.png";
        auto wr_atlas = write_rgba_png_file(
            out_dir / io::path_from_utf8(atlas_png_name), obj_atlas.width, obj_atlas.height, obj_atlas.rgba);
        if (!wr_atlas) {
            return wr_atlas.error();
        }
        ++stats.textures_exported;

        if (has_cutout_faces) {
            atlas_cutout_alpha_name = stem_utf8 + "_atlas_cutout_alpha.png";
            std::vector<std::uint8_t> mask(obj_atlas.rgba.size());
            for (std::size_t pi = 0; pi + 3 < obj_atlas.rgba.size(); pi += 4) {
                const std::uint8_t m = (obj_atlas.rgba[pi + 3] >= 128U) ? 255U : 0U;
                mask[pi + 0] = m;
                mask[pi + 1] = m;
                mask[pi + 2] = m;
                mask[pi + 3] = m;
            }
            if (write_rgba_png_file(
                    out_dir / io::path_from_utf8(atlas_cutout_alpha_name),
                    obj_atlas.width, obj_atlas.height, mask).ok()) {
                ++stats.textures_exported;
            } else {
                atlas_cutout_alpha_name.clear();
            }
        }
        if (has_blend_faces) {
            atlas_blend_alpha_name = stem_utf8 + "_atlas_blend_alpha.png";
            std::vector<std::uint8_t> mask(obj_atlas.rgba.size());
            for (std::size_t pi = 0; pi + 3 < obj_atlas.rgba.size(); pi += 4) {
                const std::uint8_t m = obj_atlas.rgba[pi + 3];
                mask[pi + 0] = m;
                mask[pi + 1] = m;
                mask[pi + 2] = m;
                mask[pi + 3] = m;
            }
            if (write_rgba_png_file(
                    out_dir / io::path_from_utf8(atlas_blend_alpha_name),
                    obj_atlas.width, obj_atlas.height, mask).ok()) {
                ++stats.textures_exported;
            } else {
                atlas_blend_alpha_name.clear();
            }
        }
        // Release uncompressed atlas buffer immediately
        obj_atlas.rgba.clear();
        obj_atlas.rgba.shrink_to_fit();
    }

    const float inv_aw = (obj_atlas.width > 0) ? (1.0f / static_cast<float>(obj_atlas.width)) : 1.0f;
    const float inv_ah = (obj_atlas.height > 0) ? (1.0f / static_cast<float>(obj_atlas.height)) : 1.0f;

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

    {
    std::ofstream obj_out(obj_tmp, std::ios::binary | std::ios::trunc);
    if (!obj_out) {
        cleanup_tmps();
        return io::make_error("Cannot open temporary OBJ file for writing: " + io::path_to_utf8(obj_tmp));
    }
    std::ofstream mtl_out(mtl_tmp, std::ios::binary | std::ios::trunc);
    if (!mtl_out) {
        obj_out.close();
        cleanup_tmps();
        return io::make_error("Cannot open temporary MTL file for writing: " + io::path_to_utf8(mtl_tmp));
    }

    obj_out << std::fixed << std::setprecision(5);
    mtl_out << std::fixed << std::setprecision(4);

    obj_out << "# Exported by MMEP (MPL-2.0)\n";
    obj_out << "# Origin block: " << mesh.origin.x << " " << mesh.origin.y << " " << mesh.origin.z << "\n";
    obj_out << "# Up-Axis: " << (options.up_axis_z ? "Z-up" : "Y-up") << "\n";
    obj_out << "# Rotation-Y: " << (rot_turns * 90) << " deg\n";
    obj_out << "# Split-Mode: " << geometry_split_mode_name(split_mode) << "\n";
    obj_out << "# Texture-Mode: " << texture_export_mode_name(tex_mode) << "\n";
    obj_out << "mtllib " << mtl_filename << "\n\n";

    mtl_out << "# Materials exported by MMEP\n\n";

    std::set<std::string> written_materials;
    std::set<std::string> written_textures;
    std::unordered_map<std::string, std::string> mat_owner_raw;
    std::unordered_map<std::string, std::string> tex_owner_raw;
    std::unordered_map<std::string, std::array<std::uint8_t, 4>> solid_avg_cache;
    const auto textures_dir = out_dir / "textures";

    auto make_unique_mat_name = [&](const std::string& raw_tex_id,
                                    assets::AlphaClass bucket,
                                    const std::string& tint_suffix) -> std::string {
        const std::string base = detail::make_material_base_name(raw_tex_id, bucket, false) + tint_suffix;
        const std::string owner_key = raw_tex_id + "|" + std::to_string(static_cast<int>(bucket)) + tint_suffix;
        auto it = mat_owner_raw.find(base);
        if (it == mat_owner_raw.end()) {
            mat_owner_raw.emplace(base, owner_key);
            return base;
        }
        if (it->second == owner_key) {
            return base;
        }
        char hbuf[16];
        std::snprintf(hbuf, sizeof(hbuf), "_h%08x", detail::fnv1a_32(owner_key));
        return base + hbuf;
    };

    auto make_unique_tex_file = [&](const std::string& raw_tex_id,
                                    const std::string& mat_name,
                                    bool is_tinted) -> std::string {
        if (is_tinted) {
            return mat_name + "_tinted.png";
        }
        const std::string base = detail::sanitize_png_filename(raw_tex_id);
        auto it = tex_owner_raw.find(base);
        if (it == tex_owner_raw.end()) {
            tex_owner_raw.emplace(base, raw_tex_id);
            return base;
        }
        if (it->second == raw_tex_id) {
            return base;
        }
        char hbuf[24];
        std::snprintf(hbuf, sizeof(hbuf), "_h%08x.png", detail::fnv1a_32(raw_tex_id));
        return base.substr(0, base.size() - 4) + hbuf;
    };

    auto get_solid_avg_rgba = [&](const std::string& tex_id) -> std::array<std::uint8_t, 4> {
        if (auto it = solid_avg_cache.find(tex_id); it != solid_avg_cache.end()) {
            return it->second;
        }
        const auto resolved = detail::resolve_texture_image(tex_id, textures);
        solid_avg_cache.emplace(tex_id, resolved.average_rgba);
        return resolved.average_rgba;
    };

    auto ensure_material_written = [&](const std::string& tex_id,
                                       assets::AlphaClass bucket,
                                       std::uint32_t rgb_key) -> std::string {
        const std::uint8_t kr = static_cast<std::uint8_t>((rgb_key >> 16U) & 0xFFU);
        const std::uint8_t kg = static_cast<std::uint8_t>((rgb_key >> 8U) & 0xFFU);
        const std::uint8_t kb = static_cast<std::uint8_t>(rgb_key & 0xFFU);
        const std::array<float, 3> kd{
            static_cast<float>(kr) / 255.0f,
            static_cast<float>(kg) / 255.0f,
            static_cast<float>(kb) / 255.0f,
        };
        const bool is_tinted = (kr < 254U || kg < 254U || kb < 254U);
        std::string tint_suffix;
        if (is_tinted) {
            char hexbuf[16];
            std::snprintf(hexbuf, sizeof(hexbuf), "_t%02x%02x%02x", kr, kg, kb);
            tint_suffix = hexbuf;
        }

        // In Atlas mode with Monolithic/SplitByBlockType, share at most 3 clean atlas materials.
        std::string mat_name;
        if (use_atlas && split_mode != GeometrySplitMode::SplitByMaterial) {
            if (bucket == assets::AlphaClass::Cutout) {
                mat_name = "MMEP_Atlas_Cutout";
            } else if (bucket == assets::AlphaClass::Translucent) {
                mat_name = "MMEP_Atlas_Translucent";
            } else {
                mat_name = "MMEP_Atlas_Opaque";
            }
        } else {
            mat_name = make_unique_mat_name(tex_id, bucket, tint_suffix);
        }

        if (!written_materials.contains(mat_name)) {
            written_materials.insert(mat_name);
            ++stats.materials_written;
            mtl_out << "newmtl " << mat_name << "\n";
            mtl_out << "Ka 0.0000 0.0000 0.0000\n";

            if (use_solid) {
                const auto avg = get_solid_avg_rgba(tex_id);
                const float r = (static_cast<float>(avg[0]) / 255.0f) * kd[0];
                const float g = (static_cast<float>(avg[1]) / 255.0f) * kd[1];
                const float b = (static_cast<float>(avg[2]) / 255.0f) * kd[2];
                mtl_out << "Kd " << r << " " << g << " " << b << "\n";
                mtl_out << "Ks 0.0000 0.0000 0.0000\n";
                mtl_out << "Ns 0.0000\n";
                mtl_out << "Pm 0.0000\n";
                if (bucket == assets::AlphaClass::Translucent) {
                    const float alpha = (avg[3] >= 250U)
                        ? 0.65f
                        : std::clamp(static_cast<float>(avg[3]) / 255.0f, 0.25f, 0.90f);
                    mtl_out << "Pr 0.1500\n";
                    mtl_out << "illum 2\n";
                    mtl_out << "d " << alpha << "\n";
                } else {
                    mtl_out << "Pr 0.9500\n";
                    mtl_out << "illum 1\n";
                    mtl_out << "d 1.0000\n";
                }
            } else if (use_atlas) {
                mtl_out << "Kd 1.0000 1.0000 1.0000\n";
                mtl_out << "Ks 0.0000 0.0000 0.0000\n";
                mtl_out << "Ns 0.0000\n";
                mtl_out << "Pm 0.0000\n";
                if (bucket == assets::AlphaClass::Translucent) {
                    mtl_out << "Pr 0.1500\n";
                    mtl_out << "illum 2\n";
                } else {
                    mtl_out << "Pr 0.9500\n";
                    mtl_out << "illum 1\n";
                }
                mtl_out << "d 1.0000\n";
                mtl_out << "map_Kd " << atlas_png_name << "\n";
                if (bucket == assets::AlphaClass::Cutout && !atlas_cutout_alpha_name.empty()) {
                    mtl_out << "map_d " << atlas_cutout_alpha_name << "\n";
                } else if (bucket == assets::AlphaClass::Translucent && !atlas_blend_alpha_name.empty()) {
                    mtl_out << "map_d " << atlas_blend_alpha_name << "\n";
                }
            } else {
                // IndividualPngs
                const std::string tex_file = make_unique_tex_file(tex_id, mat_name, is_tinted);
                if (is_tinted) {
                    mtl_out << "Kd 1.0000 1.0000 1.0000\n";
                } else {
                    mtl_out << "Kd " << kd[0] << " " << kd[1] << " " << kd[2] << "\n";
                }
                mtl_out << "Ks 0.0000 0.0000 0.0000\n";
                mtl_out << "Ns 0.0000\n";
                mtl_out << "Pm 0.0000\n";
                if (bucket == assets::AlphaClass::Translucent) {
                    mtl_out << "Pr 0.1500\n";
                    mtl_out << "illum 2\n";
                } else {
                    mtl_out << "Pr 0.9500\n";
                    mtl_out << "illum 1\n";
                }
                mtl_out << "d 1.0000\n";

                if (!written_textures.contains(tex_file)) {
                    written_textures.insert(tex_file);
                    const auto dst_png = textures_dir / io::path_from_utf8(tex_file);
                    bool wrote_tex = false;
                    if (!tex_id.empty() && tex_id != "mmep:missing" &&
                        tex_id != "mmep:solid_fallback" && tex_id != "mmep:barrier_fallback") {
                        if (auto loaded = textures.load_texture(tex_id)) {
                            const auto& t = *loaded.value();
                            std::vector<std::uint8_t> rgba = t.rgba_first_frame;
                            if (is_tinted) {
                                for (std::size_t pi = 0; pi + 3 < rgba.size(); pi += 4) {
                                    rgba[pi + 0] = static_cast<std::uint8_t>(static_cast<float>(rgba[pi + 0]) * kd[0]);
                                    rgba[pi + 1] = static_cast<std::uint8_t>(static_cast<float>(rgba[pi + 1]) * kd[1]);
                                    rgba[pi + 2] = static_cast<std::uint8_t>(static_cast<float>(rgba[pi + 2]) * kd[2]);
                                }
                            }
                            if (write_rgba_png_file(dst_png, t.frame_width, t.frame_height, rgba).ok()) {
                                wrote_tex = true;
                                ++stats.textures_exported;
                            }
                        }
                    } else if (tex_id == "mmep:solid_fallback") {
                        std::vector<std::uint8_t> solid(16ULL * 16ULL * 4ULL);
                        const std::uint8_t a = (bucket == assets::AlphaClass::Translucent) ? 175U : 255U;
                        for (std::size_t pi = 0; pi < solid.size(); pi += 4) {
                            solid[pi + 0] = kr;
                            solid[pi + 1] = kg;
                            solid[pi + 2] = kb;
                            solid[pi + 3] = a;
                        }
                        if (write_rgba_png_file(dst_png, 16, 16, solid).ok()) {
                            wrote_tex = true;
                            ++stats.textures_exported;
                        }
                    } else if (tex_id == "mmep:barrier_fallback") {
                        const auto barrier = detail::make_barrier_fallback_rgba();
                        if (write_rgba_png_file(dst_png, 16, 16, barrier).ok()) {
                            wrote_tex = true;
                            ++stats.textures_exported;
                        }
                    }
                    if (!wrote_tex) {
                        const auto checker = make_missing_checkerboard_rgba();
                        if (write_rgba_png_file(dst_png, 16, 16, checker).ok()) {
                            ++stats.textures_exported;
                        }
                    }
                }
                mtl_out << "map_Kd textures/" << tex_file << "\n";
                if (bucket != assets::AlphaClass::Opaque) {
                    const std::string alpha_file = mat_name + "_alpha.png";
                    bool alpha_ready = written_textures.contains(alpha_file);
                    if (!alpha_ready) {
                        const auto dst_alpha = textures_dir / io::path_from_utf8(alpha_file);
                        std::vector<std::uint8_t> mask_rgba;
                        int mw = 0;
                        int mh = 0;
                        if (!tex_id.empty() && tex_id != "mmep:missing" &&
                            tex_id != "mmep:solid_fallback" && tex_id != "mmep:barrier_fallback") {
                            if (auto loaded = textures.load_texture(tex_id)) {
                                const auto& t = *loaded.value();
                                mw = t.frame_width;
                                mh = t.frame_height;
                                mask_rgba.resize(t.rgba_first_frame.size());
                                for (std::size_t pi = 0; pi + 3 < t.rgba_first_frame.size(); pi += 4) {
                                    const std::uint8_t a = t.rgba_first_frame[pi + 3];
                                    const std::uint8_t m = (bucket == assets::AlphaClass::Cutout)
                                        ? ((a >= 128U) ? 255U : 0U)
                                        : a;
                                    mask_rgba[pi + 0] = m;
                                    mask_rgba[pi + 1] = m;
                                    mask_rgba[pi + 2] = m;
                                    mask_rgba[pi + 3] = m;
                                }
                            }
                        } else if (tex_id == "mmep:solid_fallback") {
                            mw = 16;
                            mh = 16;
                            const std::uint8_t m = (bucket == assets::AlphaClass::Translucent) ? 175U : 255U;
                            mask_rgba.assign(16ULL * 16ULL * 4ULL, m);
                        } else if (tex_id == "mmep:barrier_fallback") {
                            mw = 16;
                            mh = 16;
                            const auto b = detail::make_barrier_fallback_rgba();
                            mask_rgba.resize(b.size());
                            for (std::size_t pi = 0; pi + 3 < b.size(); pi += 4) {
                                const std::uint8_t m = (b[pi + 3] >= 128U) ? 255U : 0U;
                                mask_rgba[pi + 0] = m;
                                mask_rgba[pi + 1] = m;
                                mask_rgba[pi + 2] = m;
                                mask_rgba[pi + 3] = m;
                            }
                        }
                        if (mw > 0 && mh > 0 && !mask_rgba.empty() &&
                            write_rgba_png_file(dst_alpha, mw, mh, mask_rgba).ok()) {
                            written_textures.insert(alpha_file);
                            ++stats.textures_exported;
                            alpha_ready = true;
                        }
                    }
                    if (alpha_ready) {
                        mtl_out << "map_d textures/" << alpha_file << "\n";
                    }
                }
            }
            mtl_out << "\n";
        }
        return mat_name;
    };

    std::size_t v_base = 1; // Wavefront OBJ uses 1-based vertex indices

    auto write_face = [&](const ObjFace& f) {
        if (emit_uvs) {
            if (f.is_quad) {
                obj_out << "f "
                        << f.idx[0] << "/" << f.idx[0] << "/" << f.idx[0] << " "
                        << f.idx[1] << "/" << f.idx[1] << "/" << f.idx[1] << " "
                        << f.idx[2] << "/" << f.idx[2] << "/" << f.idx[2] << " "
                        << f.idx[3] << "/" << f.idx[3] << "/" << f.idx[3] << "\n";
                ++stats.quads_written;
                stats.triangles_written += 2;
            } else {
                obj_out << "f "
                        << f.idx[0] << "/" << f.idx[0] << "/" << f.idx[0] << " "
                        << f.idx[1] << "/" << f.idx[1] << "/" << f.idx[1] << " "
                        << f.idx[2] << "/" << f.idx[2] << "/" << f.idx[2] << "\n";
                ++stats.triangles_written;
            }
        } else {
            if (f.is_quad) {
                obj_out << "f "
                        << f.idx[0] << "//" << f.idx[0] << " "
                        << f.idx[1] << "//" << f.idx[1] << " "
                        << f.idx[2] << "//" << f.idx[2] << " "
                        << f.idx[3] << "//" << f.idx[3] << "\n";
                ++stats.quads_written;
                stats.triangles_written += 2;
            } else {
                obj_out << "f "
                        << f.idx[0] << "//" << f.idx[0] << " "
                        << f.idx[1] << "//" << f.idx[1] << " "
                        << f.idx[2] << "//" << f.idx[2] << "\n";
                ++stats.triangles_written;
            }
        }
    };

    auto write_batch_vertices = [&](const mesher::MeshBatch& batch,
                                    const std::array<float, 3>& pos_offset) -> std::size_t {
        const std::size_t start_v = v_base;
        for (const auto& v : batch.vertices) {
            const auto tp = transform_vec(
                (v.pos[0] + pos_offset[0]) * options.scale,
                (v.pos[1] + pos_offset[1]) * options.scale,
                (v.pos[2] + pos_offset[2]) * options.scale);
            obj_out << "v " << tp[0] << " " << tp[1] << " " << tp[2] << "\n";
        }
        if (emit_uvs) {
            if (use_atlas) {
                for (const auto& v : batch.vertices) {
                    const std::uint32_t rk = quantize_rgb_key(v.color);
                    detail::PackedAtlasTile tile{};
                    if (auto it = atlas_tile_key_map.find({batch.texture_index, rk});
                        it != atlas_tile_key_map.end() && it->second < obj_atlas.tiles_by_key.size()) {
                        tile = obj_atlas.tiles_by_key[it->second];
                    }
                    const float cu = std::clamp(v.uv[0], 0.0f, 1.0f);
                    const float cv = std::clamp(v.uv[1], 0.0f, 1.0f);
                    const float au = (static_cast<float>(tile.atlas_x) + cu * static_cast<float>(tile.width)) * inv_aw;
                    const float av = (static_cast<float>(tile.atlas_y) + cv * static_cast<float>(tile.height)) * inv_ah;
                    const float out_v = options.flip_v ? (1.0f - av) : av;
                    obj_out << "vt " << au << " " << out_v << "\n";
                }
            } else {
                for (const auto& v : batch.vertices) {
                    const float out_v = options.flip_v ? (1.0f - v.uv[1]) : v.uv[1];
                    obj_out << "vt " << v.uv[0] << " " << out_v << "\n";
                }
            }
        }
        for (const auto& v : batch.vertices) {
            const auto tn = transform_vec(v.normal[0], v.normal[1], v.normal[2]);
            obj_out << "vn " << tn[0] << " " << tn[1] << " " << tn[2] << "\n";
        }
        v_base += batch.vertices.size();
        stats.vertices_written += batch.vertices.size();
        return start_v;
    };

    auto emit_obj_batch = [&](const mesher::MeshBatch& batch,
                              const std::array<float, 3>& pos_offset,
                              bool emit_mat_group) {
        if (batch.vertices.empty() || batch.indices.empty()) {
            return;
        }
        const std::string tex_id = (batch.texture_index < mesh.texture_ids.size())
            ? mesh.texture_ids[batch.texture_index]
            : std::string{};
        const std::size_t b_start = write_batch_vertices(batch, pos_offset);

        const std::uint32_t first_key = quantize_rgb_key(batch.vertices[0].color);
        bool single_tint = true;
        for (std::size_t vi = 1; vi < batch.vertices.size(); ++vi) {
            if (quantize_rgb_key(batch.vertices[vi].color) != first_key) {
                single_tint = false;
                break;
            }
        }

        auto emit_face_list = [&](std::uint32_t rgb_key, const std::vector<ObjFace>& faces) {
            const std::string mat_name = ensure_material_written(tex_id, batch.bucket, rgb_key);
            if (emit_mat_group) {
                obj_out << "g " << mat_name << "\n";
            }
            obj_out << "usemtl " << mat_name << "\n";
            for (const auto& f : faces) {
                write_face(f);
            }
        };

        if (single_tint) {
            const std::string mat_name = ensure_material_written(tex_id, batch.bucket, first_key);
            if (emit_mat_group) {
                obj_out << "g " << mat_name << "\n";
            }
            obj_out << "usemtl " << mat_name << "\n";
            std::size_t i = 0;
            while (i + 2 < batch.indices.size()) {
                if (i + 5 < batch.indices.size() &&
                    batch.indices[i + 0] == batch.indices[i + 3] &&
                    batch.indices[i + 2] == batch.indices[i + 4]) {
                    write_face(ObjFace{
                        true,
                        {b_start + batch.indices[i + 0], b_start + batch.indices[i + 1],
                         b_start + batch.indices[i + 2], b_start + batch.indices[i + 5]}
                    });
                    i += 6;
                } else {
                    write_face(ObjFace{
                        false,
                        {b_start + batch.indices[i + 0], b_start + batch.indices[i + 1],
                         b_start + batch.indices[i + 2], 0}
                    });
                    i += 3;
                }
            }
        } else {
            std::map<std::uint32_t, std::vector<ObjFace>> grouped;
            std::size_t i = 0;
            while (i + 2 < batch.indices.size()) {
                const std::uint32_t vi0 = batch.indices[i + 0];
                const std::uint32_t key = (vi0 < batch.vertices.size())
                    ? quantize_rgb_key(batch.vertices[vi0].color)
                    : first_key;
                if (i + 5 < batch.indices.size() &&
                    batch.indices[i + 0] == batch.indices[i + 3] &&
                    batch.indices[i + 2] == batch.indices[i + 4]) {
                    grouped[key].push_back(ObjFace{
                        true,
                        {b_start + batch.indices[i + 0], b_start + batch.indices[i + 1],
                         b_start + batch.indices[i + 2], b_start + batch.indices[i + 5]}
                    });
                    i += 6;
                } else {
                    grouped[key].push_back(ObjFace{
                        false,
                        {b_start + batch.indices[i + 0], b_start + batch.indices[i + 1],
                         b_start + batch.indices[i + 2], 0}
                    });
                    i += 3;
                }
            }
            for (const auto& [rgb_key, faces] : grouped) {
                emit_face_list(rgb_key, faces);
            }
        }
    };

    // Emit static world batches according to GeometrySplitMode
    const bool has_non_empty_static = std::any_of(
        mesh.batches.begin(), mesh.batches.end(),
        [](const mesher::MeshBatch& b) { return !b.vertices.empty() && !b.indices.empty(); });

    if (has_non_empty_static) {
        if (split_mode == GeometrySplitMode::Monolithic) {
            obj_out << "o MMEP_World\n";
            ++stats.objects_written;
            for (const auto& batch : mesh.batches) {
                emit_obj_batch(batch, options.world_offset, options.split_groups_by_material);
            }
        } else if (split_mode == GeometrySplitMode::SplitByMaterial) {
            // Emit all static vertex pools once, then group faces cleanly into one `o MMEP_Mat_<mat>` per material!
            std::map<std::string, std::vector<ObjFace>> faces_by_mat;
            for (const auto& batch : mesh.batches) {
                if (batch.vertices.empty() || batch.indices.empty()) continue;
                const std::string tex_id = (batch.texture_index < mesh.texture_ids.size())
                    ? mesh.texture_ids[batch.texture_index]
                    : std::string{};
                const std::size_t b_start = write_batch_vertices(batch, options.world_offset);
                const std::uint32_t first_key = quantize_rgb_key(batch.vertices[0].color);
                std::size_t i = 0;
                while (i + 2 < batch.indices.size()) {
                    const std::uint32_t vi0 = batch.indices[i + 0];
                    const std::uint32_t rgb_key = (vi0 < batch.vertices.size())
                        ? quantize_rgb_key(batch.vertices[vi0].color)
                        : first_key;
                    const std::string mat_name = ensure_material_written(tex_id, batch.bucket, rgb_key);
                    if (i + 5 < batch.indices.size() &&
                        batch.indices[i + 0] == batch.indices[i + 3] &&
                        batch.indices[i + 2] == batch.indices[i + 4]) {
                        faces_by_mat[mat_name].push_back(ObjFace{
                            true,
                            {b_start + batch.indices[i + 0], b_start + batch.indices[i + 1],
                             b_start + batch.indices[i + 2], b_start + batch.indices[i + 5]}
                        });
                        i += 6;
                    } else {
                        faces_by_mat[mat_name].push_back(ObjFace{
                            false,
                            {b_start + batch.indices[i + 0], b_start + batch.indices[i + 1],
                             b_start + batch.indices[i + 2], 0}
                        });
                        i += 3;
                    }
                }
            }
            for (const auto& [mat_name, faces] : faces_by_mat) {
                if (faces.empty()) continue;
                obj_out << "o MMEP_Mat_" << mat_name << "\n";
                obj_out << "g " << mat_name << "\n";
                obj_out << "usemtl " << mat_name << "\n";
                ++stats.objects_written;
                for (const auto& f : faces) {
                    write_face(f);
                }
            }
        } else {
            // GeometrySplitMode::SplitByBlockType: group static batches by block_type_id
            std::map<std::string, std::vector<const mesher::MeshBatch*>> by_block;
            std::unordered_map<std::string, std::string> block_obj_owner;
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
                by_block[block_id].push_back(&batch);
            }
            for (const auto& [block_id, blist] : by_block) {
                std::string obj_name = "MMEP_Block_" + detail::sanitize_identifier(block_id, "unknown");
                if (auto it = block_obj_owner.find(obj_name); it != block_obj_owner.end() && it->second != block_id) {
                    char hbuf[16];
                    std::snprintf(hbuf, sizeof(hbuf), "_h%08x", detail::fnv1a_32(block_id));
                    obj_name += hbuf;
                } else {
                    block_obj_owner.emplace(obj_name, block_id);
                }
                obj_out << "o " << obj_name << "\n";
                ++stats.objects_written;
                for (const mesher::MeshBatch* bp : blist) {
                    emit_obj_batch(*bp, options.world_offset, false);
                }
            }
        }
    }

    for (const auto& sep : mesh.separated_objects) {
        if (sep.batches.empty()) continue;
        obj_out << "o " << sep.name << "\n";
        ++stats.objects_written;
        const std::array<float, 3> sep_off{
            sep.pivot_local[0] + options.world_offset[0],
            sep.pivot_local[1] + options.world_offset[1],
            sep.pivot_local[2] + options.world_offset[2],
        };
        for (const auto& batch : sep.batches) {
            emit_obj_batch(batch, sep_off, false);
        }
    }

    obj_out.flush();
    mtl_out.flush();
    if (!obj_out || !mtl_out) {
        obj_out.close();
        mtl_out.close();
        cleanup_tmps();
        return io::make_error("I/O error while finalizing OBJ/MTL export");
    }
    const auto obj_pos = obj_out.tellp();
    const auto mtl_pos = mtl_out.tellp();
    if (obj_pos > 0) obj_bytes = static_cast<std::uint64_t>(obj_pos);
    if (mtl_pos > 0) mtl_bytes = static_cast<std::uint64_t>(mtl_pos);
    }

    ec.clear();
    std::filesystem::rename(mtl_tmp, mtl_path, ec);
    if (ec) {
        cleanup_tmps();
        return io::make_error("Failed finalizing MTL file: " + ec.message());
    }
    ec.clear();
    std::filesystem::rename(obj_tmp, obj_path, ec);
    if (ec) {
        cleanup_tmps();
        return io::make_error("Failed finalizing OBJ file: " + ec.message());
    }
    if (obj_bytes > 0) io::add_session_bytes_written(obj_bytes);
    if (mtl_bytes > 0) io::add_session_bytes_written(mtl_bytes);
    return stats;
}

} // namespace mmep::exporter
