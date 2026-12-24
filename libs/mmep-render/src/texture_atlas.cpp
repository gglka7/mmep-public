// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/render/texture_atlas.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <string>

namespace mmep::render {

namespace {

struct TileSource {
    std::size_t original_index = 0;
    int width = 16;
    int height = 16;
    const std::uint8_t* rgba = nullptr;
};

struct TilePlacement {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

int next_pow2(int v) noexcept {
    int p = 1;
    while (p < v && p < 16384) {
        p <<= 1;
    }
    return p;
}

std::vector<std::uint8_t> make_fallback_checkerboard_16x16() {
    std::vector<std::uint8_t> pixels(16ULL * 16ULL * 4ULL, 255);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const bool magenta = (((x / 4) + (y / 4)) & 1) == 0;
            const std::size_t idx = (static_cast<std::size_t>(y) * 16ULL + static_cast<std::size_t>(x)) * 4ULL;
            pixels[idx + 0] = magenta ? 230 : 28;
            pixels[idx + 1] = magenta ? 48 : 28;
            pixels[idx + 2] = magenta ? 210 : 34;
            pixels[idx + 3] = 255;
        }
    }
    return pixels;
}

// Нейтральный светлый воксельный тайл с деликатной 1px-фаской и лёгким пиксельным зерном
// для чистого цветного 3D-предпросмотра, когда client.jar не подключён.
std::vector<std::uint8_t> make_solid_fallback_tile_16x16() {
    std::vector<std::uint8_t> pixels(16ULL * 16ULL * 4ULL, 255);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const bool border = (x == 0 || y == 0 || x == 15 || y == 15);
            const unsigned noise = (static_cast<unsigned>(x * 37 + y * 91 + (x ^ y) * 17) & 7U);
            const std::uint8_t shade = border
                ? static_cast<std::uint8_t>(228U + (noise / 2U))
                : static_cast<std::uint8_t>(244U + noise);
            const std::size_t idx = (static_cast<std::size_t>(y) * 16ULL + static_cast<std::size_t>(x)) * 4ULL;
            pixels[idx + 0] = shade;
            pixels[idx + 1] = shade;
            pixels[idx + 2] = shade;
            pixels[idx + 3] = 255;
        }
    }
    return pixels;
}

// Процедурная иконка барьера 16x16 (красный перечёркнутый круг с альфа-вырезом Cutout, как в Minecraft),
// используется автоматически, если client.jar не подключён.
std::vector<std::uint8_t> make_barrier_fallback_tile_16x16() {
    std::vector<std::uint8_t> pixels(16ULL * 16ULL * 4ULL, 0);
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const float dx = static_cast<float>(x) - 7.5f;
            const float dy = static_cast<float>(y) - 7.5f;
            const float dist = std::sqrt(dx * dx + dy * dy);
            const bool in_ring = (dist >= 4.7f && dist <= 7.1f);
            const bool in_slash = (dist <= 6.2f && std::fabs(dx - dy) <= 1.55f);
            if (!in_ring && !in_slash) {
                continue;
            }
            const bool highlight = (dist >= 5.4f && dist <= 6.3f) || (in_slash && std::fabs(dx - dy) <= 0.75f);
            const std::size_t idx = (static_cast<std::size_t>(y) * 16ULL + static_cast<std::size_t>(x)) * 4ULL;
            pixels[idx + 0] = highlight ? 236 : 196;
            pixels[idx + 1] = highlight ? 44 : 26;
            pixels[idx + 2] = highlight ? 38 : 24;
            pixels[idx + 3] = 255;
        }
    }
    return pixels;
}

bool try_pack_shelves(
    const std::vector<TileSource>& sorted_tiles,
    int atlas_w,
    int max_h,
    int gutter_px,
    std::vector<TilePlacement>& out_placements,
    int& out_used_h) {
    out_placements.assign(sorted_tiles.size(), TilePlacement{});
    int cur_x = 0;
    int cur_y = 0;
    int row_h = 0;

    for (std::size_t i = 0; i < sorted_tiles.size(); ++i) {
        const auto& tile = sorted_tiles[i];
        const int cell_w = tile.width + gutter_px * 2;
        const int cell_h = tile.height + gutter_px * 2;
        if (cell_w > atlas_w) {
            return false;
        }
        if (cur_x + cell_w > atlas_w) {
            cur_x = 0;
            cur_y += row_h;
            row_h = 0;
        }
        if (cur_y + cell_h > max_h) {
            return false;
        }

        out_placements[i] = TilePlacement{
            cur_x + gutter_px,
            cur_y + gutter_px,
            tile.width,
            tile.height,
        };
        cur_x += cell_w;
        row_h = std::max(row_h, cell_h);
    }

    out_used_h = cur_y + row_h;
    return out_used_h <= max_h;
}

// Заполняет RGB у полностью прозрачных пикселей (alpha==0) средним цветом соседних непрозрачных,
// сохраняя alpha==0. Полностью устраняет чёрные ореолы/черноту листвы и травы на дальних мипах!
bool dilate_transparent_rgb_if_needed(
    const std::uint8_t* src_rgba,
    int w,
    int h,
    int passes,
    std::vector<std::uint8_t>& out_buf) {
    if (src_rgba == nullptr || w <= 0 || h <= 0) {
        return false;
    }
    const std::size_t n_px = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    bool has_zero_alpha = false;
    bool has_non_zero = false;
    for (std::size_t i = 0; i < n_px; ++i) {
        if (src_rgba[i * 4ULL + 3ULL] == 0) has_zero_alpha = true;
        else has_non_zero = true;
        if (has_zero_alpha && has_non_zero) break;
    }
    if (!has_zero_alpha || !has_non_zero) {
        return false;
    }

    out_buf.assign(src_rgba, src_rgba + n_px * 4ULL);
    std::vector<std::uint8_t> valid(n_px, 0);
    for (std::size_t i = 0; i < n_px; ++i) {
        if (out_buf[i * 4ULL + 3ULL] > 0) {
            valid[i] = 1;
        }
    }

    std::vector<std::uint8_t> next_buf = out_buf;
    std::vector<std::uint8_t> next_valid = valid;
    for (int pass = 0; pass < passes; ++pass) {
        bool any_filled = false;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
                if (valid[idx]) continue;
                std::uint32_t sr = 0, sg = 0, sb = 0, cnt = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    const int ny = y + dy;
                    if (ny < 0 || ny >= h) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        const int nx = x + dx;
                        if (nx < 0 || nx >= w) continue;
                        const std::size_t nidx = static_cast<std::size_t>(ny) * static_cast<std::size_t>(w) + static_cast<std::size_t>(nx);
                        if (valid[nidx]) {
                            sr += out_buf[nidx * 4ULL + 0ULL];
                            sg += out_buf[nidx * 4ULL + 1ULL];
                            sb += out_buf[nidx * 4ULL + 2ULL];
                            ++cnt;
                        }
                    }
                }
                if (cnt > 0) {
                    next_buf[idx * 4ULL + 0ULL] = static_cast<std::uint8_t>((sr + cnt / 2U) / cnt);
                    next_buf[idx * 4ULL + 1ULL] = static_cast<std::uint8_t>((sg + cnt / 2U) / cnt);
                    next_buf[idx * 4ULL + 2ULL] = static_cast<std::uint8_t>((sb + cnt / 2U) / cnt);
                    next_valid[idx] = 1;
                    any_filled = true;
                }
            }
        }
        out_buf.swap(next_buf);
        valid.swap(next_valid);
        if (!any_filled) break;
        next_buf = out_buf;
        next_valid = valid;
    }
    return true;
}

void blit_tile_with_gutter(
    std::vector<std::uint8_t>& atlas_rgba,
    int atlas_w,
    int atlas_h,
    const TileSource& src,
    const TilePlacement& dst,
    int gutter_px) {
    std::vector<std::uint8_t> dilated;
    const std::uint8_t* effective_rgba =
        dilate_transparent_rgb_if_needed(src.rgba, src.width, src.height, 3, dilated)
            ? dilated.data()
            : src.rgba;
    auto sample_src = [&](int sx, int sy) -> const std::uint8_t* {
        const int cx = std::clamp(sx, 0, src.width - 1);
        const int cy = std::clamp(sy, 0, src.height - 1);
        return effective_rgba + (static_cast<std::size_t>(cy) * static_cast<std::size_t>(src.width) +
                                 static_cast<std::size_t>(cx)) * 4ULL;
    };

    for (int ly = -gutter_px; ly < src.height + gutter_px; ++ly) {
        const int ay = dst.y + ly;
        if (ay < 0 || ay >= atlas_h) {
            continue;
        }
        for (int lx = -gutter_px; lx < src.width + gutter_px; ++lx) {
            const int ax = dst.x + lx;
            if (ax < 0 || ax >= atlas_w) {
                continue;
            }
            const std::uint8_t* px = sample_src(lx, ly);
            std::uint8_t* out = atlas_rgba.data() +
                                (static_cast<std::size_t>(ay) * static_cast<std::size_t>(atlas_w) +
                                 static_cast<std::size_t>(ax)) * 4ULL;
            std::memcpy(out, px, 4);
        }
    }
}

float wrap_uv_unit(float coord) noexcept {
    if (coord >= 0.0f && coord <= 1.0f) {
        return coord;
    }
    const float wrapped = coord - std::floor(coord);
    return std::clamp(wrapped, 0.0f, 1.0f);
}

io::Result<PackedTextureAtlas> build_texture_atlas_for_ids(
    const std::vector<std::string>& texture_ids,
    assets::TextureRegistry& textures,
    int gutter_px) {
    const int safe_gutter = std::clamp(gutter_px, 0, 4);
    const std::vector<std::uint8_t> fallback_checker = make_fallback_checkerboard_16x16();
    const std::vector<std::uint8_t> solid_fallback = make_solid_fallback_tile_16x16();
    const std::vector<std::uint8_t> barrier_fallback = make_barrier_fallback_tile_16x16();
    std::vector<std::shared_ptr<const assets::DecodedTexture>> loaded_refs;
    loaded_refs.reserve(texture_ids.size());

    std::vector<TileSource> tiles;
    tiles.reserve(std::max<std::size_t>(1, texture_ids.size()));

    if (texture_ids.empty()) {
        // Всегда держим валидную 16x16 текстуру даже для пустой сцены
        tiles.push_back(TileSource{0, 16, 16, fallback_checker.data()});
    } else {
        for (std::size_t i = 0; i < texture_ids.size(); ++i) {
            if (texture_ids[i] == "mmep:solid_fallback") {
                tiles.push_back(TileSource{i, 16, 16, solid_fallback.data()});
                continue;
            }
            if (texture_ids[i] == "mmep:barrier_fallback") {
                tiles.push_back(TileSource{i, 16, 16, barrier_fallback.data()});
                continue;
            }
            auto tex_res = textures.load_texture(texture_ids[i]);
            if (tex_res && tex_res.value() != nullptr &&
                tex_res.value()->frame_width > 0 &&
                tex_res.value()->frame_height > 0 &&
                tex_res.value()->rgba_first_frame.size() >=
                    static_cast<std::size_t>(tex_res.value()->frame_width) *
                        static_cast<std::size_t>(tex_res.value()->frame_height) * 4ULL) {
                auto ptr = tex_res.value();
                tiles.push_back(TileSource{
                    i,
                    ptr->frame_width,
                    ptr->frame_height,
                    ptr->rgba_first_frame.data(),
                });
                loaded_refs.push_back(std::move(ptr));
            } else {
                tiles.push_back(TileSource{i, 16, 16, fallback_checker.data()});
            }
        }
    }

    // Сортируем по убыванию высоты для плотной полочной упаковки
    std::sort(tiles.begin(), tiles.end(), [](const TileSource& a, const TileSource& b) {
        if (a.height != b.height) {
            return a.height > b.height;
        }
        return a.width > b.width;
    });

    constexpr int kMaxAtlasDim = 8192;
    int best_w = 0;
    int best_h = 0;
    std::size_t best_area = ~std::size_t(0);
    std::vector<TilePlacement> best_placements;

    for (int cand_w = 64; cand_w <= kMaxAtlasDim; cand_w <<= 1) {
        std::vector<TilePlacement> placements;
        int used_h = 0;
        if (!try_pack_shelves(tiles, cand_w, kMaxAtlasDim, safe_gutter, placements, used_h)) {
            continue;
        }
        const int pow_h = std::max(16, next_pow2(used_h));
        if (pow_h > kMaxAtlasDim) {
            continue;
        }
        const std::size_t area = static_cast<std::size_t>(cand_w) * static_cast<std::size_t>(pow_h);
        if (area < best_area) {
            best_area = area;
            best_w = cand_w;
            best_h = pow_h;
            best_placements = std::move(placements);
        }
    }

    if (best_w == 0 || best_h == 0) {
        return io::make_error("Texture atlas exceeded 8192x8192 limit while packing GPU viewport textures");
    }

    PackedTextureAtlas atlas{};
    atlas.width = best_w;
    atlas.height = best_h;
    atlas.texture_count = texture_ids.size();
    atlas.rgba.assign(
        static_cast<std::size_t>(best_w) * static_cast<std::size_t>(best_h) * 4ULL,
        0);
    atlas.rects.resize(std::max<std::size_t>(1, texture_ids.size()));

    const float inv_w = 1.0f / static_cast<float>(best_w);
    const float inv_h = 1.0f / static_cast<float>(best_h);

    for (std::size_t i = 0; i < tiles.size(); ++i) {
        const auto& src = tiles[i];
        const auto& dst = best_placements[i];
        blit_tile_with_gutter(atlas.rgba, best_w, best_h, src, dst, safe_gutter);

        const AtlasUvRect uv_rect{
            static_cast<float>(dst.x) * inv_w,
            static_cast<float>(dst.y) * inv_h,
            static_cast<float>(dst.width) * inv_w,
            static_cast<float>(dst.height) * inv_h,
        };
        atlas.rects[src.original_index] = uv_rect;
        if (src.original_index < texture_ids.size()) {
            atlas.uv_by_id.emplace(texture_ids[src.original_index], uv_rect);
        }
    }

    return atlas;
}

void remap_batches_into_buckets(
    const mesher::MeshResult& mesh,
    const std::vector<AtlasUvRect>& local_rects,
    GpuBucketMesh& out_opaque,
    GpuBucketMesh& out_cutout,
    GpuBucketMesh& out_translucent,
    std::size_t& out_total_triangles,
    bool& out_has_bounds,
    world::BlockPos& out_bounds_min,
    world::BlockPos& out_bounds_max) {
    std::size_t v_counts[3] = {0, 0, 0};
    std::size_t i_counts[3] = {0, 0, 0};
    for (const auto& batch : mesh.batches) {
        const std::size_t b = static_cast<std::size_t>(batch.bucket);
        if (b < 3) {
            v_counts[b] += batch.vertices.size();
            i_counts[b] += batch.indices.size();
        }
    }
    out_opaque.vertices.reserve(v_counts[0]);
    out_opaque.indices.reserve(i_counts[0]);
    out_cutout.vertices.reserve(v_counts[1]);
    out_cutout.indices.reserve(i_counts[1]);
    out_translucent.vertices.reserve(v_counts[2]);
    out_translucent.indices.reserve(i_counts[2]);

    bool any_vertex = false;
    float min_x = 0.0f;
    float min_y = 0.0f;
    float min_z = 0.0f;
    float max_x = 0.0f;
    float max_y = 0.0f;
    float max_z = 0.0f;

    const AtlasUvRect fallback_rect{};
    for (const auto& batch : mesh.batches) {
        if (batch.vertices.empty() || batch.indices.empty()) {
            continue;
        }

        GpuBucketMesh* target = &out_opaque;
        if (batch.bucket == assets::AlphaClass::Cutout) {
            target = &out_cutout;
        } else if (batch.bucket == assets::AlphaClass::Translucent) {
            target = &out_translucent;
        }

        const AtlasUvRect& rect =
            (batch.texture_index < local_rects.size())
                ? local_rects[batch.texture_index]
                : (local_rects.empty() ? fallback_rect : local_rects[0]);
        const std::uint32_t base_vertex = static_cast<std::uint32_t>(target->vertices.size());

        for (const auto& v : batch.vertices) {
            if (!any_vertex) {
                min_x = max_x = v.pos[0];
                min_y = max_y = v.pos[1];
                min_z = max_z = v.pos[2];
                any_vertex = true;
            } else {
                min_x = std::min(min_x, v.pos[0]);
                min_y = std::min(min_y, v.pos[1]);
                min_z = std::min(min_z, v.pos[2]);
                max_x = std::max(max_x, v.pos[0]);
                max_y = std::max(max_y, v.pos[1]);
                max_z = std::max(max_z, v.pos[2]);
            }
            GpuVoxelVertex gv{};
            gv.pos[0] = v.pos[0];
            gv.pos[1] = v.pos[1];
            gv.pos[2] = v.pos[2];
            gv.normal[0] = v.normal[0];
            gv.normal[1] = v.normal[1];
            gv.normal[2] = v.normal[2];
            gv.uv[0] = rect.u0 + wrap_uv_unit(v.uv[0]) * rect.du;
            gv.uv[1] = rect.v0 + wrap_uv_unit(v.uv[1]) * rect.dv;
            gv.color[0] = v.color[0];
            gv.color[1] = v.color[1];
            gv.color[2] = v.color[2];
            gv.color[3] = v.color[3];
            target->vertices.push_back(gv);
        }

        for (const std::uint32_t idx : batch.indices) {
            target->indices.push_back(base_vertex + idx);
        }
    }

    out_total_triangles =
        (out_opaque.indices.size() +
         out_cutout.indices.size() +
         out_translucent.indices.size()) / 3;

    if (any_vertex && out_total_triangles > 0) {
        const int lx0 = static_cast<int>(std::floor(min_x + 1e-4f));
        const int ly0 = static_cast<int>(std::floor(min_y + 1e-4f));
        const int lz0 = static_cast<int>(std::floor(min_z + 1e-4f));
        const int lx1 = std::max(lx0, static_cast<int>(std::ceil(max_x - 1e-4f)) - 1);
        const int ly1 = std::max(ly0, static_cast<int>(std::ceil(max_y - 1e-4f)) - 1);
        const int lz1 = std::max(lz0, static_cast<int>(std::ceil(max_z - 1e-4f)) - 1);
        out_has_bounds = true;
        out_bounds_min = world::BlockPos{
            mesh.origin.x + lx0,
            mesh.origin.y + ly0,
            mesh.origin.z + lz0,
        };
        out_bounds_max = world::BlockPos{
            mesh.origin.x + lx1,
            mesh.origin.y + ly1,
            mesh.origin.z + lz1,
        };
    } else {
        out_has_bounds = false;
        out_bounds_min = mesh.origin;
        out_bounds_max = mesh.origin;
    }
}

} // namespace

io::Result<PackedVoxelScene> pack_mesh_for_gpu(
    const mesher::MeshResult& mesh,
    assets::TextureRegistry& textures,
    int gutter_px) {
    auto atlas_res = build_texture_atlas_for_ids(mesh.texture_ids, textures, gutter_px);
    if (!atlas_res) {
        return atlas_res.error();
    }

    PackedVoxelScene scene{};
    scene.origin = mesh.origin;
    scene.atlas = std::move(atlas_res.value());
    remap_batches_into_buckets(
        mesh,
        scene.atlas.rects,
        scene.opaque,
        scene.cutout,
        scene.translucent,
        scene.total_triangles,
        scene.has_bounds,
        scene.bounds_min,
        scene.bounds_max);
    return scene;
}

io::Result<PackedChunkedScene> pack_chunk_meshes_for_gpu(
    world::BlockPos bounds_min,
    world::BlockPos bounds_max,
    const std::vector<std::pair<world::ChunkPos, mesher::MeshResult>>& chunk_meshes,
    assets::TextureRegistry& textures,
    int gutter_px) {
    // 1. Собираем уникальный список всех texture_id по всем чанкам
    std::vector<std::string> unique_ids;
    std::unordered_map<std::string, std::size_t> seen;
    for (const auto& [cpos, mesh] : chunk_meshes) {
        (void)cpos;
        for (const auto& tid : mesh.texture_ids) {
            if (seen.emplace(tid, unique_ids.size()).second) {
                unique_ids.push_back(tid);
            }
        }
    }

    auto atlas_res = build_texture_atlas_for_ids(unique_ids, textures, gutter_px);
    if (!atlas_res) {
        return atlas_res.error();
    }

    PackedChunkedScene scene{};
    scene.bounds_min = bounds_min;
    scene.bounds_max = bounds_max;
    scene.atlas = std::move(atlas_res.value());
    scene.chunks.reserve(chunk_meshes.size());

    for (const auto& [cpos, mesh] : chunk_meshes) {
        PackedChunkMesh chunk_out{};
        chunk_out.chunk_pos = cpos;
        chunk_out.origin = mesh.origin;

        std::vector<AtlasUvRect> local_rects;
        local_rects.reserve(mesh.texture_ids.size());
        for (const auto& tid : mesh.texture_ids) {
            if (auto it = scene.atlas.uv_by_id.find(tid); it != scene.atlas.uv_by_id.end()) {
                local_rects.push_back(it->second);
            } else {
                local_rects.push_back(scene.atlas.rects.empty() ? AtlasUvRect{} : scene.atlas.rects[0]);
            }
        }

        remap_batches_into_buckets(
            mesh,
            local_rects,
            chunk_out.opaque,
            chunk_out.cutout,
            chunk_out.translucent,
            chunk_out.total_triangles,
            chunk_out.has_bounds,
            chunk_out.bounds_min,
            chunk_out.bounds_max);
        scene.total_triangles += chunk_out.total_triangles;
        scene.chunks.push_back(std::move(chunk_out));
    }

    return scene;
}

std::optional<PackedChunkMesh> remap_chunk_mesh_with_atlas(
    world::ChunkPos chunk_pos,
    const mesher::MeshResult& mesh,
    const std::unordered_map<std::string, AtlasUvRect>& uv_by_id) {
    std::vector<AtlasUvRect> local_rects;
    local_rects.reserve(mesh.texture_ids.size());
    for (const auto& tid : mesh.texture_ids) {
        auto it = uv_by_id.find(tid);
        if (it == uv_by_id.end()) {
            return std::nullopt; // Новая текстура — требуется пересборка атласа
        }
        local_rects.push_back(it->second);
    }

    PackedChunkMesh chunk_out{};
    chunk_out.chunk_pos = chunk_pos;
    chunk_out.origin = mesh.origin;
    remap_batches_into_buckets(
        mesh,
        local_rects,
        chunk_out.opaque,
        chunk_out.cutout,
        chunk_out.translucent,
        chunk_out.total_triangles,
        chunk_out.has_bounds,
        chunk_out.bounds_min,
        chunk_out.bounds_max);
    return chunk_out;
}

DynamicTextureAtlas::DynamicTextureAtlas(int width, int height, int gutter_px)
    : width_(std::clamp(width, 256, 8192)),
      height_(std::clamp(height, 256, 8192)),
      gutter_px_(std::clamp(gutter_px, 0, 4)),
      fallback_checker_(make_fallback_checkerboard_16x16()),
      solid_fallback_tile_(make_solid_fallback_tile_16x16()),
      barrier_fallback_tile_(make_barrier_fallback_tile_16x16()) {
    reset();
}

void DynamicTextureAtlas::reset() {
    shelves_.clear();
    uv_by_id_.clear();
    next_shelf_y_ = 0;
    dirty_y_min_ = height_;
    dirty_y_max_ = 0;
    rgba_.assign(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4ULL, 0);

    // Слот 0 — fallback checkerboard 16x16; слот 1 — чистый светлый тайл; слот 2 — процедурный барьер
    fallback_uv_ = allocate_and_blit(16, 16, fallback_checker_.data());
    solid_fallback_uv_ = allocate_and_blit(16, 16, solid_fallback_tile_.data());
    barrier_fallback_uv_ = allocate_and_blit(16, 16, barrier_fallback_tile_.data());
    // Изолируем полку 0 с ярким красным barrier_fallback, чтобы мипмапы/анизотропия
    // соседних блоков (bedrock, end_stone и т.д.) никогда не подтягивали красный градиент.
    if (!shelves_.empty()) {
        shelves_[0].cursor_x = width_;
    }
    next_shelf_y_ = std::max(next_shelf_y_, 32);
}

void DynamicTextureAtlas::mark_dirty_rows(int y0, int y1) noexcept {
    const int c0 = std::clamp(y0, 0, height_);
    const int c1 = std::clamp(y1, 0, height_);
    if (c1 <= c0) {
        return;
    }
    if (dirty_y_max_ <= dirty_y_min_) {
        dirty_y_min_ = c0;
        dirty_y_max_ = c1;
    } else {
        dirty_y_min_ = std::min(dirty_y_min_, c0);
        dirty_y_max_ = std::max(dirty_y_max_, c1);
    }
}

AtlasUvRect DynamicTextureAtlas::allocate_and_blit(
    int tile_w,
    int tile_h,
    const std::uint8_t* tile_rgba) {
    // Выравнивание ячеек по 8 px при gutter >= 4 гарантирует 0% просачивания между тайлами на 4 мип-уровнях (0..3)!
    const int align_mask = (gutter_px_ >= 4) ? 7 : 0;
    const int cell_w = (tile_w + gutter_px_ * 2 + align_mask) & ~align_mask;
    const int cell_h = (tile_h + gutter_px_ * 2 + align_mask) & ~align_mask;
    if (cell_w > width_ || cell_h > height_) {
        return fallback_uv_;
    }

    Shelf* chosen = nullptr;
    // Сначала ищем полку с точным совпадением высоты (максимальная плотность для 16x16 / 32x32 / 64x64)
    for (auto& s : shelves_) {
        if (s.height == cell_h && s.cursor_x + cell_w <= width_) {
            chosen = &s;
            break;
        }
    }
    // Если нет точной — открываем новую полку
    if (chosen == nullptr && next_shelf_y_ + cell_h <= height_) {
        shelves_.push_back(Shelf{next_shelf_y_, cell_h, 0});
        next_shelf_y_ += cell_h;
        chosen = &shelves_.back();
    }
    // Если вертикальное место закончилось — пробуем вписать в любую более высокую полку
    if (chosen == nullptr) {
        for (auto& s : shelves_) {
            if (s.height >= cell_h && s.cursor_x + cell_w <= width_) {
                chosen = &s;
                break;
            }
        }
    }
    if (chosen == nullptr) {
        return fallback_uv_;
    }

    std::vector<std::uint8_t> dilated_tile;
    const std::uint8_t* effective_rgba =
        dilate_transparent_rgb_if_needed(tile_rgba, tile_w, tile_h, 3, dilated_tile)
            ? dilated_tile.data()
            : tile_rgba;
    const TileSource src{0, tile_w, tile_h, effective_rgba};
    const TilePlacement dst{
        chosen->cursor_x + gutter_px_,
        chosen->y + gutter_px_,
        tile_w,
        tile_h,
    };
    const int pad_x = std::max(gutter_px_, cell_w - tile_w - gutter_px_);
    const int pad_y = std::max(gutter_px_, cell_h - tile_h - gutter_px_);
    // Заливаем всю выровненную ячейку клемпом краёв тайла (чистый bleed-free мипмап)
    auto sample_src = [&](int sx, int sy) -> const std::uint8_t* {
        const int cx = std::clamp(sx, 0, src.width - 1);
        const int cy = std::clamp(sy, 0, src.height - 1);
        return src.rgba + (static_cast<std::size_t>(cy) * static_cast<std::size_t>(src.width) +
                           static_cast<std::size_t>(cx)) * 4ULL;
    };
    for (int ly = -gutter_px_; ly < src.height + pad_y; ++ly) {
        const int ay = dst.y + ly;
        if (ay < 0 || ay >= height_) continue;
        for (int lx = -gutter_px_; lx < src.width + pad_x; ++lx) {
            const int ax = dst.x + lx;
            if (ax < 0 || ax >= width_) continue;
            const std::uint8_t* px = sample_src(lx, ly);
            std::uint8_t* out = rgba_.data() +
                                (static_cast<std::size_t>(ay) * static_cast<std::size_t>(width_) +
                                 static_cast<std::size_t>(ax)) * 4ULL;
            std::memcpy(out, px, 4);
        }
    }
    mark_dirty_rows(chosen->y, chosen->y + cell_h);
    chosen->cursor_x += cell_w;

    const float inv_w = 1.0f / static_cast<float>(width_);
    const float inv_h = 1.0f / static_cast<float>(height_);
    return AtlasUvRect{
        static_cast<float>(dst.x) * inv_w,
        static_cast<float>(dst.y) * inv_h,
        static_cast<float>(dst.width) * inv_w,
        static_cast<float>(dst.height) * inv_h,
    };
}

AtlasUvRect DynamicTextureAtlas::ensure_texture(
    const std::string& texture_id,
    assets::TextureRegistry& textures) {
    if (auto it = uv_by_id_.find(texture_id); it != uv_by_id_.end()) {
        return it->second;
    }

    if (texture_id == "mmep:solid_fallback") {
        uv_by_id_.emplace(texture_id, solid_fallback_uv_);
        return solid_fallback_uv_;
    }
    if (texture_id == "mmep:barrier_fallback") {
        uv_by_id_.emplace(texture_id, barrier_fallback_uv_);
        return barrier_fallback_uv_;
    }

    AtlasUvRect rect = fallback_uv_;
    auto tex_res = textures.load_texture(texture_id);
    if (tex_res && tex_res.value() != nullptr &&
        tex_res.value()->frame_width > 0 &&
        tex_res.value()->frame_height > 0 &&
        tex_res.value()->rgba_first_frame.size() >=
            static_cast<std::size_t>(tex_res.value()->frame_width) *
                static_cast<std::size_t>(tex_res.value()->frame_height) * 4ULL) {
        const auto& ptr = tex_res.value();
        rect = allocate_and_blit(ptr->frame_width, ptr->frame_height, ptr->rgba_first_frame.data());
    }
    uv_by_id_.emplace(texture_id, rect);
    return rect;
}

PackedChunkMesh DynamicTextureAtlas::pack_chunk_mesh(
    world::ChunkPos chunk_pos,
    const mesher::MeshResult& mesh,
    assets::TextureRegistry& textures) {
    std::vector<AtlasUvRect> local_rects;
    local_rects.reserve(mesh.texture_ids.size());
    for (const auto& tid : mesh.texture_ids) {
        local_rects.push_back(ensure_texture(tid, textures));
    }

    PackedChunkMesh out{};
    out.chunk_pos = chunk_pos;
    out.origin = mesh.origin;
    remap_batches_into_buckets(
        mesh,
        local_rects,
        out.opaque,
        out.cutout,
        out.translucent,
        out.total_triangles,
        out.has_bounds,
        out.bounds_min,
        out.bounds_max);
    return out;
}

DynamicTextureAtlas::DirtyRows DynamicTextureAtlas::take_dirty_rows() noexcept {
    if (dirty_y_max_ <= dirty_y_min_) {
        return DirtyRows{0, 0};
    }
    // Выравниваем грязную полосу по 8 строкам для корректного инкрементального обновления мипов 0..3
    const int aligned_y0 = dirty_y_min_ & ~7;
    const int aligned_y1 = std::min(height_, (dirty_y_max_ + 7) & ~7);
    DirtyRows res{aligned_y0, std::max(0, aligned_y1 - aligned_y0)};
    dirty_y_min_ = height_;
    dirty_y_max_ = 0;
    return res;
}

std::vector<std::uint8_t> downsample_atlas_mip_rgba(
    const std::uint8_t* src_rgba,
    int src_w,
    int src_h) {
    const int dst_w = std::max(1, src_w / 2);
    const int dst_h = std::max(1, src_h / 2);
    std::vector<std::uint8_t> dst(
        static_cast<std::size_t>(dst_w) * static_cast<std::size_t>(dst_h) * 4ULL, 0);
    if (src_rgba == nullptr || src_w <= 0 || src_h <= 0) {
        return dst;
    }

    for (int y = 0; y < dst_h; ++y) {
        const int sy0 = std::min(src_h - 1, y * 2);
        const int sy1 = std::min(src_h - 1, sy0 + 1);
        for (int x = 0; x < dst_w; ++x) {
            const int sx0 = std::min(src_w - 1, x * 2);
            const int sx1 = std::min(src_w - 1, sx0 + 1);

            const std::uint8_t* p[4] = {
                src_rgba + (static_cast<std::size_t>(sy0) * static_cast<std::size_t>(src_w) + static_cast<std::size_t>(sx0)) * 4ULL,
                src_rgba + (static_cast<std::size_t>(sy0) * static_cast<std::size_t>(src_w) + static_cast<std::size_t>(sx1)) * 4ULL,
                src_rgba + (static_cast<std::size_t>(sy1) * static_cast<std::size_t>(src_w) + static_cast<std::size_t>(sx0)) * 4ULL,
                src_rgba + (static_cast<std::size_t>(sy1) * static_cast<std::size_t>(src_w) + static_cast<std::size_t>(sx1)) * 4ULL,
            };

            std::uint32_t sum_a = 0;
            std::uint32_t w_sum = 0;
            std::uint32_t sum_r = 0;
            std::uint32_t sum_g = 0;
            std::uint32_t sum_b = 0;
            for (const auto* px : p) {
                const std::uint32_t a = px[3];
                sum_a += a;
                if (a > 0) {
                    sum_r += static_cast<std::uint32_t>(px[0]) * a;
                    sum_g += static_cast<std::uint32_t>(px[1]) * a;
                    sum_b += static_cast<std::uint32_t>(px[2]) * a;
                    w_sum += a;
                }
            }

            std::uint8_t* out = dst.data() +
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(dst_w) + static_cast<std::size_t>(x)) * 4ULL;
            if (w_sum > 0) {
                out[0] = static_cast<std::uint8_t>((sum_r + w_sum / 2U) / w_sum);
                out[1] = static_cast<std::uint8_t>((sum_g + w_sum / 2U) / w_sum);
                out[2] = static_cast<std::uint8_t>((sum_b + w_sum / 2U) / w_sum);
                // Лёгкое сохранение альфа-покрытия для листвы/растений Cutout на дальних мипах
                const std::uint32_t avg_a = (sum_a + 2U) / 4U;
                out[3] = (avg_a > 0 && avg_a < 255)
                    ? static_cast<std::uint8_t>(std::min<std::uint32_t>(255U, (avg_a * 290U) / 256U))
                    : static_cast<std::uint8_t>(avg_a);
            } else {
                // Сохраняем средний предзаполненный RGB даже при alpha==0, чтобы билинейная фильтрация
                // между мип-уровнями не подмешивала чистый чёрный (0,0,0) к листве и траве!
                std::uint32_t fr = 0, fg = 0, fb = 0;
                for (const auto* px : p) {
                    fr += px[0];
                    fg += px[1];
                    fb += px[2];
                }
                out[0] = static_cast<std::uint8_t>((fr + 2U) / 4U);
                out[1] = static_cast<std::uint8_t>((fg + 2U) / 4U);
                out[2] = static_cast<std::uint8_t>((fb + 2U) / 4U);
                out[3] = 0;
            }
        }
    }
    return dst;
}

} // namespace mmep::render
