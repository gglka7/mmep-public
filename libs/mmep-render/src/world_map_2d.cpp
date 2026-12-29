// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/render/world_map_2d.hpp"

#include "mmep/assets/block_visuals.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/region_file.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace mmep::render {
namespace {

using MapTintKind = assets::BlockTintKind;

struct BlockVisualInfo {
    bool is_air = false;
    bool is_water = false;
    bool is_lava = false;
    std::array<std::uint8_t, 3> base_rgb = {152, 152, 152};
    MapTintKind tint = MapTintKind::None;
};

assets::Direction rotate_dir_x_cw(assets::Direction d) noexcept {
    switch (d) {
        case assets::Direction::Up:    return assets::Direction::North;
        case assets::Direction::North: return assets::Direction::Down;
        case assets::Direction::Down:  return assets::Direction::South;
        case assets::Direction::South: return assets::Direction::Up;
        default: return d;
    }
}

assets::Direction rotate_dir_y_cw(assets::Direction d) noexcept {
    switch (d) {
        case assets::Direction::North: return assets::Direction::East;
        case assets::Direction::East:  return assets::Direction::South;
        case assets::Direction::South: return assets::Direction::West;
        case assets::Direction::West:  return assets::Direction::North;
        default: return d;
    }
}

assets::Direction rotate_dir_z_cw(assets::Direction dir) noexcept {
    switch (dir) {
        case assets::Direction::Up:   return assets::Direction::East;
        case assets::Direction::East: return assets::Direction::Down;
        case assets::Direction::Down: return assets::Direction::West;
        case assets::Direction::West: return assets::Direction::Up;
        default:                      return dir;
    }
}

assets::Direction rotate_dir(assets::Direction dir, int rot_x, int rot_y, int rot_z = 0) noexcept {
    const int sx = ((rot_x / 90) % 4 + 4) % 4;
    const int sy = ((rot_y / 90) % 4 + 4) % 4;
    const int sz = ((rot_z / 90) % 4 + 4) % 4;
    for (int i = 0; i < sx; ++i) {
        dir = rotate_dir_x_cw(dir);
    }
    for (int i = 0; i < sy; ++i) {
        dir = rotate_dir_y_cw(dir);
    }
    for (int i = 0; i < sz; ++i) {
        dir = rotate_dir_z_cw(dir);
    }
    return dir;
}

bool is_ignorable_air(const world::BlockState& st) noexcept {
    return st.is_air() || assets::is_invisible_technical_block(st.id);
}

bool is_water_block(const world::BlockState& st) noexcept {
    return st.id == "minecraft:water" ||
           st.id == "minecraft:bubble_column" ||
           st.id == "minecraft:seagrass" ||
           st.id == "minecraft:tall_seagrass" ||
           st.id == "minecraft:kelp" ||
           st.id == "minecraft:kelp_plant";
}

// Запасной цвет через единый mmep::assets::procedural_fallback_block_color (без дублирования с 3D-мешером)
std::array<std::uint8_t, 3> fallback_block_rgb(const world::BlockState& st, MapTintKind& out_tint) noexcept {
    bool snowy = false;
    if (auto it = st.properties.find("snowy"); it != st.properties.end() && it->second == "true") {
        snowy = true;
    }
    bool use_biome = false;
    MapTintKind tk = MapTintKind::None;
    const auto rgba = assets::procedural_fallback_block_color(st.id, snowy, use_biome, tk);
    out_tint = use_biome ? tk : MapTintKind::None;
    return {rgba[0], rgba[1], rgba[2]};
}

std::uint8_t clamp_u8(float v) noexcept {
    return static_cast<std::uint8_t>(std::clamp(std::lround(v), 0L, 255L));
}

std::array<std::uint8_t, 3> mul_rgb(
    const std::array<std::uint8_t, 3>& a,
    const assets::RgbColor& b) noexcept {
    return {
        static_cast<std::uint8_t>((static_cast<int>(a[0]) * static_cast<int>(b.r)) / 255),
        static_cast<std::uint8_t>((static_cast<int>(a[1]) * static_cast<int>(b.g)) / 255),
        static_cast<std::uint8_t>((static_cast<int>(a[2]) * static_cast<int>(b.b)) / 255),
    };
}

class BlockColorLookup {
public:
    BlockColorLookup(
        const world::BlockStateInterner& block_interner,
        const world::BiomeInterner& biome_interner,
        assets::ModelResolver& models,
        assets::TextureRegistry& textures,
        assets::BiomeColorRegistry& biomes)
        : block_interner_(block_interner),
          biome_interner_(biome_interner),
          models_(models),
          textures_(textures),
          biomes_(biomes) {
        if (auto water_tex = textures_.load_texture("minecraft:block/water_still");
            water_tex && water_tex.value() != nullptr && water_tex.value()->average_rgba[3] > 0) {
            const auto& avg = water_tex.value()->average_rgba;
            water_base_rgb_ = {avg[0], avg[1], avg[2]};
        }
        if (auto lava_tex = textures_.load_texture("minecraft:block/lava_still");
            lava_tex && lava_tex.value() != nullptr && lava_tex.value()->average_rgba[3] > 0) {
            const auto& avg = lava_tex.value()->average_rgba;
            lava_base_rgb_ = {avg[0], avg[1], avg[2]};
        }
    }

    const BlockVisualInfo& block_info(world::RuntimeStateId sid) {
        if (sid >= block_cache_.size()) {
            block_cache_.resize(static_cast<std::size_t>(sid) + 1ULL);
        }
        auto& slot = block_cache_[sid];
        if (slot.has_value()) {
            return *slot;
        }
        slot = resolve_block(sid);
        return *slot;
    }

    const assets::BiomeColors& biome_colors(world::BiomeId bid) {
        if (bid >= biome_cache_.size()) {
            biome_cache_.resize(static_cast<std::size_t>(bid) + 1ULL);
        }
        auto& slot = biome_cache_[bid];
        if (slot.has_value()) {
            return *slot;
        }
        slot = biomes_.get_colors(biome_interner_.get(bid));
        return *slot;
    }

    std::array<std::uint8_t, 3> water_rgb_for_biome(world::BiomeId bid) {
        const auto& bc = biome_colors(bid);
        return mul_rgb(water_base_rgb_, bc.water);
    }

    std::array<std::uint8_t, 3> resolve_tinted_rgb(const BlockVisualInfo& info, world::BiomeId bid) {
        switch (info.tint) {
            case MapTintKind::None:
                return info.base_rgb;
            case MapTintKind::Grass:
                return mul_rgb(info.base_rgb, biome_colors(bid).grass);
            case MapTintKind::Foliage:
                return mul_rgb(info.base_rgb, biome_colors(bid).foliage);
            case MapTintKind::Water:
                return mul_rgb(info.base_rgb, biome_colors(bid).water);
            case MapTintKind::SpruceFixed:
                return mul_rgb(info.base_rgb, assets::RgbColor{97, 153, 97});
            case MapTintKind::BirchFixed:
                return mul_rgb(info.base_rgb, assets::RgbColor{128, 167, 85});
            case MapTintKind::LilyPadFixed:
                return mul_rgb(info.base_rgb, assets::RgbColor{32, 128, 48});
            case MapTintKind::DryFoliage:
                return mul_rgb(info.base_rgb, assets::RgbColor{163, 117, 70});
            case MapTintKind::RedstoneWire:
                return mul_rgb(info.base_rgb, assets::RgbColor{196, 20, 12});
            case MapTintKind::Stem:
            case MapTintKind::AttachedStem:
                return mul_rgb(info.base_rgb, assets::RgbColor{224, 199, 28});
            case MapTintKind::FlowerbedStemOnly:
                return info.base_rgb;
        }
        return info.base_rgb;
    }

private:
    BlockVisualInfo resolve_block(world::RuntimeStateId sid) {
        BlockVisualInfo info{};
        if (sid == world::kAirStateId) {
            info.is_air = true;
            return info;
        }

        const world::BlockState& st = block_interner_.get(sid);
        if (is_ignorable_air(st)) {
            info.is_air = true;
            return info;
        }
        if (is_water_block(st)) {
            info.is_water = true;
            info.base_rgb = water_base_rgb_;
            info.tint = MapTintKind::Water;
            return info;
        }
        if (st.id == "minecraft:lava") {
            info.is_lava = true;
            info.base_rgb = lava_base_rgb_;
            info.tint = MapTintKind::None;
            return info;
        }

        const auto app = models_.resolve(st.id, st.properties, 0);
        std::string best_up_tex;
        int best_up_tint = -1;
        float best_up_score = -1.0f;

        std::string best_any_tex;
        int best_any_tint = -1;
        float best_any_area = -1.0f;

        std::string fallback_model_tex;

        if (!app.is_missing_fallback) {
            for (const auto& part : app.parts) {
                if (!part.model) {
                    continue;
                }
                const auto& mdl = *part.model;

                for (const auto& elem : mdl.elements) {
                    const float dx = std::fabs(elem.to[0] - elem.from[0]);
                    const float dy = std::fabs(elem.to[1] - elem.from[1]);
                    const float dz = std::fabs(elem.to[2] - elem.from[2]);

                    for (int di = 0; di < 6; ++di) {
                        const auto& face_opt = elem.faces[static_cast<std::size_t>(di)];
                        if (!face_opt.has_value() || face_opt->texture.empty()) {
                            continue;
                        }
                        const auto local_dir = static_cast<assets::Direction>(di);
                        const auto world_dir = rotate_dir(local_dir, part.rot_x, part.rot_y, part.rot_z);

                        float area = 0.0f;
                        switch (local_dir) {
                            case assets::Direction::Up:
                            case assets::Direction::Down:
                                area = dx * dz;
                                break;
                            case assets::Direction::North:
                            case assets::Direction::South:
                                area = dx * dy;
                                break;
                            case assets::Direction::West:
                            case assets::Direction::East:
                                area = dz * dy;
                                break;
                        }

                        if (world_dir == assets::Direction::Up) {
                            const float top_bias = std::max(elem.to[1], elem.from[1]) * 0.25f;
                            const float score = area + top_bias;
                            if (score > best_up_score) {
                                best_up_score = score;
                                best_up_tex = face_opt->texture;
                                best_up_tint = face_opt->tintindex;
                            }
                        }

                        if (area > best_any_area) {
                            best_any_area = area;
                            best_any_tex = face_opt->texture;
                            best_any_tint = face_opt->tintindex;
                        }
                    }
                }

                if (fallback_model_tex.empty() && !mdl.textures.empty()) {
                    static constexpr std::string_view kPreferredKeys[] = {
                        "top", "up", "all", "side", "cross", "plant", "particle",
                    };
                    for (const auto key : kPreferredKeys) {
                        if (auto it = mdl.textures.find(std::string(key));
                            it != mdl.textures.end() && !it->second.empty()) {
                            fallback_model_tex = it->second;
                            break;
                        }
                    }
                    if (fallback_model_tex.empty()) {
                        for (const auto& [k, v] : mdl.textures) {
                            (void)k;
                            if (!v.empty()) {
                                fallback_model_tex = v;
                                break;
                            }
                        }
                    }
                }
            }
        }

        std::string chosen_tex;
        int chosen_tint = -1;
        if (!best_up_tex.empty()) {
            chosen_tex = best_up_tex;
            chosen_tint = best_up_tint;
        } else if (!best_any_tex.empty()) {
            chosen_tex = best_any_tex;
            chosen_tint = best_any_tint;
        } else if (!fallback_model_tex.empty()) {
            chosen_tex = fallback_model_tex;
        }

        if (!chosen_tex.empty()) {
            if (auto tex_res = textures_.load_texture(chosen_tex);
                tex_res && tex_res.value() != nullptr && tex_res.value()->average_rgba[3] > 0) {
                const auto& avg = tex_res.value()->average_rgba;
                info.base_rgb = {avg[0], avg[1], avg[2]};
                info.tint = (chosen_tint >= 0) ? assets::classify_block_tint(st.id) : MapTintKind::None;
                return info;
            }
        }

        // Запасной цвет без загруженной текстуры в VFS
        info.base_rgb = fallback_block_rgb(st, info.tint);
        return info;
    }

    const world::BlockStateInterner& block_interner_;
    const world::BiomeInterner& biome_interner_;
    assets::ModelResolver& models_;
    assets::TextureRegistry& textures_;
    assets::BiomeColorRegistry& biomes_;

    std::array<std::uint8_t, 3> water_base_rgb_ = {168, 178, 192};
    std::array<std::uint8_t, 3> lava_base_rgb_ = {228, 94, 24};
    std::vector<std::optional<BlockVisualInfo>> block_cache_;
    std::vector<std::optional<assets::BiomeColors>> biome_cache_;
};

struct SelectedChunkBounds {
    std::vector<world::ChunkPos> chunks;
    std::int32_t min_cx = 0;
    std::int32_t min_cz = 0;
    std::int32_t max_cx = -1;
    std::int32_t max_cz = -1;
    int blocks_per_pixel = 1;
};

SelectedChunkBounds select_chunks_for_map(
    const std::vector<world::ChunkPos>& existing_chunks,
    const Map2DBuildOptions& options) {
    SelectedChunkBounds out{};
    if (existing_chunks.empty()) {
        return out;
    }

    std::vector<world::ChunkPos> unique = existing_chunks;
    std::sort(unique.begin(), unique.end());
    unique.erase(std::unique(unique.begin(), unique.end()), unique.end());

    // Режим радиуса вокруг focus_chunk (быстрый детальный 2D-вид для гигантских миров)
    if (options.max_radius_chunks.has_value() && *options.max_radius_chunks > 0) {
        const std::int64_t r = std::clamp(*options.max_radius_chunks, 1, 512);
        world::ChunkPos center{};
        if (options.focus_chunk.has_value()) {
            center = *options.focus_chunk;
        } else {
            std::vector<std::int32_t> xs;
            std::vector<std::int32_t> zs;
            xs.reserve(unique.size());
            zs.reserve(unique.size());
            for (const auto& c : unique) {
                xs.push_back(c.x);
                zs.push_back(c.z);
            }
            std::nth_element(xs.begin(), xs.begin() + static_cast<std::ptrdiff_t>(xs.size() / 2), xs.end());
            std::nth_element(zs.begin(), zs.begin() + static_cast<std::ptrdiff_t>(zs.size() / 2), zs.end());
            center = {xs[xs.size() / 2], zs[zs.size() / 2]};
        }
        std::vector<world::ChunkPos> localized;
        localized.reserve(std::min<std::size_t>(
            unique.size(),
            static_cast<std::size_t>((2 * r + 1) * (2 * r + 1))));
        for (const auto& c : unique) {
            const std::int64_t dx = static_cast<std::int64_t>(c.x) - static_cast<std::int64_t>(center.x);
            const std::int64_t dz = static_cast<std::int64_t>(c.z) - static_cast<std::int64_t>(center.z);
            if (std::llabs(dx) <= r && std::llabs(dz) <= r) {
                localized.push_back(c);
            }
        }
        if (!localized.empty()) {
            unique = std::move(localized);
        }
    }

    const int max_tex = std::clamp(options.max_texture_dim, 64, 16384);
    const int base_max_axis = std::clamp(options.max_chunks_per_axis, 1, std::max(1, max_tex / 16));

    std::int32_t raw_min_x = unique.front().x;
    std::int32_t raw_max_x = unique.front().x;
    std::int32_t raw_min_z = unique.front().z;
    std::int32_t raw_max_z = unique.front().z;
    for (const auto& c : unique) {
        raw_min_x = std::min(raw_min_x, c.x);
        raw_max_x = std::max(raw_max_x, c.x);
        raw_min_z = std::min(raw_min_z, c.z);
        raw_max_z = std::max(raw_max_z, c.z);
    }

    const std::int64_t span_x = static_cast<std::int64_t>(raw_max_x) - raw_min_x + 1;
    const std::int64_t span_z = static_cast<std::int64_t>(raw_max_z) - raw_min_z + 1;
    const std::int64_t max_span = std::max(span_x, span_z);

    if (span_x <= base_max_axis && span_z <= base_max_axis) {
        out.blocks_per_pixel = 1;
        out.chunks = std::move(unique);
        out.min_cx = raw_min_x;
        out.max_cx = raw_max_x;
        out.min_cz = raw_min_z;
        out.max_cz = raw_max_z;
        return out;
    }

    // Адаптивное масштабирование (2, 4, 8, 16 бл/пикс), чтобы уместить ВСЕ острова/регионы мира в одну 2D-карту!
    int chosen_bpp = 1;
    if (options.fit_all_chunks_adaptive) {
        for (const int cand : {2, 4, 8, 16}) {
            const int px_per_chunk = 16 / cand;
            if (max_span * px_per_chunk <= max_tex) {
                chosen_bpp = cand;
                break;
            }
            chosen_bpp = cand;
        }
        const int px_per_chunk = 16 / chosen_bpp;
        if (max_span * px_per_chunk <= max_tex) {
            out.blocks_per_pixel = chosen_bpp;
            out.chunks = std::move(unique);
            out.min_cx = raw_min_x;
            out.max_cx = raw_max_x;
            out.min_cz = raw_min_z;
            out.max_cz = raw_max_z;
            return out;
        }
    }

    const int max_axis = options.fit_all_chunks_adaptive ? (max_tex / (16 / chosen_bpp)) : base_max_axis;
    out.blocks_per_pixel = chosen_bpp;

    // Мир превышает окно max_axis x max_axis: центрируемся на focus_chunk (или медиане чанков)
    world::ChunkPos center{};
    if (options.focus_chunk.has_value()) {
        center = *options.focus_chunk;
    } else {
        std::vector<std::int32_t> xs;
        std::vector<std::int32_t> zs;
        xs.reserve(unique.size());
        zs.reserve(unique.size());
        for (const auto& c : unique) {
            xs.push_back(c.x);
            zs.push_back(c.z);
        }
        std::nth_element(xs.begin(), xs.begin() + static_cast<std::ptrdiff_t>(xs.size() / 2), xs.end());
        std::nth_element(zs.begin(), zs.begin() + static_cast<std::ptrdiff_t>(zs.size() / 2), zs.end());
        center = {xs[xs.size() / 2], zs[zs.size() / 2]};
    }

    const std::int64_t half = static_cast<std::int64_t>(max_axis) / 2LL;
    const std::int64_t win_min_x = static_cast<std::int64_t>(center.x) - half;
    const std::int64_t win_max_x = win_min_x + static_cast<std::int64_t>(max_axis) - 1LL;
    const std::int64_t win_min_z = static_cast<std::int64_t>(center.z) - half;
    const std::int64_t win_max_z = win_min_z + static_cast<std::int64_t>(max_axis) - 1LL;

    out.chunks.reserve(unique.size());
    for (const auto& c : unique) {
        const std::int64_t cx64 = static_cast<std::int64_t>(c.x);
        const std::int64_t cz64 = static_cast<std::int64_t>(c.z);
        if (cx64 >= win_min_x && cx64 <= win_max_x && cz64 >= win_min_z && cz64 <= win_max_z) {
            out.chunks.push_back(c);
        }
    }

    if (out.chunks.empty()) {
        // Запасной вариант: ближайший чанк к center
        auto nearest = *std::min_element(unique.begin(), unique.end(), [&](const auto& a, const auto& b) {
            const std::int64_t dax = static_cast<std::int64_t>(a.x) - center.x;
            const std::int64_t daz = static_cast<std::int64_t>(a.z) - center.z;
            const std::int64_t dbx = static_cast<std::int64_t>(b.x) - center.x;
            const std::int64_t dbz = static_cast<std::int64_t>(b.z) - center.z;
            return (dax * dax + daz * daz) < (dbx * dbx + dbz * dbz);
        });
        out.chunks.push_back(nearest);
    }

    out.min_cx = out.chunks.front().x;
    out.max_cx = out.chunks.front().x;
    out.min_cz = out.chunks.front().z;
    out.max_cz = out.chunks.front().z;
    for (const auto& c : out.chunks) {
        out.min_cx = std::min(out.min_cx, c.x);
        out.max_cx = std::max(out.max_cx, c.x);
        out.min_cz = std::min(out.min_cz, c.z);
        out.max_cz = std::max(out.max_cz, c.z);
    }
    // Пересчитываем масштаб строго под фактически вырезанное окно, иначе после обрезки
    // далёкого выброса (например, World Border) карта остаётся размытой при bpp=16.
    const std::int64_t cropped_span = std::max(
        static_cast<std::int64_t>(out.max_cx) - static_cast<std::int64_t>(out.min_cx) + 1,
        static_cast<std::int64_t>(out.max_cz) - static_cast<std::int64_t>(out.min_cz) + 1);
    int recalc_bpp = 16;
    for (const int cand : {1, 2, 4, 8, 16}) {
        const int px_per_chunk = 16 / cand;
        if (cropped_span * px_per_chunk <= max_tex) {
            recalc_bpp = cand;
            break;
        }
    }
    out.blocks_per_pixel = recalc_bpp;
    return out;
}

struct ChunkScanSummary {
    bool had_any_block = false;
    std::int32_t min_y = std::numeric_limits<std::int32_t>::max();
    std::int32_t max_y = std::numeric_limits<std::int32_t>::min();
};

class Map2DCanvas {
public:
    Map2DCanvas(const SelectedChunkBounds& bounds, std::size_t total_chunks, const Map2DBuildOptions& opts)
        : opts_(opts) {
        image_.min_chunk_x = bounds.min_cx;
        image_.min_chunk_z = bounds.min_cz;
        image_.max_chunk_x = bounds.max_cx;
        image_.max_chunk_z = bounds.max_cz;
        image_.blocks_per_pixel = std::clamp(bounds.blocks_per_pixel, 1, 16);
        const int ppc = 16 / image_.blocks_per_pixel;
        image_.width = (bounds.max_cx - bounds.min_cx + 1) * ppc;
        image_.height = (bounds.max_cz - bounds.min_cz + 1) * ppc;
        image_.chunks_total = total_chunks;

        const std::size_t px_count =
            static_cast<std::size_t>(image_.width) * static_cast<std::size_t>(image_.height);
        image_.rgba.assign(px_count * 4ULL, 0);
        image_.heights.assign(px_count, Map2DImage::kEmptyHeight);
        base_rgb_.assign(px_count * 3ULL, 0);
        pixel_flags_.assign(px_count, 0);
    }

    // Потокобезопасна для разных чанков: пишет только в непересекающийся тайл [base_px..+ppc) x [base_pz..+ppc)
    [[nodiscard]] ChunkScanSummary scan_chunk(const world::ChunkData& chunk, BlockColorLookup& lookup) {
        ChunkScanSummary summary{};
        const int bpp = image_.blocks_per_pixel;
        const int ppc = 16 / bpp;
        const int base_px = (chunk.pos.x - image_.min_chunk_x) * ppc;
        const int base_pz = (chunk.pos.z - image_.min_chunk_z) * ppc;
        if (base_px < 0 || base_pz < 0 || base_px + ppc > image_.width || base_pz + ppc > image_.height) {
            return summary;
        }

        struct ColumnState {
            bool done = false;
            bool passed_ceiling = true;
            bool in_water = false;
            int water_top_y = 0;
            int water_depth = 0;
            world::BiomeId water_biome = world::kDefaultBiomeId;

            bool has_surface = false;
            world::RuntimeStateId surface_state = world::kAirStateId;
            int surface_y = 0;
            world::BiomeId surface_biome = world::kDefaultBiomeId;
        };

        std::array<ColumnState, 256> cols{};
        if (opts_.nether_mode) {
            for (auto& c : cols) {
                c.passed_ceiling = false;
            }
        }

        int remaining = 256;
        constexpr int kMaxWaterScanDepth = 24;

        // Идем сверху вниз по секциям чанка (std::map отсортирован по возрастанию section_y).
        // В Незере пропущенная (отсутствующая) секция между ceiling и нижней секцией эквивалентна
        // сплошному воздуху — отмечаем passed_ceiling=true, чтобы ландшафт ниже не стирался!
        int expected_nether_sec_y = opts_.nether_mode ? (opts_.nether_ceiling_y >> 4) : 0;
        for (auto it = chunk.sections.rbegin(); it != chunk.sections.rend() && remaining > 0; ++it) {
            const int sec_y = static_cast<int>(it->first);
            const auto& sec = it->second;
            const int sec_base_y = sec_y * 16;
            if (opts_.nether_mode && sec_base_y > opts_.nether_ceiling_y) {
                continue;
            }
            if (opts_.nether_mode && sec_y < expected_nether_sec_y) {
                for (auto& col : cols) {
                    col.passed_ceiling = true;
                }
            }
            if (!sec || !sec->has_block_states()) {
                if (opts_.nether_mode) {
                    for (auto& col : cols) {
                        col.passed_ceiling = true;
                    }
                    expected_nether_sec_y = sec_y - 1;
                }
                continue;
            }
            if (opts_.nether_mode) {
                expected_nether_sec_y = sec_y - 1;
            }

            int max_ly = 15;
            if (opts_.nether_mode && sec_base_y + 15 > opts_.nether_ceiling_y) {
                max_ly = opts_.nether_ceiling_y - sec_base_y;
            }

            // Быстрый пропуск однородных секций через ChunkSection::is_uniform_blocks()
            if (sec->is_uniform_blocks()) {
                const world::RuntimeStateId only_sid =
                    sec->block_palette().empty() ? world::kAirStateId : sec->block_palette()[0];
                const auto& binfo = lookup.block_info(only_sid);

                if (binfo.is_air) {
                    if (opts_.nether_mode) {
                        for (auto& col : cols) {
                            col.passed_ceiling = true;
                        }
                    }
                    continue;
                }

                if (!opts_.nether_mode) {
                    if (binfo.is_water) {
                        const int span = max_ly + 1;
                        for (int lz = 0; lz < 16; ++lz) {
                            for (int lx = 0; lx < 16; ++lx) {
                                auto& col = cols[static_cast<std::size_t>(lz * 16 + lx)];
                                if (col.done) {
                                    continue;
                                }
                                if (!col.in_water) {
                                    col.in_water = true;
                                    col.water_top_y = sec_base_y + max_ly;
                                    col.water_biome = sec->get_biome(lx, max_ly, lz);
                                }
                                col.water_depth += span;
                                if (col.water_depth >= kMaxWaterScanDepth) {
                                    col.water_depth = kMaxWaterScanDepth;
                                    col.done = true;
                                    --remaining;
                                }
                            }
                        }
                        continue;
                    }

                    // Сплошная однородная невоздушная секция: завершаем все оставшиеся столбцы за O(256)
                    for (int lz = 0; lz < 16; ++lz) {
                        for (int lx = 0; lx < 16; ++lx) {
                            auto& col = cols[static_cast<std::size_t>(lz * 16 + lx)];
                            if (col.done) {
                                continue;
                            }
                            col.has_surface = true;
                            col.surface_state = only_sid;
                            col.surface_y = sec_base_y + max_ly;
                            col.surface_biome = sec->get_biome(lx, max_ly, lz);
                            col.done = true;
                            --remaining;
                        }
                    }
                    continue;
                }
            }

            // Послойное сканирование неоднородной секции сверху вниз
            for (int ly = max_ly; ly >= 0 && remaining > 0; --ly) {
                const int wy = sec_base_y + ly;
                for (int lz = 0; lz < 16; ++lz) {
                    const std::size_t row_off = static_cast<std::size_t>(lz * 16);
                    for (int lx = 0; lx < 16; ++lx) {
                        auto& col = cols[row_off + static_cast<std::size_t>(lx)];
                        if (col.done) {
                            continue;
                        }

                        const world::RuntimeStateId sid = sec->get_block(lx, ly, lz);
                        const auto& binfo = lookup.block_info(sid);

                        if (!col.passed_ceiling) {
                            if (binfo.is_air) {
                                col.passed_ceiling = true;
                            }
                            continue;
                        }

                        if (binfo.is_air) {
                            continue;
                        }

                        if (binfo.is_water) {
                            if (!col.in_water) {
                                col.in_water = true;
                                col.water_top_y = wy;
                                col.water_biome = sec->get_biome(lx, ly, lz);
                            }
                            ++col.water_depth;
                            if (col.water_depth >= kMaxWaterScanDepth) {
                                col.done = true;
                                --remaining;
                            }
                            continue;
                        }

                        col.has_surface = true;
                        col.surface_state = sid;
                        col.surface_y = wy;
                        col.surface_biome = sec->get_biome(lx, ly, lz);
                        col.done = true;
                        --remaining;
                    }
                }
            }
        }

        // Записываем итоговый цвет и высоту поверхности столбцов чанка (с шагом bpp при обзоре больших миров)
        for (int tz = 0; tz < ppc; ++tz) {
            const int z0 = tz * bpp;
            const int lz_mid = z0 + (bpp / 2);
            const std::size_t dst_row =
                static_cast<std::size_t>(base_pz + tz) * static_cast<std::size_t>(image_.width);
            for (int tx = 0; tx < ppc; ++tx) {
                const int x0 = tx * bpp;
                const int lx_mid = x0 + (bpp / 2);
                const ColumnState* chosen = &cols[static_cast<std::size_t>(lz_mid * 16 + lx_mid)];
                if (!chosen->has_surface && !chosen->in_water && bpp > 1) {
                    // Fallback: scan the bpp×bpp cell so thin structures/islands are never dropped at 1:2..1:16 scale
                    for (int dz = 0; dz < bpp && !chosen->has_surface && !chosen->in_water; ++dz) {
                        for (int dx = 0; dx < bpp; ++dx) {
                            const auto& cand = cols[static_cast<std::size_t>((z0 + dz) * 16 + (x0 + dx))];
                            if (cand.has_surface || cand.in_water) {
                                chosen = &cand;
                                break;
                            }
                        }
                    }
                }
                const auto& col = *chosen;
                if (!col.has_surface && !col.in_water) {
                    continue;
                }

                summary.had_any_block = true;
                const std::size_t px_idx = dst_row + static_cast<std::size_t>(base_px + tx);

                std::array<std::uint8_t, 3> rgb{128, 128, 128};
                int reported_y = col.surface_y;
                std::uint8_t flags = kFlagValid;

                if (col.in_water) {
                    reported_y = col.water_top_y;
                    flags |= kFlagWater;

                    const auto water_rgb = lookup.water_rgb_for_biome(col.water_biome);
                    const float depth_f = static_cast<float>(std::max(1, col.water_depth));
                    const float water_alpha = std::clamp(0.38f + depth_f * 0.045f, 0.38f, 0.92f);
                    const float depth_dark = 1.0f - std::clamp((depth_f - 1.0f) * 0.016f, 0.0f, 0.30f);

                    if (col.has_surface) {
                        const auto& bed_info = lookup.block_info(col.surface_state);
                        const auto bed_rgb = lookup.resolve_tinted_rgb(bed_info, col.surface_biome);
                        for (int c = 0; c < 3; ++c) {
                            const float blended =
                                static_cast<float>(bed_rgb[static_cast<std::size_t>(c)]) * (1.0f - water_alpha) +
                                static_cast<float>(water_rgb[static_cast<std::size_t>(c)]) * water_alpha;
                            rgb[static_cast<std::size_t>(c)] = clamp_u8(blended * depth_dark);
                        }
                    } else {
                        for (int c = 0; c < 3; ++c) {
                            rgb[static_cast<std::size_t>(c)] = clamp_u8(
                                static_cast<float>(water_rgb[static_cast<std::size_t>(c)]) * depth_dark);
                        }
                    }
                } else {
                    const auto& sinfo = lookup.block_info(col.surface_state);
                    rgb = lookup.resolve_tinted_rgb(sinfo, col.surface_biome);
                    if (sinfo.is_lava) {
                        flags |= kFlagEmissive;
                    }
                }

                base_rgb_[px_idx * 3ULL + 0] = rgb[0];
                base_rgb_[px_idx * 3ULL + 1] = rgb[1];
                base_rgb_[px_idx * 3ULL + 2] = rgb[2];
                pixel_flags_[px_idx] = flags;
                image_.heights[px_idx] = static_cast<std::int16_t>(std::clamp(reported_y, -32767, 32767));
                summary.min_y = std::min(summary.min_y, reported_y);
                summary.max_y = std::max(summary.max_y, reported_y);
            }
        }

        return summary;
    }

    void merge_summary(const ChunkScanSummary& s) noexcept {
        if (!s.had_any_block) {
            return;
        }
        ++image_.chunks_rendered;
        if (!has_surface_range_) {
            has_surface_range_ = true;
            image_.min_surface_y = s.min_y;
            image_.max_surface_y = s.max_y;
        } else {
            image_.min_surface_y = std::min(image_.min_surface_y, s.min_y);
            image_.max_surface_y = std::max(image_.max_surface_y, s.max_y);
        }
    }

    Map2DImage finalize() {
        const int w = image_.width;
        const int h = image_.height;

        // Проход рельефного затенения (hillshade по dh относительно северного и западного соседей)
        for (int pz = 0; pz < h; ++pz) {
            const std::size_t row = static_cast<std::size_t>(pz) * static_cast<std::size_t>(w);
            for (int px = 0; px < w; ++px) {
                const std::size_t idx = row + static_cast<std::size_t>(px);
                const std::uint8_t flags = pixel_flags_[idx];
                if ((flags & kFlagValid) == 0) {
                    continue;
                }

                float shade = 1.0f;
                const std::int16_t cur_y = image_.heights[idx];

                const bool has_n = (pz > 0) && ((pixel_flags_[idx - static_cast<std::size_t>(w)] & kFlagValid) != 0);
                const bool has_w = (px > 0) && ((pixel_flags_[idx - 1ULL] & kFlagValid) != 0);

                if ((flags & kFlagWater) != 0) {
                    // Четкая береговая линия у суши выше воды
                    const bool land_n = has_n &&
                        ((pixel_flags_[idx - static_cast<std::size_t>(w)] & kFlagWater) == 0) &&
                        (image_.heights[idx - static_cast<std::size_t>(w)] > cur_y);
                    const bool land_w = has_w &&
                        ((pixel_flags_[idx - 1ULL] & kFlagWater) == 0) &&
                        (image_.heights[idx - 1ULL] > cur_y);
                    if (land_n || land_w) {
                        shade = 0.90f;
                    }
                } else if ((flags & kFlagEmissive) != 0) {
                    // Лава остается яркой с мягким рельефом
                    const int dh_n = has_n ? (cur_y - image_.heights[idx - static_cast<std::size_t>(w)]) : 0;
                    const int dh_w = has_w ? (cur_y - image_.heights[idx - 1ULL]) : 0;
                    shade = 1.0f + std::clamp(static_cast<float>(dh_n + dh_w) * 0.02f, -0.08f, 0.08f);
                } else {
                    const int dh_n = has_n ? (cur_y - image_.heights[idx - static_cast<std::size_t>(w)]) : 0;
                    const int dh_w = has_w ? (cur_y - image_.heights[idx - 1ULL]) : 0;
                    const int dh = dh_n + dh_w;
                    shade = 1.0f + std::clamp(static_cast<float>(dh) * 0.055f, -0.26f, 0.22f);
                }

                image_.rgba[idx * 4ULL + 0] = clamp_u8(static_cast<float>(base_rgb_[idx * 3ULL + 0]) * shade);
                image_.rgba[idx * 4ULL + 1] = clamp_u8(static_cast<float>(base_rgb_[idx * 3ULL + 1]) * shade);
                image_.rgba[idx * 4ULL + 2] = clamp_u8(static_cast<float>(base_rgb_[idx * 3ULL + 2]) * shade);
                image_.rgba[idx * 4ULL + 3] = 255;
            }
        }

        return std::move(image_);
    }

private:
    static constexpr std::uint8_t kFlagValid    = 1U << 0;
    static constexpr std::uint8_t kFlagWater    = 1U << 1;
    static constexpr std::uint8_t kFlagEmissive = 1U << 2;

    Map2DBuildOptions opts_;
    Map2DImage image_;
    std::vector<std::uint8_t> base_rgb_;
    std::vector<std::uint8_t> pixel_flags_;
    bool has_surface_range_ = false;
};

} // namespace

io::Result<Map2DImage> build_world_map_2d_from_regions(
    const std::filesystem::path& region_dir,
    const std::vector<world::ChunkPos>& existing_chunks,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    const Map2DBuildOptions& options,
    const std::atomic<bool>* cancel_flag,
    const Map2DProgressCallback& progress_cb) {
    if (existing_chunks.empty()) {
        return io::make_error("No chunks available to build 2D world map");
    }

    const SelectedChunkBounds bounds = select_chunks_for_map(existing_chunks, options);
    if (bounds.chunks.empty()) {
        return io::make_error("Selected chunk range for 2D world map is empty");
    }

    // Группируем чанки по файлам регионов r.X.Z.mca и открываем каждый .mca ровно ОДИН раз (RegionFileReader),
    // избегая десятков тысяч CreateFileW на Windows NTFS (ускорение 10x-20x на картах 40 000+ чанков!).
    struct RegionTask {
        world::RegionPos rpos;
        std::filesystem::path path;
        std::vector<world::ChunkPos> chunks;
    };

    std::map<world::RegionPos, std::vector<world::ChunkPos>> by_region;
    for (const auto& cpos : bounds.chunks) {
        const world::RegionPos rpos{world::chunk_to_region(cpos.x), world::chunk_to_region(cpos.z)};
        by_region[rpos].push_back(cpos);
    }

    std::vector<RegionTask> region_tasks;
    region_tasks.reserve(by_region.size());
    std::size_t total = 0;

    for (auto& [rpos, chunk_list] : by_region) {
        const auto rpath = region_dir / ("r." + std::to_string(rpos.x) + "." + std::to_string(rpos.z) + ".mca");
        std::error_code ec;
        if (!std::filesystem::is_regular_file(rpath, ec) || ec) {
            continue;
        }
        total += chunk_list.size();
        region_tasks.push_back(RegionTask{rpos, rpath, std::move(chunk_list)});
    }

    Map2DCanvas canvas(bounds, bounds.chunks.size(), options);
    if (total == 0 || region_tasks.empty()) {
        return canvas.finalize();
    }

    const std::size_t hw = std::max<std::size_t>(1, std::thread::hardware_concurrency());
    const std::size_t num_workers = (region_tasks.size() >= 2)
        ? std::min<std::size_t>({8, hw, region_tasks.size()})
        : 1;

    std::atomic<std::size_t> next_region_idx{0};
    std::atomic<std::size_t> done_count{0};
    std::mutex cb_mutex;

    struct WorkerAggregate {
        std::size_t chunks_rendered = 0;
        bool has_y = false;
        std::int32_t min_y = std::numeric_limits<std::int32_t>::max();
        std::int32_t max_y = std::numeric_limits<std::int32_t>::min();
    };
    std::vector<WorkerAggregate> aggregates(num_workers);

    auto worker_fn = [&](std::size_t worker_id) {
        world::BlockStateInterner local_blocks;
        world::BiomeInterner local_biomes;
        BlockColorLookup lookup(local_blocks, local_biomes, models, textures, biomes);
        auto& agg = aggregates[worker_id];

        while (true) {
            if (cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed)) {
                return;
            }
            const std::size_t ridx = next_region_idx.fetch_add(1, std::memory_order_relaxed);
            if (ridx >= region_tasks.size()) {
                return;
            }
            const auto& rtask = region_tasks[ridx];
            world::RegionFileReader reader;
            if (!reader.open(rtask.path, rtask.rpos)) {
                const std::size_t finished =
                    done_count.fetch_add(rtask.chunks.size(), std::memory_order_relaxed) + rtask.chunks.size();
                if (progress_cb) {
                    std::lock_guard lock(cb_mutex);
                    progress_cb(std::min(finished, total), total);
                }
                continue;
            }

            std::size_t batch_done = 0;
            for (const auto& cpos : rtask.chunks) {
                if (cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed)) {
                    return;
                }
                const int lcx = world::chunk_local_in_region(cpos.x);
                const int lcz = world::chunk_local_in_region(cpos.z);
                if (auto raw = reader.read_chunk(lcx, lcz); raw && raw.value().has_value()) {
                    nbt::ParseOptions map_nbt_opts{};
                    map_nbt_opts.chunk_geometry_only = true;
                    if (auto parsed = nbt::parse_nbt_raw(raw.value()->uncompressed_nbt, map_nbt_opts)) {
                        if (auto decoded = world::decode_chunk_nbt(
                                parsed.value(),
                                local_blocks,
                                local_biomes,
                                raw.value()->compression_id,
                                options.legacy_fml_block_ids.get())) {
                            // Always write into the region slot coordinate `cpos` (never untrusted NBT xPos/zPos)
                            // so parallel region workers write strictly disjoint tiles with zero data races.
                            decoded.value().pos = cpos;
                            const ChunkScanSummary s = canvas.scan_chunk(decoded.value(), lookup);
                            if (s.had_any_block) {
                                ++agg.chunks_rendered;
                                if (!agg.has_y) {
                                    agg.has_y = true;
                                    agg.min_y = s.min_y;
                                    agg.max_y = s.max_y;
                                } else {
                                    agg.min_y = std::min(agg.min_y, s.min_y);
                                    agg.max_y = std::max(agg.max_y, s.max_y);
                                }
                            }
                        }
                    }
                }
                if (++batch_done >= 32) {
                    const std::size_t finished =
                        done_count.fetch_add(batch_done, std::memory_order_relaxed) + batch_done;
                    batch_done = 0;
                    if (progress_cb) {
                        std::lock_guard lock(cb_mutex);
                        progress_cb(std::min(finished, total), total);
                    }
                }
            }
            if (batch_done > 0) {
                const std::size_t finished =
                    done_count.fetch_add(batch_done, std::memory_order_relaxed) + batch_done;
                if (progress_cb) {
                    std::lock_guard lock(cb_mutex);
                    progress_cb(std::min(finished, total), total);
                }
            }
        }
    };

    if (num_workers <= 1) {
        worker_fn(0);
    } else {
        std::vector<std::thread> workers;
        workers.reserve(num_workers);
        for (std::size_t w = 0; w < num_workers; ++w) {
            workers.emplace_back(worker_fn, w);
        }
        for (auto& t : workers) {
            t.join();
        }
    }

    if (cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed)) {
        return io::make_error("2D map build cancelled");
    }

    for (const auto& agg : aggregates) {
        if (agg.chunks_rendered > 0) {
            for (std::size_t i = 0; i < agg.chunks_rendered; ++i) {
                canvas.merge_summary(ChunkScanSummary{true, agg.min_y, agg.max_y});
            }
        }
    }

    return canvas.finalize();
}

io::Result<Map2DImage> build_world_map_2d(
    world::WorldSession& session,
    const std::vector<world::ChunkPos>& existing_chunks,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    const Map2DBuildOptions& options,
    const std::atomic<bool>* cancel_flag,
    const Map2DProgressCallback& progress_cb) {
    if (existing_chunks.empty()) {
        return io::make_error("No chunks available to build 2D world map");
    }

    const SelectedChunkBounds bounds = select_chunks_for_map(existing_chunks, options);
    if (bounds.chunks.empty()) {
        return io::make_error("Selected chunk range for 2D world map is empty");
    }

    // Fast path: keep clean chunks on the 8-thread RegionFileReader pipeline (1 open per .mca, zero LRU thrash)
    // and overlay only in-memory dirty chunks (or memory-only chunks whose .mca doesn't exist on disk).
    const auto dirty_map = session.snapshot_dirty_chunks();
    const std::filesystem::path region_dir = session.dimension().region_dir;

    struct RegionTask {
        world::RegionPos rpos;
        std::filesystem::path path;
        std::vector<world::ChunkPos> chunks;
    };

    std::vector<std::shared_ptr<const world::ChunkData>> memory_chunks;
    std::map<world::RegionPos, std::vector<world::ChunkPos>> clean_by_region;

    for (const auto& cpos : bounds.chunks) {
        if (auto dit = dirty_map.find(cpos); dit != dirty_map.end() && dit->second) {
            memory_chunks.push_back(dit->second);
            continue;
        }
        const world::RegionPos rpos{world::chunk_to_region(cpos.x), world::chunk_to_region(cpos.z)};
        clean_by_region[rpos].push_back(cpos);
    }

    std::vector<RegionTask> region_tasks;
    region_tasks.reserve(clean_by_region.size());
    std::size_t disk_chunk_total = 0;

    for (auto& [rpos, chunk_list] : clean_by_region) {
        const auto rpath = region_dir / ("r." + std::to_string(rpos.x) + "." + std::to_string(rpos.z) + ".mca");
        std::error_code ec;
        if (std::filesystem::is_regular_file(rpath, ec) && !ec) {
            disk_chunk_total += chunk_list.size();
            region_tasks.push_back(RegionTask{rpos, rpath, std::move(chunk_list)});
        } else {
            // Memory-only chunk (e.g. standalone .litematic/.schem workspace without saved .mca yet)
            for (const auto& cpos : chunk_list) {
                if (auto loaded = session.find_loaded_chunk_shared(cpos)) {
                    memory_chunks.push_back(std::move(loaded));
                }
            }
        }
    }

    const std::size_t total = disk_chunk_total + memory_chunks.size();
    Map2DCanvas canvas(bounds, bounds.chunks.size(), options);
    if (total == 0) {
        return canvas.finalize();
    }

    std::atomic<std::size_t> done_count{0};
    std::mutex cb_mutex;

    // 1. Scan clean chunks from .mca across up to 8 parallel threads (each region file opened once)
    if (!region_tasks.empty()) {
        const std::size_t hw = std::max<std::size_t>(1, std::thread::hardware_concurrency());
        const std::size_t num_workers = (region_tasks.size() >= 2)
            ? std::min<std::size_t>({8, hw, region_tasks.size()})
            : 1;

        std::atomic<std::size_t> next_region_idx{0};
        struct WorkerAggregate {
            std::size_t chunks_rendered = 0;
            bool has_y = false;
            std::int32_t min_y = std::numeric_limits<std::int32_t>::max();
            std::int32_t max_y = std::numeric_limits<std::int32_t>::min();
        };
        std::vector<WorkerAggregate> aggregates(num_workers);

        auto worker_fn = [&](std::size_t worker_id) {
            world::BlockStateInterner local_blocks;
            world::BiomeInterner local_biomes;
            BlockColorLookup lookup(local_blocks, local_biomes, models, textures, biomes);
            auto& agg = aggregates[worker_id];

            while (true) {
                if (cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed)) {
                    return;
                }
                const std::size_t ridx = next_region_idx.fetch_add(1, std::memory_order_relaxed);
                if (ridx >= region_tasks.size()) {
                    return;
                }
                const auto& rtask = region_tasks[ridx];
                world::RegionFileReader reader;
                if (!reader.open(rtask.path, rtask.rpos)) {
                    const std::size_t finished =
                        done_count.fetch_add(rtask.chunks.size(), std::memory_order_relaxed) + rtask.chunks.size();
                    if (progress_cb) {
                        std::lock_guard lock(cb_mutex);
                        progress_cb(std::min(finished, total), total);
                    }
                    continue;
                }

                std::size_t batch_done = 0;
                for (const auto& cpos : rtask.chunks) {
                    if (cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed)) {
                        return;
                    }
                    const int lcx = world::chunk_local_in_region(cpos.x);
                    const int lcz = world::chunk_local_in_region(cpos.z);
                    if (auto raw = reader.read_chunk(lcx, lcz); raw && raw.value().has_value()) {
                        nbt::ParseOptions map_nbt_opts{};
                        map_nbt_opts.chunk_geometry_only = true;
                        if (auto parsed = nbt::parse_nbt_raw(raw.value()->uncompressed_nbt, map_nbt_opts)) {
                            const auto* fml_ids = options.legacy_fml_block_ids
                                ? options.legacy_fml_block_ids.get()
                                : (session.legacy_fml_block_ids().empty() ? nullptr : &session.legacy_fml_block_ids());
                            if (auto decoded = world::decode_chunk_nbt(
                                    parsed.value(), local_blocks, local_biomes, raw.value()->compression_id, fml_ids)) {
                                decoded.value().pos = cpos;
                                const ChunkScanSummary s = canvas.scan_chunk(decoded.value(), lookup);
                                if (s.had_any_block) {
                                    ++agg.chunks_rendered;
                                    if (!agg.has_y) {
                                        agg.has_y = true;
                                        agg.min_y = s.min_y;
                                        agg.max_y = s.max_y;
                                    } else {
                                        agg.min_y = std::min(agg.min_y, s.min_y);
                                        agg.max_y = std::max(agg.max_y, s.max_y);
                                    }
                                }
                            }
                        }
                    }
                    if (++batch_done >= 32) {
                        const std::size_t finished =
                            done_count.fetch_add(batch_done, std::memory_order_relaxed) + batch_done;
                        batch_done = 0;
                        if (progress_cb) {
                            std::lock_guard lock(cb_mutex);
                            progress_cb(std::min(finished, total), total);
                        }
                    }
                }
                if (batch_done > 0) {
                    const std::size_t finished =
                        done_count.fetch_add(batch_done, std::memory_order_relaxed) + batch_done;
                    if (progress_cb) {
                        std::lock_guard lock(cb_mutex);
                        progress_cb(std::min(finished, total), total);
                    }
                }
            }
        };

        if (num_workers <= 1) {
            worker_fn(0);
        } else {
            std::vector<std::thread> workers;
            workers.reserve(num_workers);
            for (std::size_t w = 0; w < num_workers; ++w) {
                workers.emplace_back(worker_fn, w);
            }
            for (auto& t : workers) {
                t.join();
            }
        }

        if (cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed)) {
            return io::make_error("2D map build cancelled");
        }

        for (const auto& agg : aggregates) {
            for (std::size_t i = 0; i < agg.chunks_rendered; ++i) {
                canvas.merge_summary(ChunkScanSummary{true, agg.min_y, agg.max_y});
            }
        }
    }

    // 2. Overlay in-memory dirty (and memory-only) chunks using WorldSession's interners
    if (!memory_chunks.empty()) {
        BlockColorLookup session_lookup(session.block_interner(), session.biome_interner(), models, textures, biomes);
        std::size_t mem_done = 0;
        for (const auto& chunk_ptr : memory_chunks) {
            if (cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed)) {
                return io::make_error("2D map build cancelled");
            }
            if (chunk_ptr) {
                canvas.merge_summary(canvas.scan_chunk(*chunk_ptr, session_lookup));
            }
            ++mem_done;
            if (progress_cb && ((mem_done & 31ULL) == 0 || mem_done == memory_chunks.size())) {
                const std::size_t finished = done_count.load(std::memory_order_relaxed) + mem_done;
                std::lock_guard lock(cb_mutex);
                progress_cb(std::min(finished, total), total);
            }
        }
    }

    return canvas.finalize();
}

} // namespace mmep::render
