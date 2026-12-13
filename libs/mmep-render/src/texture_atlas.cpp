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

void blit_tile_with_gutter(
    std::vector<std::uint8_t>& atlas_rgba,
    int atlas_w,
    int atlas_h,
    const TileSource& src,
    const TilePlacement& dst,
    int gutter_px) {
    auto sample_src = [&](int sx, int sy) -> const std::uint8_t* {
        const int cx = std::clamp(sx, 0, src.width - 1);
        const int cy = std::clamp(sy, 0, src.height - 1);
        return src.rgba + (static_cast<std::size_t>(cy) * static_cast<std::size_t>(src.width) +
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
    std::vector<std::shared_ptr<const assets::DecodedTexture>> loaded_refs;
    loaded_refs.reserve(texture_ids.size());

    std::vector<TileSource> tiles;
    tiles.reserve(std::max<std::size_t>(1, texture_ids.size()));

    if (texture_ids.empty()) {
        // Всегда держим валидную 16x16 текстуру даже для пустой сцены
        tiles.push_back(TileSource{0, 16, 16, fallback_checker.data()});
    } else {
        for (std::size_t i = 0; i < texture_ids.size(); ++i) {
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
    std::size_t& out_total_triangles) {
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
        scene.total_triangles);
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
            chunk_out.total_triangles);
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
        chunk_out.total_triangles);
    return chunk_out;
}

} // namespace mmep::render
