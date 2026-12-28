// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/export/obj_exporter.hpp"
#include "mmep/export/png_encode.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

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

namespace mmep::exporter {
namespace {

std::atomic<std::uint64_t> g_obj_tmp_seq{1};

std::uint32_t fnv1a_32(std::string_view sv) noexcept {
    std::uint32_t h = 2166136261U;
    for (unsigned char c : sv) {
        h ^= static_cast<std::uint32_t>(c);
        h *= 16777619U;
    }
    return h;
}

std::vector<std::uint8_t> make_obj_barrier_fallback_rgba() {
    std::vector<std::uint8_t> px(16ULL * 16ULL * 4ULL, 0U);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const float dx = static_cast<float>(x) - 7.5f;
            const float dy = static_cast<float>(y) - 7.5f;
            const float r = std::sqrt(dx * dx + dy * dy);
            const bool ring = (r >= 5.2f && r <= 7.2f);
            const bool slash = (r <= 6.2f && std::fabs(dx - dy) <= 1.25f);
            if (ring || slash) {
                const std::size_t off = (static_cast<std::size_t>(y) * 16ULL + static_cast<std::size_t>(x)) * 4ULL;
                px[off + 0] = 225U;
                px[off + 1] = 36U;
                px[off + 2] = 36U;
                px[off + 3] = 255U;
            }
        }
    }
    return px;
}

std::string sanitize_material_base(std::string_view raw, assets::AlphaClass bucket) {
    std::string out;
    out.reserve(raw.size() + 12);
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
    } else {
        out.append("_opaque");
    }
    return out;
}

std::string sanitize_texture_filename_base(std::string_view raw) {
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

std::uint32_t pack_rgb_key(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept {
    return (static_cast<std::uint32_t>(r) << 16U) |
           (static_cast<std::uint32_t>(g) << 8U) |
           static_cast<std::uint32_t>(b);
}

std::uint32_t quantize_rgb_key(const std::array<std::uint8_t, 4>& c) noexcept {
    // Keep exact white untouched; quantize tinted vertices to 4-unit steps (~64 levels/channel)
    // so multi-biome gradients stay faithful without exploding into thousands of materials.
    if (c[0] >= 254U && c[1] >= 254U && c[2] >= 254U) {
        return pack_rgb_key(255U, 255U, 255U);
    }
    const auto q = [](std::uint8_t v) noexcept -> std::uint8_t {
        const int stepped = (static_cast<int>(v) + 2) / 4 * 4;
        return static_cast<std::uint8_t>(std::clamp(stepped, 0, 255));
    };
    return pack_rgb_key(q(c[0]), q(c[1]), q(c[2]));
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
    obj_out << "mtllib " << mtl_filename << "\n\n";

    mtl_out << "# Materials exported by MMEP\n\n";

    std::set<std::string> written_materials;
    std::set<std::string> written_textures;
    std::unordered_map<std::string, std::string> mat_owner_raw;
    std::unordered_map<std::string, std::string> tex_owner_raw;
    const auto textures_dir = out_dir / "textures";

    auto make_unique_mat_name = [&](const std::string& raw_tex_id,
                                    assets::AlphaClass bucket,
                                    const std::string& tint_suffix) -> std::string {
        const std::string base = sanitize_material_base(raw_tex_id, bucket) + tint_suffix;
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
        std::snprintf(hbuf, sizeof(hbuf), "_h%08x", fnv1a_32(owner_key));
        return base + hbuf;
    };

    auto make_unique_tex_file = [&](const std::string& raw_tex_id,
                                    const std::string& mat_name,
                                    bool is_tinted) -> std::string {
        if (is_tinted) {
            return mat_name + "_tinted.png";
        }
        const std::string base = sanitize_texture_filename_base(raw_tex_id);
        auto it = tex_owner_raw.find(base);
        if (it == tex_owner_raw.end()) {
            tex_owner_raw.emplace(base, raw_tex_id);
            return base;
        }
        if (it->second == raw_tex_id) {
            return base;
        }
        char hbuf[24];
        std::snprintf(hbuf, sizeof(hbuf), "_h%08x.png", fnv1a_32(raw_tex_id));
        return base.substr(0, base.size() - 4) + hbuf;
    };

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
        const std::string mat_name = make_unique_mat_name(tex_id, bucket, tint_suffix);
        const std::string tex_file = make_unique_tex_file(tex_id, mat_name, is_tinted);

        if (!written_materials.contains(mat_name)) {
            written_materials.insert(mat_name);
            ++stats.materials_written;
            mtl_out << "newmtl " << mat_name << "\n";
            mtl_out << "Ka 0.0000 0.0000 0.0000\n";
            if (options.export_textures && is_tinted) {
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

            if (options.export_textures) {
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
                        const auto barrier = make_obj_barrier_fallback_rgba();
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
                            const auto b = make_obj_barrier_fallback_rgba();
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

    auto emit_obj_batch = [&](const mesher::MeshBatch& batch, const std::array<float, 3>& pos_offset) {
        if (batch.vertices.empty() || batch.indices.empty()) {
            return;
        }

        const std::string tex_id = (batch.texture_index < mesh.texture_ids.size())
            ? mesh.texture_ids[batch.texture_index]
            : std::string{};

        // Emit vertex pool once for this batch; faces can reference different quantized tint materials
        // without duplicating vertices when a batch mixes biome/redstone/solid_fallback vertex colors!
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

        // Fast check: does the entire batch share a single quantized RGB color?
        const std::uint32_t first_key = quantize_rgb_key(batch.vertices[0].color);
        bool single_tint = true;
        for (std::size_t vi = 1; vi < batch.vertices.size(); ++vi) {
            if (quantize_rgb_key(batch.vertices[vi].color) != first_key) {
                single_tint = false;
                break;
            }
        }

        struct ObjFace {
            bool is_quad = false;
            std::size_t idx[4]{};
        };

        auto emit_face_list = [&](std::uint32_t rgb_key, const std::vector<ObjFace>& faces) {
            const std::string mat_name = ensure_material_written(tex_id, batch.bucket, rgb_key);
            if (options.split_groups_by_material) {
                obj_out << "g " << mat_name << "\n";
            }
            obj_out << "usemtl " << mat_name << "\n";
            for (const auto& f : faces) {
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
            }
        };

        if (single_tint) {
            const std::string mat_name = ensure_material_written(tex_id, batch.bucket, first_key);
            if (options.split_groups_by_material) {
                obj_out << "g " << mat_name << "\n";
            }
            obj_out << "usemtl " << mat_name << "\n";
            std::size_t i = 0;
            while (i + 2 < batch.indices.size()) {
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
                        {v_base + batch.indices[i + 0], v_base + batch.indices[i + 1],
                         v_base + batch.indices[i + 2], v_base + batch.indices[i + 5]}
                    });
                    i += 6;
                } else {
                    grouped[key].push_back(ObjFace{
                        false,
                        {v_base + batch.indices[i + 0], v_base + batch.indices[i + 1],
                         v_base + batch.indices[i + 2], 0}
                    });
                    i += 3;
                }
            }
            for (const auto& [rgb_key, faces] : grouped) {
                emit_face_list(rgb_key, faces);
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
