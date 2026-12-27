// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/export/obj_exporter.hpp"
#include "mmep/export/png_encode.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <set>
#include <string>

namespace mmep::exporter {
namespace {

std::string sanitize_material_name(std::string_view raw, assets::AlphaClass bucket) {
    std::string out;
    out.reserve(raw.size() + 8);
    if (raw.empty()) {
        out = "mmep_missing";
    } else {
        for (char ch : raw) {
            const unsigned char uch = static_cast<unsigned char>(ch);
            if (std::isalnum(uch) || ch == '_') {
                out.push_back(ch);
            } else {
                out.push_back('_');
            }
        }
    }
    if (bucket == assets::AlphaClass::Cutout) {
        out.append("_cutout");
    } else if (bucket == assets::AlphaClass::Translucent) {
        out.append("_blend");
    }
    return out;
}

std::string sanitize_texture_filename(std::string_view raw) {
    std::string out;
    out.reserve(raw.size() + 4);
    if (raw.empty()) {
        return "mmep_missing.png";
    }
    for (char ch : raw) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (std::isalnum(uch) || ch == '_' || ch == '-') {
            out.push_back(ch);
        } else {
            out.push_back('_');
        }
    }
    out.append(".png");
    return out;
}

std::array<float, 3> average_batch_tint(const mesher::MeshBatch& batch) noexcept {
    if (batch.vertices.empty()) {
        return {1.0f, 1.0f, 1.0f};
    }
    double sr = 0.0;
    double sg = 0.0;
    double sb = 0.0;
    for (const auto& v : batch.vertices) {
        sr += static_cast<double>(v.color[0]) / 255.0;
        sg += static_cast<double>(v.color[1]) / 255.0;
        sb += static_cast<double>(v.color[2]) / 255.0;
    }
    const auto inv = 1.0 / static_cast<double>(batch.vertices.size());
    return {
        static_cast<float>(sr * inv),
        static_cast<float>(sg * inv),
        static_cast<float>(sb * inv)
    };
}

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

    auto mtl_path = obj_path;
    mtl_path.replace_extension(".mtl");
    const std::string mtl_filename = io::path_to_utf8(mtl_path.filename());

    std::ofstream obj_out(obj_path, std::ios::binary | std::ios::trunc);
    if (!obj_out) {
        return io::make_error("Cannot open OBJ file for writing: " + io::path_to_utf8(obj_path));
    }
    std::ofstream mtl_out(mtl_path, std::ios::binary | std::ios::trunc);
    if (!mtl_out) {
        return io::make_error("Cannot open MTL file for writing: " + io::path_to_utf8(mtl_path));
    }

    obj_out << std::fixed << std::setprecision(5);
    mtl_out << std::fixed << std::setprecision(4);

    obj_out << "# Exported by MMEP (MPL-2.0)\n";
    obj_out << "# Origin block: " << mesh.origin.x << " " << mesh.origin.y << " " << mesh.origin.z << "\n";
    obj_out << "mtllib " << mtl_filename << "\n\n";

    mtl_out << "# Materials exported by MMEP\n\n";

    ObjExportStats stats;
    std::set<std::string> written_materials;
    std::set<std::string> written_textures;
    const auto textures_dir = out_dir / "textures";

    std::size_t v_base = 1; // Wavefront OBJ uses 1-based vertex indices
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

    auto emit_obj_batch = [&](const mesher::MeshBatch& batch, const std::array<float, 3>& pos_offset) {
        if (batch.vertices.empty() || batch.indices.empty()) {
            return;
        }

        const std::string tex_id = (batch.texture_index < mesh.texture_ids.size())
            ? mesh.texture_ids[batch.texture_index]
            : std::string{};
        const auto kd = average_batch_tint(batch);
        const bool is_tinted = (kd[0] < 0.995f || kd[1] < 0.995f || kd[2] < 0.995f);
        const std::uint8_t kr = static_cast<std::uint8_t>(std::clamp(kd[0] * 255.0f + 0.5f, 0.0f, 255.0f));
        const std::uint8_t kg = static_cast<std::uint8_t>(std::clamp(kd[1] * 255.0f + 0.5f, 0.0f, 255.0f));
        const std::uint8_t kb = static_cast<std::uint8_t>(std::clamp(kd[2] * 255.0f + 0.5f, 0.0f, 255.0f));
        std::string tint_suffix;
        if (is_tinted) {
            char hexbuf[16];
            std::snprintf(hexbuf, sizeof(hexbuf), "_t%02x%02x%02x", kr, kg, kb);
            tint_suffix = hexbuf;
        }
        const std::string mat_name = sanitize_material_name(tex_id, batch.bucket) + tint_suffix;
        const std::string tex_file = is_tinted
            ? (mat_name + "_tinted.png")
            : sanitize_texture_filename(tex_id);

        if (!written_materials.contains(mat_name)) {
            written_materials.insert(mat_name);
            ++stats.materials_written;
            mtl_out << "newmtl " << mat_name << "\n";
            mtl_out << "Ka 0.0000 0.0000 0.0000\n";
            // When exporting tinted textures, tint is already baked into map_Kd pixels:
            // emit neutral Kd 1 1 1 so OBJ readers (Blender) do NOT apply double-tint (Kd * map_Kd)!
            if (options.export_textures && is_tinted) {
                mtl_out << "Kd 1.0000 1.0000 1.0000\n";
            } else {
                mtl_out << "Kd " << kd[0] << " " << kd[1] << " " << kd[2] << "\n";
            }
            mtl_out << "Ks 0.0000 0.0000 0.0000\n";
            mtl_out << "Ns 0.0000\n";
            mtl_out << "Pm 0.0000\n";
            if (batch.bucket == assets::AlphaClass::Translucent) {
                // Smooth low roughness for water/glass/ice; alpha comes directly from PNG alpha via map_d
                mtl_out << "Pr 0.1500\n";
                mtl_out << "illum 2\n";
            } else {
                // Matte roughness prevents blinding moving mirror glare on snow/stone/wood in Blender 4.x/5.x
                mtl_out << "Pr 0.9500\n";
                mtl_out << "illum 1\n";
            }
            mtl_out << "d 1.0000\n";

            if (options.export_textures) {
                if (!written_textures.contains(tex_file)) {
                    written_textures.insert(tex_file);
                    const auto dst_png = textures_dir / io::path_from_utf8(tex_file);
                    bool wrote_tex = false;
                    if (!tex_id.empty() && tex_id != "mmep:missing" && tex_id != "mmep:solid_fallback") {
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
                        const std::uint8_t r = static_cast<std::uint8_t>(std::clamp(kd[0] * 255.0f, 0.0f, 255.0f));
                        const std::uint8_t g = static_cast<std::uint8_t>(std::clamp(kd[1] * 255.0f, 0.0f, 255.0f));
                        const std::uint8_t b = static_cast<std::uint8_t>(std::clamp(kd[2] * 255.0f, 0.0f, 255.0f));
                        const std::uint8_t a = (batch.bucket == assets::AlphaClass::Translucent) ? 175U : 255U;
                        for (std::size_t pi = 0; pi < solid.size(); pi += 4) {
                            solid[pi + 0] = r;
                            solid[pi + 1] = g;
                            solid[pi + 2] = b;
                            solid[pi + 3] = a;
                        }
                        if (write_rgba_png_file(dst_png, 16, 16, solid).ok()) {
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
                if (batch.bucket != assets::AlphaClass::Opaque) {
                    // Use mat_name (includes _cutout/_blend + tint suffix) so Cutout & Translucent
                    // alpha masks of the same base texture NEVER collide or overwrite each other.
                    const std::string alpha_file = mat_name + "_alpha.png";
                    bool alpha_ready = written_textures.contains(alpha_file);
                    if (!alpha_ready) {
                        const auto dst_alpha = textures_dir / io::path_from_utf8(alpha_file);
                        std::vector<std::uint8_t> mask_rgba;
                        int mw = 0;
                        int mh = 0;
                        if (!tex_id.empty() && tex_id != "mmep:missing" && tex_id != "mmep:solid_fallback") {
                            if (auto loaded = textures.load_texture(tex_id)) {
                                const auto& t = *loaded.value();
                                mw = t.frame_width;
                                mh = t.frame_height;
                                mask_rgba.resize(t.rgba_first_frame.size());
                                for (std::size_t pi = 0; pi + 3 < t.rgba_first_frame.size(); pi += 4) {
                                    const std::uint8_t a = t.rgba_first_frame[pi + 3];
                                    const std::uint8_t m = (batch.bucket == assets::AlphaClass::Cutout)
                                        ? ((a >= 128U) ? 255U : 0U)
                                        : a;
                                    mask_rgba[pi + 0] = m;
                                    mask_rgba[pi + 1] = m;
                                    mask_rgba[pi + 2] = m;
                                    mask_rgba[pi + 3] = m; // R=G=B=A=m works for BOTH luminance & Alpha readers (Blender 5.3.1!)
                                }
                            }
                        } else if (tex_id == "mmep:solid_fallback") {
                            mw = 16;
                            mh = 16;
                            const std::uint8_t m = (batch.bucket == assets::AlphaClass::Translucent) ? 175U : 255U;
                            mask_rgba.assign(16ULL * 16ULL * 4ULL, m);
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

        if (options.split_groups_by_material) {
            obj_out << "g " << mat_name << "\n";
        }
        obj_out << "usemtl " << mat_name << "\n";

        for (const auto& v : batch.vertices) {
            const auto tp = transform_vec(
                (v.pos[0] + pos_offset[0]) * options.scale,
                (v.pos[1] + pos_offset[1]) * options.scale,
                (v.pos[2] + pos_offset[2]) * options.scale);
            obj_out << "v " << tp[0] << " " << tp[1] << " " << tp[2] << "\n";
        }
        for (const auto& v : batch.vertices) {
            const float out_v = options.flip_v ? (1.0f - v.uv[1]) : v.uv[1];
            obj_out << "vt " << v.uv[0] << " " << out_v << "\n";
        }
        for (const auto& v : batch.vertices) {
            const auto tn = transform_vec(v.normal[0], v.normal[1], v.normal[2]);
            obj_out << "vn " << tn[0] << " " << tn[1] << " " << tn[2] << "\n";
        }

        std::size_t i = 0;
        while (i + 2 < batch.indices.size()) {
            // Reconstruct clean 4-vertex quad when two consecutive triangles share a diagonal (0,1,2 + 0,2,3)
            if (i + 5 < batch.indices.size() &&
                batch.indices[i + 0] == batch.indices[i + 3] &&
                batch.indices[i + 2] == batch.indices[i + 4]) {
                const std::size_t q0 = v_base + batch.indices[i + 0];
                const std::size_t q1 = v_base + batch.indices[i + 1];
                const std::size_t q2 = v_base + batch.indices[i + 2];
                const std::size_t q3 = v_base + batch.indices[i + 5];
                obj_out << "f "
                        << q0 << "/" << q0 << "/" << q0 << " "
                        << q1 << "/" << q1 << "/" << q1 << " "
                        << q2 << "/" << q2 << "/" << q2 << " "
                        << q3 << "/" << q3 << "/" << q3 << "\n";
                ++stats.quads_written;
                stats.triangles_written += 2;
                i += 6;
            } else {
                const std::size_t i0 = v_base + batch.indices[i + 0];
                const std::size_t i1 = v_base + batch.indices[i + 1];
                const std::size_t i2 = v_base + batch.indices[i + 2];
                obj_out << "f "
                        << i0 << "/" << i0 << "/" << i0 << " "
                        << i1 << "/" << i1 << "/" << i1 << " "
                        << i2 << "/" << i2 << "/" << i2 << "\n";
                ++stats.triangles_written;
                i += 3;
            }
        }

        v_base += batch.vertices.size();
        stats.vertices_written += batch.vertices.size();
    };

    if (!mesh.batches.empty()) {
        if (!mesh.separated_objects.empty()) {
            obj_out << "o MMEP_World\n";
        }
        for (const auto& batch : mesh.batches) {
            emit_obj_batch(batch, options.world_offset);
        }
    }
    for (const auto& sep : mesh.separated_objects) {
        if (sep.batches.empty()) continue;
        obj_out << "o " << sep.name << "\n";
        const std::array<float, 3> sep_off{
            sep.pivot_local[0] + options.world_offset[0],
            sep.pivot_local[1] + options.world_offset[1],
            sep.pivot_local[2] + options.world_offset[2],
        };
        for (const auto& batch : sep.batches) {
            emit_obj_batch(batch, sep_off);
        }
    }

    if (!obj_out || !mtl_out) {
        return io::make_error("I/O error while finalizing OBJ/MTL export");
    }
    const auto obj_pos = obj_out.tellp();
    const auto mtl_pos = mtl_out.tellp();
    if (obj_pos > 0) io::add_session_bytes_written(static_cast<std::uint64_t>(obj_pos));
    if (mtl_pos > 0) io::add_session_bytes_written(static_cast<std::uint64_t>(mtl_pos));
    return stats;
}

} // namespace mmep::exporter
