// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/export/glb_exporter.hpp"
#include "mmep/export/png_encode.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace mmep::exporter {
namespace {

std::atomic<std::uint64_t> g_glb_tmp_seq{1};

std::vector<std::uint8_t> make_barrier_fallback_rgba() {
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

struct AtlasTile {
    std::uint32_t texture_index = 0;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
    int atlas_x = 0;
    int atlas_y = 0;
};

struct PackedAtlas {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
    std::vector<AtlasTile> tiles_by_tex_index;
};

int next_pow2(int v) noexcept {
    int p = 1;
    while (p < v && p < 16384) {
        p <<= 1;
    }
    return p;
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

void blit_pixel(
    std::vector<std::uint8_t>& dst,
    int dst_w,
    int dst_x,
    int dst_y,
    const std::uint8_t* src_px) noexcept {
    const std::size_t off =
        (static_cast<std::size_t>(dst_y) * static_cast<std::size_t>(dst_w) +
         static_cast<std::size_t>(dst_x)) * 4;
    std::memcpy(dst.data() + off, src_px, 4);
}

bool batch_has_vertex_tint(const mesher::MeshBatch& batch) noexcept {
    for (const auto& v : batch.vertices) {
        if (v.color[0] != 255 || v.color[1] != 255 || v.color[2] != 255 || v.color[3] != 255) {
            return true;
        }
    }
    return false;
}

// glTF 2.0 requires COLOR_0 vertex colors in linear RGB space (while MMEP biome tints are sRGB).
// Encode in 16-bit normalized UNSIGNED_SHORT (0..65535) to eliminate 8-bit linear shadow posterization.
std::uint16_t srgb_u8_to_linear_u16(std::uint8_t c) noexcept {
    if (c == 0) return 0U;
    if (c == 255) return 65535U;
    const double s = static_cast<double>(c) / 255.0;
    const double lin = (s <= 0.04045)
        ? (s / 12.92)
        : std::pow((s + 0.055) / 1.055, 2.4);
    const long q = std::lround(std::clamp(lin, 0.0, 1.0) * 65535.0);
    return static_cast<std::uint16_t>(std::clamp<long>(q, 0L, 65535L));
}

io::Result<PackedAtlas> build_texture_atlas(
    const mesher::MeshResult& mesh,
    assets::TextureRegistry& textures,
    int gutter_px) {
    gutter_px = std::clamp(gutter_px, 0, 8);

    std::vector<bool> used(mesh.texture_ids.size(), false);
    for (const auto& batch : mesh.batches) {
        if (!batch.vertices.empty() && !batch.indices.empty() && batch.texture_index < used.size()) {
            used[batch.texture_index] = true;
        }
    }
    // Include textures referenced exclusively by separated objects (doors, chests, missing blocks, display entities!)
    for (const auto& sep : mesh.separated_objects) {
        for (const auto& batch : sep.batches) {
            if (!batch.vertices.empty() && !batch.indices.empty() && batch.texture_index < used.size()) {
                used[batch.texture_index] = true;
            }
        }
    }

    std::vector<AtlasTile> tiles;
    std::uint64_t total_area = 0;
    int max_tile_w = 16;

    for (std::uint32_t idx = 0; idx < mesh.texture_ids.size(); ++idx) {
        if (!used[idx]) {
            continue;
        }
        AtlasTile tile;
        tile.texture_index = idx;

        const std::string& tex_id = mesh.texture_ids[idx];
        bool loaded_ok = false;
        if (tex_id == "mmep:solid_fallback") {
            tile.width = 16;
            tile.height = 16;
            tile.rgba.assign(16ULL * 16ULL * 4ULL, 255U);
            loaded_ok = true;
        } else if (tex_id == "mmep:barrier_fallback") {
            tile.width = 16;
            tile.height = 16;
            tile.rgba = make_barrier_fallback_rgba();
            loaded_ok = true;
        } else if (!tex_id.empty() && tex_id != "mmep:missing") {
            if (auto loaded = textures.load_texture(tex_id)) {
                const auto& t = *loaded.value();
                if (t.frame_width > 0 && t.frame_height > 0 && !t.rgba_first_frame.empty()) {
                    tile.width = t.frame_width;
                    tile.height = t.frame_height;
                    tile.rgba = t.rgba_first_frame;
                    loaded_ok = true;
                }
            }
        }
        if (!loaded_ok) {
            tile.width = 16;
            tile.height = 16;
            tile.rgba = make_missing_checkerboard_rgba();
        }

        const int pw = tile.width + 2 * gutter_px;
        const int ph = tile.height + 2 * gutter_px;
        total_area += static_cast<std::uint64_t>(pw) * static_cast<std::uint64_t>(ph);
        max_tile_w = std::max(max_tile_w, pw);
        tiles.push_back(std::move(tile));
    }

    PackedAtlas atlas;
    atlas.tiles_by_tex_index.resize(mesh.texture_ids.size());

    if (tiles.empty()) {
        atlas.width = 16;
        atlas.height = 16;
        atlas.rgba = make_missing_checkerboard_rgba();
        return atlas;
    }

    std::sort(tiles.begin(), tiles.end(), [](const AtlasTile& a, const AtlasTile& b) {
        if (a.height != b.height) return a.height > b.height;
        return a.width > b.width;
    });

    constexpr int kMaxAtlasDim = 16384;
    if (max_tile_w > kMaxAtlasDim) {
        return io::make_error("Single texture tile exceeds 16384px GLB atlas limit");
    }

    const int est_side = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(total_area) * 1.25)));
    int atlas_w = std::clamp(next_pow2(std::max(est_side, max_tile_w)), 64, 8192);
    if (atlas_w < max_tile_w) {
        atlas_w = next_pow2(max_tile_w);
    }

    auto pack_shelves = [&](int width_limit) -> int {
        int cur_x = 0;
        int cur_y = 0;
        int shelf_h = 0;
        for (auto& tile : tiles) {
            const int pw = tile.width + 2 * gutter_px;
            const int ph = tile.height + 2 * gutter_px;
            if (pw > width_limit) {
                return kMaxAtlasDim + 1;
            }
            if (cur_x + pw > width_limit) {
                cur_x = 0;
                cur_y += shelf_h;
                shelf_h = 0;
            }
            if (cur_y > kMaxAtlasDim - ph) {
                return kMaxAtlasDim + 1;
            }
            tile.atlas_x = cur_x + gutter_px;
            tile.atlas_y = cur_y + gutter_px;
            cur_x += pw;
            shelf_h = std::max(shelf_h, ph);
        }
        return cur_y + shelf_h;
    };

    int required_h = pack_shelves(atlas_w);
    if (required_h > kMaxAtlasDim && atlas_w < kMaxAtlasDim) {
        atlas_w = kMaxAtlasDim;
        required_h = pack_shelves(atlas_w);
    }
    if (atlas_w > kMaxAtlasDim || required_h > kMaxAtlasDim) {
        return io::make_error("Packed texture atlas exceeds 16384x16384 limit");
    }

    const int atlas_h = next_pow2(std::max(16, required_h));
    if (atlas_w > kMaxAtlasDim || atlas_h > kMaxAtlasDim || atlas_h < required_h) {
        return io::make_error("Packed texture atlas exceeds 16384x16384 limit");
    }

    atlas.width = atlas_w;
    atlas.height = atlas_h;
    atlas.rgba.assign(
        static_cast<std::size_t>(atlas_w) * static_cast<std::size_t>(atlas_h) * 4, 0);

    for (auto& tile : tiles) {
        if (tile.atlas_x - gutter_px < 0 ||
            tile.atlas_y - gutter_px < 0 ||
            tile.atlas_x + tile.width + gutter_px > atlas.width ||
            tile.atlas_y + tile.height + gutter_px > atlas.height) {
            return io::make_error("Packed texture tile exceeds allocated GLB atlas bounds");
        }
        for (int dy = -gutter_px; dy < tile.height + gutter_px; ++dy) {
            const int sy = std::clamp(dy, 0, tile.height - 1);
            for (int dx = -gutter_px; dx < tile.width + gutter_px; ++dx) {
                const int sx = std::clamp(dx, 0, tile.width - 1);
                const std::size_t src_off =
                    (static_cast<std::size_t>(sy) * static_cast<std::size_t>(tile.width) +
                     static_cast<std::size_t>(sx)) * 4;
                blit_pixel(
                    atlas.rgba,
                    atlas.width,
                    tile.atlas_x + dx,
                    tile.atlas_y + dy,
                    tile.rgba.data() + src_off);
            }
        }
        AtlasTile meta;
        meta.texture_index = tile.texture_index;
        meta.width = tile.width;
        meta.height = tile.height;
        meta.atlas_x = tile.atlas_x;
        meta.atlas_y = tile.atlas_y;
        atlas.tiles_by_tex_index[tile.texture_index] = meta;
    }

    return atlas;
}

struct SplitBucket {
    std::string name;
    assets::AlphaClass alpha = assets::AlphaClass::Opaque;
    bool tinted = false;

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
    auto atlas_res = build_texture_atlas(mesh, textures, options.atlas_gutter_px);
    if (!atlas_res) {
        return atlas_res.error();
    }
    const PackedAtlas& atlas = atlas_res.value();

    // 6 clean buckets: separating Opaque / Cutout / Translucent into independent glTF nodes
    // and omitting COLOR_0 on untinted geometry eliminates EEVEE alpha-sort & vertex-color overhead!
    auto make_bucket = [](std::string name, assets::AlphaClass alpha, bool tinted) {
        SplitBucket b;
        b.name = std::move(name);
        b.alpha = alpha;
        b.tinted = tinted;
        return b;
    };
    std::array<SplitBucket, 6> buckets = {
        make_bucket("MMEP_Opaque",             assets::AlphaClass::Opaque,      false),
        make_bucket("MMEP_Opaque_Tinted",      assets::AlphaClass::Opaque,      true),
        make_bucket("MMEP_Cutout",             assets::AlphaClass::Cutout,      false),
        make_bucket("MMEP_Cutout_Tinted",      assets::AlphaClass::Cutout,      true),
        make_bucket("MMEP_Translucent",        assets::AlphaClass::Translucent, false),
        make_bucket("MMEP_Translucent_Tinted", assets::AlphaClass::Translucent, true),
    };

    const float inv_aw = 1.0f / static_cast<float>(atlas.width);
    const float inv_ah = 1.0f / static_cast<float>(atlas.height);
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

    for (const auto& batch : mesh.batches) {
        if (batch.vertices.empty() || batch.indices.empty()) {
            continue;
        }
        const bool is_tinted = batch_has_vertex_tint(batch);
        const std::size_t slot = static_cast<std::size_t>(batch.bucket) * 2 + (is_tinted ? 1U : 0U);
        auto& dst = buckets[slot];
        const auto base_v = static_cast<std::uint32_t>(dst.positions.size() / 3);

        const AtlasTile tile = (batch.texture_index < atlas.tiles_by_tex_index.size())
            ? atlas.tiles_by_tex_index[batch.texture_index]
            : AtlasTile{};

        for (const auto& v : batch.vertices) {
            const auto tp = transform_vec(v.pos[0] * sc, v.pos[1] * sc, v.pos[2] * sc);
            const auto tn = transform_vec(v.normal[0], v.normal[1], v.normal[2]);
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

            const float clamped_u = std::clamp(v.uv[0], 0.0f, 1.0f);
            const float clamped_v = std::clamp(v.uv[1], 0.0f, 1.0f);
            const float au = (static_cast<float>(tile.atlas_x) + clamped_u * static_cast<float>(tile.width)) * inv_aw;
            const float av = (static_cast<float>(tile.atlas_y) + clamped_v * static_cast<float>(tile.height)) * inv_ah;
            dst.uvs.push_back(au);
            dst.uvs.push_back(av);

            if (is_tinted) {
                dst.colors.push_back(srgb_u8_to_linear_u16(v.color[0]));
                dst.colors.push_back(srgb_u8_to_linear_u16(v.color[1]));
                dst.colors.push_back(srgb_u8_to_linear_u16(v.color[2]));
                dst.colors.push_back(static_cast<std::uint16_t>(static_cast<std::uint32_t>(v.color[3]) * 257U));
            }
        }

        for (std::uint32_t idx : batch.indices) {
            dst.indices.push_back(base_v + idx);
        }
    }

    auto atlas_png_res = encode_rgba_to_png(atlas.width, atlas.height, atlas.rgba);
    if (!atlas_png_res) {
        return atlas_png_res.error();
    }

    std::error_code ec;
    const auto out_dir = glb_path.has_parent_path() ? glb_path.parent_path() : std::filesystem::path(".");
    std::filesystem::create_directories(out_dir, ec);
    if (ec) {
        return io::make_error("Failed creating GLB output directory: " + ec.message());
    }

    std::vector<std::uint8_t> bin;
    nlohmann::json buffer_views = nlohmann::json::array();
    nlohmann::json accessors = nlohmann::json::array();
    nlohmann::json materials = nlohmann::json::array();
    nlohmann::json meshes = nlohmann::json::array();
    nlohmann::json nodes = nlohmann::json::array();
    nlohmann::json images = nlohmann::json::array();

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
        // RFC 3986 percent-encoding for glTF 2.0 image.uri (spaces, #, %, Cyrillic, etc.)
        std::string encoded_uri;
        encoded_uri.reserve(atlas_name.size() * 2);
        static constexpr char kHex[] = "0123456789ABCDEF";
        for (unsigned char c : atlas_name) {
            const bool unreserved =
                (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
            if (unreserved) {
                encoded_uri.push_back(static_cast<char>(c));
            } else {
                encoded_uri.push_back('%');
                encoded_uri.push_back(kHex[(c >> 4U) & 0x0FU]);
                encoded_uri.push_back(kHex[c & 0x0FU]);
            }
        }
        images.push_back({
            {"uri", encoded_uri},
            {"name", "MMEP_Atlas"}
        });
    }

    // Node 0 is the parent container "MMEP_World"
    nodes.push_back({{"name", "MMEP_World"}});
    nlohmann::json child_node_indices = nlohmann::json::array();

    // Shared material per (AlphaClass, tinted) pair (at most 6 materials total!)
    // Separating tinted vs untinted prevents Blender multi-primitive meshes from sharing a
    // ShaderNodeVertexColor material with untinted primitives (which would render black!).
    std::array<int, 6> alpha_mat_index = {-1, -1, -1, -1, -1, -1};
    auto get_or_create_material = [&](assets::AlphaClass alpha, bool tinted) -> int {
        const std::size_t idx = static_cast<std::size_t>(alpha) * 2U + (tinted ? 1U : 0U);
        if (alpha_mat_index[idx] >= 0) {
            return alpha_mat_index[idx];
        }
        const int mat_id = static_cast<int>(materials.size());
        nlohmann::json mat = {
            {"pbrMetallicRoughness", {
                {"baseColorTexture", {{"index", 0}}},
                {"metallicFactor", 0.0},
                {"roughnessFactor", 1.0}
            }}
        };
        if (alpha == assets::AlphaClass::Opaque) {
            mat["name"] = tinted ? "MMEP_Opaque_Tinted" : "MMEP_Opaque";
            mat["alphaMode"] = "OPAQUE";
            mat["doubleSided"] = false;
        } else if (alpha == assets::AlphaClass::Cutout) {
            mat["name"] = tinted ? "MMEP_Cutout_Tinted" : "MMEP_Cutout";
            mat["alphaMode"] = "MASK";
            mat["alphaCutoff"] = 0.5;
            mat["doubleSided"] = options.double_sided_transparent;
        } else {
            mat["name"] = tinted ? "MMEP_Translucent_Tinted" : "MMEP_Translucent";
            mat["alphaMode"] = "BLEND";
            mat["doubleSided"] = options.double_sided_transparent;
        }
        materials.push_back(std::move(mat));
        alpha_mat_index[idx] = mat_id;
        return mat_id;
    };

    GlbExportStats stats;
    stats.atlas_width = atlas.width;
    stats.atlas_height = atlas.height;
    for (const auto& t : atlas.tiles_by_tex_index) {
        if (t.width > 0 && t.height > 0) {
            ++stats.textures_packed;
        }
    }

    for (const auto& b : buckets) {
        if (b.indices.empty()) {
            continue;
        }
        const std::size_t vcount = b.positions.size() / 3;
        const std::size_t icount = b.indices.size();

        const auto pos_bv = append_bin_view(bin, buffer_views, b.positions.data(), b.positions.size() * sizeof(float), 34962);
        const auto nrm_bv = append_bin_view(bin, buffer_views, b.normals.data(), b.normals.size() * sizeof(float), 34962);
        const auto uv_bv  = append_bin_view(bin, buffer_views, b.uvs.data(), b.uvs.size() * sizeof(float), 34962);

        const std::size_t pos_acc = accessors.size();
        accessors.push_back({
            {"bufferView", pos_bv}, {"componentType", 5126}, {"count", vcount}, {"type", "VEC3"},
            {"min", {b.pos_min[0], b.pos_min[1], b.pos_min[2]}},
            {"max", {b.pos_max[0], b.pos_max[1], b.pos_max[2]}}
        });
        const std::size_t nrm_acc = accessors.size();
        accessors.push_back({{"bufferView", nrm_bv}, {"componentType", 5126}, {"count", vcount}, {"type", "VEC3"}});
        const std::size_t uv_acc = accessors.size();
        accessors.push_back({{"bufferView", uv_bv}, {"componentType", 5126}, {"count", vcount}, {"type", "VEC2"}});

        nlohmann::json attrs = {
            {"POSITION", pos_acc},
            {"NORMAL", nrm_acc},
            {"TEXCOORD_0", uv_acc}
        };

        if (b.tinted && !b.colors.empty()) {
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

        const int mat_idx = get_or_create_material(b.alpha, b.tinted && !b.colors.empty());
        const std::size_t mesh_idx = meshes.size();
        meshes.push_back({
            {"name", b.name},
            {"primitives", nlohmann::json::array({{
                {"attributes", std::move(attrs)},
                {"indices", idx_acc},
                {"material", mat_idx}
            }})}
        });

        const std::size_t node_idx = nodes.size();
        nodes.push_back({{"name", b.name}, {"mesh", mesh_idx}});
        child_node_indices.push_back(node_idx);

        stats.vertices_written += vcount;
        stats.triangles_written += icount / 3;
    }
    // Release intermediate static geometry buckets immediately to avoid 3x-4x peak RAM.
    for (auto& b : buckets) {
        b = SplitBucket{};
    }

    // Emit separated animatable block objects (each with its own local hinge/base pivot translation)
    if (!mesh.separated_objects.empty()) {
        nlohmann::json anim_children = nlohmann::json::array();
        for (const auto& sep : mesh.separated_objects) {
            std::array<SplitBucket, 6> obj_buckets = {
                make_bucket("Opaque",             assets::AlphaClass::Opaque,      false),
                make_bucket("Opaque_Tinted",      assets::AlphaClass::Opaque,      true),
                make_bucket("Cutout",             assets::AlphaClass::Cutout,      false),
                make_bucket("Cutout_Tinted",      assets::AlphaClass::Cutout,      true),
                make_bucket("Translucent",        assets::AlphaClass::Translucent, false),
                make_bucket("Translucent_Tinted", assets::AlphaClass::Translucent, true),
            };
            for (const auto& batch : sep.batches) {
                if (batch.vertices.empty() || batch.indices.empty()) continue;
                const bool is_tinted = batch_has_vertex_tint(batch);
                const std::size_t slot = static_cast<std::size_t>(batch.bucket) * 2 + (is_tinted ? 1U : 0U);
                auto& dst = obj_buckets[slot];
                const auto base_v = static_cast<std::uint32_t>(dst.positions.size() / 3);
                const AtlasTile tile = (batch.texture_index < atlas.tiles_by_tex_index.size())
                    ? atlas.tiles_by_tex_index[batch.texture_index]
                    : AtlasTile{};
                for (const auto& v : batch.vertices) {
                    const auto tp = transform_vec(v.pos[0] * sc, v.pos[1] * sc, v.pos[2] * sc);
                    const auto tn = transform_vec(v.normal[0], v.normal[1], v.normal[2]);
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
                    const float clamped_u = std::clamp(v.uv[0], 0.0f, 1.0f);
                    const float clamped_v = std::clamp(v.uv[1], 0.0f, 1.0f);
                    dst.uvs.push_back((static_cast<float>(tile.atlas_x) + clamped_u * static_cast<float>(tile.width)) * inv_aw);
                    dst.uvs.push_back((static_cast<float>(tile.atlas_y) + clamped_v * static_cast<float>(tile.height)) * inv_ah);
                    if (is_tinted) {
                        dst.colors.push_back(srgb_u8_to_linear_u16(v.color[0]));
                        dst.colors.push_back(srgb_u8_to_linear_u16(v.color[1]));
                        dst.colors.push_back(srgb_u8_to_linear_u16(v.color[2]));
                        dst.colors.push_back(static_cast<std::uint16_t>(static_cast<std::uint32_t>(v.color[3]) * 257U));
                    }
                }
                for (std::uint32_t idx : batch.indices) {
                    dst.indices.push_back(base_v + idx);
                }
            }

            nlohmann::json primitives = nlohmann::json::array();
            for (const auto& b : obj_buckets) {
                if (b.indices.empty()) continue;
                const std::size_t vcount = b.positions.size() / 3;
                const std::size_t icount = b.indices.size();
                const auto pos_bv = append_bin_view(bin, buffer_views, b.positions.data(), b.positions.size() * sizeof(float), 34962);
                const auto nrm_bv = append_bin_view(bin, buffer_views, b.normals.data(), b.normals.size() * sizeof(float), 34962);
                const auto uv_bv  = append_bin_view(bin, buffer_views, b.uvs.data(), b.uvs.size() * sizeof(float), 34962);
                const std::size_t pos_acc = accessors.size();
                accessors.push_back({
                    {"bufferView", pos_bv}, {"componentType", 5126}, {"count", vcount}, {"type", "VEC3"},
                    {"min", {b.pos_min[0], b.pos_min[1], b.pos_min[2]}},
                    {"max", {b.pos_max[0], b.pos_max[1], b.pos_max[2]}}
                });
                const std::size_t nrm_acc = accessors.size();
                accessors.push_back({{"bufferView", nrm_bv}, {"componentType", 5126}, {"count", vcount}, {"type", "VEC3"}});
                const std::size_t uv_acc = accessors.size();
                accessors.push_back({{"bufferView", uv_bv}, {"componentType", 5126}, {"count", vcount}, {"type", "VEC2"}});
                nlohmann::json attrs = {{"POSITION", pos_acc}, {"NORMAL", nrm_acc}, {"TEXCOORD_0", uv_acc}};
                if (b.tinted && !b.colors.empty()) {
                    const auto col_bv = append_bin_view(bin, buffer_views, b.colors.data(), b.colors.size() * sizeof(std::uint16_t), 34962);
                    const std::size_t col_acc = accessors.size();
                    accessors.push_back({{"bufferView", col_bv}, {"componentType", 5123}, {"count", vcount}, {"type", "VEC4"}, {"normalized", true}});
                    attrs["COLOR_0"] = col_acc;
                }
                const auto idx_bv = append_bin_view(bin, buffer_views, b.indices.data(), b.indices.size() * sizeof(std::uint32_t), 34963);
                const std::size_t idx_acc = accessors.size();
                accessors.push_back({{"bufferView", idx_bv}, {"componentType", 5125}, {"count", icount}, {"type", "SCALAR"}});
                primitives.push_back({
                    {"attributes", std::move(attrs)},
                    {"indices", idx_acc},
                    {"material", get_or_create_material(b.alpha, b.tinted && !b.colors.empty())}
                });
                stats.vertices_written += vcount;
                stats.triangles_written += icount / 3;
            }
            if (primitives.empty()) continue;

            const std::size_t mesh_idx = meshes.size();
            meshes.push_back({{"name", sep.name}, {"primitives", std::move(primitives)}});
            const auto piv = transform_vec(sep.pivot_local[0] * sc, sep.pivot_local[1] * sc, sep.pivot_local[2] * sc);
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
                {"notice", "Exported by MMEP. Game and third-party mod assets remain subject to their respective licenses."}
            }}
        }},
        {"scene", 0},
        {"scenes", nlohmann::json::array({{{"name", "MMEP_Scene"}, {"nodes", {0}}}})},
        {"nodes", std::move(nodes)},
        {"samplers", nlohmann::json::array({{
            {"magFilter", 9728}, // GL_NEAREST -> Closest in Blender!
            {"minFilter", 9728},
            {"wrapS", 33071},
            {"wrapT", 33071}
        }})},
        {"images", std::move(images)},
        {"textures", nlohmann::json::array({{{"sampler", 0}, {"source", 0}}})}
    };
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

    const std::string json_str = gltf.dump();
    std::vector<std::uint8_t> json_bytes(json_str.begin(), json_str.end());
    pad_buffer_4(json_bytes, 0x20U);

    const std::uint64_t bin_chunk_size = bin.empty() ? 0ULL : (8ULL + bin.size());
    const std::uint64_t total_size = 12ULL + 8ULL + json_bytes.size() + bin_chunk_size;
    if (total_size >= 0xFFFFFFFFULL) {
        return io::make_error("GLB output exceeds 4 GiB binary glTF limit; export a smaller selection");
    }

    // Stream GLB header + JSON chunk + optional BIN chunk to a sibling temp file, then atomically rename.
    std::vector<std::uint8_t> hdr;
    hdr.reserve(20);
    write_le32(hdr, 0x46546C67U);
    write_le32(hdr, 2U);
    write_le32(hdr, static_cast<std::uint32_t>(total_size));
    write_le32(hdr, static_cast<std::uint32_t>(json_bytes.size()));
    write_le32(hdr, 0x4E4F534AU);

    std::filesystem::path tmp_path = glb_path;
    tmp_path += "." + std::to_string(g_glb_tmp_seq.fetch_add(1, std::memory_order_relaxed)) + ".mmep.tmp";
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
    ec.clear();
    std::filesystem::rename(tmp_path, glb_path, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(tmp_path, rm_ec);
        return io::make_error("Failed finalizing GLB file: " + ec.message());
    }
    io::add_session_bytes_written(total_size);

    stats.glb_bytes = static_cast<std::size_t>(total_size);
    return stats;
}

} // namespace mmep::exporter
