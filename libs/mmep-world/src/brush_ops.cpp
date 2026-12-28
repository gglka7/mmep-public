// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/brush_ops.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <set>
#include <utility>
#include <vector>

namespace mmep::world {
namespace {

struct NormalizedClip {
    bool enabled = false;
    BlockPos lo{0, 0, 0};
    BlockPos hi{0, 0, 0};

    [[nodiscard]] bool contains(BlockPos p) const noexcept {
        if (!enabled) {
            return true;
        }
        return p.x >= lo.x && p.x <= hi.x &&
               p.y >= lo.y && p.y <= hi.y &&
               p.z >= lo.z && p.z <= hi.z;
    }
};

NormalizedClip make_clip(const BrushMask& mask) noexcept {
    NormalizedClip c{};
    c.enabled = mask.clip_to_box;
    c.lo = BlockPos{
        std::min(mask.clip_min.x, mask.clip_max.x),
        std::min(mask.clip_min.y, mask.clip_max.y),
        std::min(mask.clip_min.z, mask.clip_max.z),
    };
    c.hi = BlockPos{
        std::max(mask.clip_min.x, mask.clip_max.x),
        std::max(mask.clip_min.y, mask.clip_max.y),
        std::max(mask.clip_min.z, mask.clip_max.z),
    };
    return c;
}

void expand_dirty(BrushResult& res, BlockPos pos) noexcept {
    if (!res.has_dirty_bounds) {
        res.has_dirty_bounds = true;
        res.dirty_min = pos;
        res.dirty_max = pos;
    } else {
        res.dirty_min.x = std::min(res.dirty_min.x, pos.x);
        res.dirty_min.y = std::min(res.dirty_min.y, pos.y);
        res.dirty_min.z = std::min(res.dirty_min.z, pos.z);
        res.dirty_max.x = std::max(res.dirty_max.x, pos.x);
        res.dirty_max.y = std::max(res.dirty_max.y, pos.y);
        res.dirty_max.z = std::max(res.dirty_max.z, pos.z);
    }
}

bool is_air_id(const BlockStateInterner& interner, RuntimeStateId sid) noexcept {
    return sid == kAirStateId || interner.get(sid).is_air();
}

bool passes_block_mask(
    const BlockStateInterner& interner,
    RuntimeStateId cur_sid,
    const BrushMask& mask) noexcept {
    const bool cur_air = is_air_id(interner, cur_sid);
    if (mask.only_air && !cur_air) {
        return false;
    }
    if (mask.only_non_air && cur_air) {
        return false;
    }
    if (mask.target_block_id.has_value() && !mask.target_block_id->empty()) {
        if (interner.get(cur_sid).id != *mask.target_block_id) {
            return false;
        }
    }
    return true;
}

} // namespace

io::Result<BrushResult> apply_shape_brush(
    WorldSession& session,
    BlockPos center,
    BrushShape shape,
    int radius,
    RuntimeStateId fill_state,
    const BrushMask& mask) {
    if (session.is_read_only()) {
        return io::make_error("Cannot apply brush in read-only mode");
    }

    const int r = std::clamp(radius, 0, 64);
    const double r_sq = (static_cast<double>(r) + 0.35) * (static_cast<double>(r) + 0.35);
    const NormalizedClip clip = make_clip(mask);

    std::int32_t x0 = center.x - r;
    std::int32_t x1 = center.x + r;
    std::int32_t y0 = std::max(center.y - r, session.min_valid_y());
    std::int32_t y1 = std::min(center.y + r, session.max_valid_y());
    std::int32_t z0 = center.z - r;
    std::int32_t z1 = center.z + r;
    if (y0 > y1) {
        return BrushResult{};
    }

    if (clip.enabled) {
        x0 = std::max(x0, clip.lo.x);
        x1 = std::min(x1, clip.hi.x);
        y0 = std::max(y0, clip.lo.y);
        y1 = std::min(y1, clip.hi.y);
        z0 = std::max(z0, clip.lo.z);
        z1 = std::min(z1, clip.hi.z);
        if (x0 > x1 || y0 > y1 || z0 > z1) {
            return BrushResult{};
        }
    }

    const bool auto_tx = !session.has_active_transaction();
    if (auto_tx) {
        session.begin_transaction(shape == BrushShape::Sphere ? "Brush Sphere" : "Brush Cube");
    }

    BrushResult result{};
    std::set<ChunkPos> touched_chunks;
    const auto& interner = session.block_interner();

    const std::int32_t cx0 = block_to_chunk(x0);
    const std::int32_t cx1 = block_to_chunk(x1);
    const std::int32_t cz0 = block_to_chunk(z0);
    const std::int32_t cz1 = block_to_chunk(z1);

    for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
        const std::int32_t wz_lo = std::max(z0, cz * 16);
        const std::int32_t wz_hi = std::min(z1, cz * 16 + 15);
        for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
            const std::int32_t wx_lo = std::max(x0, cx * 16);
            const std::int32_t wx_hi = std::min(x1, cx * 16 + 15);
            const ChunkPos cpos{cx, cz};

            auto chunk_res = session.get_chunk_shared(cpos);
            if (!chunk_res) {
                ++result.stats.chunks_skipped_errors;
                if (result.stats.first_chunk_error.empty()) {
                    result.stats.first_chunk_error = chunk_res.error().message;
                }
                continue;
            }
            std::shared_ptr<ChunkData> orig_chunk = std::move(chunk_res.value());
            if (!orig_chunk || !session.is_chunk_editable(*orig_chunk)) {
                continue;
            }

            std::shared_ptr<ChunkData> writable_chunk;
            for (std::int32_t y = y0; y <= y1; ++y) {
                const double dy = static_cast<double>(y - center.y);
                for (std::int32_t z = wz_lo; z <= wz_hi; ++z) {
                    const double dz = static_cast<double>(z - center.z);
                    const int lz = block_local_in_section(z);
                    for (std::int32_t x = wx_lo; x <= wx_hi; ++x) {
                        if (shape == BrushShape::Sphere) {
                            const double dx = static_cast<double>(x - center.x);
                            if (dx * dx + dy * dy + dz * dz > r_sq) {
                                continue;
                            }
                        }

                        const int lx = block_local_in_section(x);
                        const ChunkData& cur_view = writable_chunk ? *writable_chunk : *orig_chunk;
                        const RuntimeStateId cur_sid = cur_view.get_block(lx, y, lz);
                        if (cur_sid == fill_state) {
                            continue;
                        }
                        if (!passes_block_mask(interner, cur_sid, mask)) {
                            continue;
                        }

                        if (!writable_chunk) {
                            session.record_chunk_for_transaction(cpos, *orig_chunk);
                            writable_chunk = std::make_shared<ChunkData>(*orig_chunk);
                        }
                        const BlockPos pos{x, y, z};
                        writable_chunk->set_block(lx, y, lz, fill_state);
                        if (writable_chunk->remove_block_entity_at(pos)) {
                            ++result.stats.block_entities_removed;
                        }
                        ++result.stats.blocks_changed;
                        expand_dirty(result, pos);
                    }
                }
            }

            if (writable_chunk) {
                writable_chunk->compact_palettes();
                session.publish_mutated_chunk(cpos, std::move(writable_chunk));
                touched_chunks.insert(cpos);
            }
        }
    }

    result.stats.chunks_touched = touched_chunks.size();
    if (auto_tx) {
        session.commit_transaction();
    }
    return result;
}

io::Result<BrushResult> apply_smooth_brush(
    WorldSession& session,
    BlockPos center,
    int radius,
    int iterations,
    const BrushMask& mask) {
    if (session.is_read_only()) {
        return io::make_error("Cannot apply smooth brush in read-only mode");
    }

    const int r = std::clamp(radius, 1, 32);
    const int iters = std::clamp(iterations, 1, 4);
    const double r_sq = (static_cast<double>(r) + 0.35) * (static_cast<double>(r) + 0.35);
    const NormalizedClip clip = make_clip(mask);

    // Снимаем локальный снимок объема с запасом +1 по всем осям для 26-соседей
    const int pad_r = r + 1;
    const int dim = pad_r * 2 + 1;
    const std::int32_t base_x = center.x - pad_r;
    const std::int32_t base_y = center.y - pad_r;
    const std::int32_t base_z = center.z - pad_r;

    const std::size_t total_cells =
        static_cast<std::size_t>(dim) * static_cast<std::size_t>(dim) * static_cast<std::size_t>(dim);
    std::vector<RuntimeStateId> initial(total_cells, kAirStateId);
    std::vector<std::uint8_t> chunk_writable(total_cells, 0);

    auto cell_idx = [&](int lx, int ly, int lz) noexcept -> std::size_t {
        return (static_cast<std::size_t>(ly) * static_cast<std::size_t>(dim) +
                static_cast<std::size_t>(lz)) *
                   static_cast<std::size_t>(dim) +
               static_cast<std::size_t>(lx);
    };

    ChunkPos cached_cpos{std::numeric_limits<std::int32_t>::min(), 0};
    ChunkData* cached_chunk = nullptr;

    for (int ly = 0; ly < dim; ++ly) {
        const std::int32_t wy = base_y + ly;
        for (int lz = 0; lz < dim; ++lz) {
            const std::int32_t wz = base_z + lz;
            for (int lx = 0; lx < dim; ++lx) {
                const std::int32_t wx = base_x + lx;
                const ChunkPos cpos{block_to_chunk(wx), block_to_chunk(wz)};
                if (cpos != cached_cpos) {
                    cached_cpos = cpos;
                    auto chunk_res = session.get_chunk(cpos);
                    cached_chunk = (chunk_res && chunk_res.value() != nullptr) ? chunk_res.value() : nullptr;
                }
                const std::size_t idx = cell_idx(lx, ly, lz);
                if (cached_chunk != nullptr) {
                    initial[idx] = cached_chunk->get_block(
                        block_local_in_section(wx), wy, block_local_in_section(wz));
                    if (session.is_chunk_editable(*cached_chunk) &&
                        wy >= session.min_valid_y() && wy <= session.max_valid_y()) {
                        chunk_writable[idx] = 1;
                    }
                }
            }
        }
    }

    const auto& interner = session.block_interner();
    std::vector<RuntimeStateId> cur = initial;
    std::vector<RuntimeStateId> next = cur;

    for (int iter = 0; iter < iters; ++iter) {
        next = cur;
        for (int ly = 1; ly < dim - 1; ++ly) {
            const std::int32_t wy = base_y + ly;
            const double dy = static_cast<double>(wy - center.y);
            for (int lz = 1; lz < dim - 1; ++lz) {
                const std::int32_t wz = base_z + lz;
                const double dz = static_cast<double>(wz - center.z);
                for (int lx = 1; lx < dim - 1; ++lx) {
                    const std::int32_t wx = base_x + lx;
                    const double dx = static_cast<double>(wx - center.x);
                    if (dx * dx + dy * dy + dz * dz > r_sq) {
                        continue;
                    }
                    const std::size_t idx = cell_idx(lx, ly, lz);
                    if (!chunk_writable[idx] || !clip.contains(BlockPos{wx, wy, wz})) {
                        continue;
                    }

                    const RuntimeStateId self_sid = cur[idx];
                    if (!passes_block_mask(interner, self_sid, mask)) {
                        continue;
                    }

                    int solid_count = 0;
                    std::array<RuntimeStateId, 26> n_ids{};
                    std::array<int, 26> n_counts{};
                    int unique_n = 0;

                    for (int oy = -1; oy <= 1; ++oy) {
                        for (int oz = -1; oz <= 1; ++oz) {
                            for (int ox = -1; ox <= 1; ++ox) {
                                if (ox == 0 && oy == 0 && oz == 0) {
                                    continue;
                                }
                                const RuntimeStateId nsid = cur[cell_idx(lx + ox, ly + oy, lz + oz)];
                                if (is_air_id(interner, nsid)) {
                                    continue;
                                }
                                ++solid_count;
                                bool found = false;
                                for (int k = 0; k < unique_n; ++k) {
                                    if (n_ids[static_cast<std::size_t>(k)] == nsid) {
                                        ++n_counts[static_cast<std::size_t>(k)];
                                        found = true;
                                        break;
                                    }
                                }
                                if (!found && unique_n < 26) {
                                    n_ids[static_cast<std::size_t>(unique_n)] = nsid;
                                    n_counts[static_cast<std::size_t>(unique_n)] = 1;
                                    ++unique_n;
                                }
                            }
                        }
                    }

                    const bool self_air = is_air_id(interner, self_sid);
                    if (self_air) {
                        if (!mask.only_non_air && solid_count >= 14 && unique_n > 0) {
                            int best_k = 0;
                            for (int k = 1; k < unique_n; ++k) {
                                if (n_counts[static_cast<std::size_t>(k)] >
                                    n_counts[static_cast<std::size_t>(best_k)]) {
                                    best_k = k;
                                }
                            }
                            next[idx] = n_ids[static_cast<std::size_t>(best_k)];
                        }
                    } else {
                        if (!mask.only_air && solid_count <= 11) {
                            next[idx] = kAirStateId;
                        }
                    }
                }
            }
        }
        cur.swap(next);
    }

    const bool auto_tx = !session.has_active_transaction();
    if (auto_tx) {
        session.begin_transaction("Brush Smooth");
    }

    BrushResult result{};
    std::set<ChunkPos> touched_chunks;

    const std::int32_t wx_min = base_x + 1;
    const std::int32_t wx_max = base_x + dim - 2;
    const std::int32_t wz_min = base_z + 1;
    const std::int32_t wz_max = base_z + dim - 2;
    const std::int32_t cx0 = block_to_chunk(wx_min);
    const std::int32_t cx1 = block_to_chunk(wx_max);
    const std::int32_t cz0 = block_to_chunk(wz_min);
    const std::int32_t cz1 = block_to_chunk(wz_max);

    for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
        const std::int32_t z_lo = std::max(wz_min, cz * 16);
        const std::int32_t z_hi = std::min(wz_max, cz * 16 + 15);
        for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
            const std::int32_t x_lo = std::max(wx_min, cx * 16);
            const std::int32_t x_hi = std::min(wx_max, cx * 16 + 15);
            const ChunkPos cpos{cx, cz};

            auto chunk_res = session.get_chunk_shared(cpos);
            if (!chunk_res || !chunk_res.value() || !session.is_chunk_editable(*chunk_res.value())) {
                continue;
            }
            std::shared_ptr<ChunkData> orig_chunk = std::move(chunk_res.value());
            std::shared_ptr<ChunkData> writable_chunk;

            for (int ly = 1; ly < dim - 1; ++ly) {
                const std::int32_t wy = base_y + ly;
                if (wy < session.min_valid_y() || wy > session.max_valid_y()) {
                    continue;
                }
                for (std::int32_t wz = z_lo; wz <= z_hi; ++wz) {
                    const int lz_grid = static_cast<int>(wz - base_z);
                    const int clz = block_local_in_section(wz);
                    for (std::int32_t wx = x_lo; wx <= x_hi; ++wx) {
                        const int lx_grid = static_cast<int>(wx - base_x);
                        const std::size_t idx = cell_idx(lx_grid, ly, lz_grid);
                        if (!chunk_writable[idx] || cur[idx] == initial[idx]) {
                            continue;
                        }
                        const int clx = block_local_in_section(wx);
                        const ChunkData& view = writable_chunk ? *writable_chunk : *orig_chunk;
                        if (view.get_block(clx, wy, clz) == cur[idx]) {
                            continue;
                        }
                        if (!writable_chunk) {
                            session.record_chunk_for_transaction(cpos, *orig_chunk);
                            writable_chunk = std::make_shared<ChunkData>(*orig_chunk);
                        }
                        const BlockPos pos{wx, wy, wz};
                        writable_chunk->set_block(clx, wy, clz, cur[idx]);
                        if (writable_chunk->remove_block_entity_at(pos)) {
                            ++result.stats.block_entities_removed;
                        }
                        ++result.stats.blocks_changed;
                        expand_dirty(result, pos);
                    }
                }
            }

            if (writable_chunk) {
                writable_chunk->compact_palettes();
                session.publish_mutated_chunk(cpos, std::move(writable_chunk));
                touched_chunks.insert(cpos);
            }
        }
    }

    result.stats.chunks_touched = touched_chunks.size();
    if (auto_tx) {
        session.commit_transaction();
    }
    return result;
}

io::Result<BrushResult> apply_biome_brush(
    WorldSession& session,
    BlockPos center,
    int radius,
    BiomeId target_biome,
    bool full_column,
    std::int32_t col_min_y,
    std::int32_t col_max_y,
    const BrushMask& mask) {
    if (session.is_read_only()) {
        return io::make_error("Cannot apply biome brush in read-only mode");
    }

    const int r = std::clamp(radius, 0, 64);
    const double r_sq = (static_cast<double>(r) + 0.35) * (static_cast<double>(r) + 0.35);
    const NormalizedClip clip = make_clip(mask);

    std::int32_t x0 = center.x - r;
    std::int32_t x1 = center.x + r;
    std::int32_t z0 = center.z - r;
    std::int32_t z1 = center.z + r;
    std::int32_t y0 = std::max(full_column ? std::min(col_min_y, col_max_y) : (center.y - r), session.min_valid_y());
    std::int32_t y1 = std::min(full_column ? std::max(col_min_y, col_max_y) : (center.y + r), session.max_valid_y());
    if (y0 > y1) {
        return BrushResult{};
    }

    if (clip.enabled) {
        x0 = std::max(x0, clip.lo.x);
        x1 = std::min(x1, clip.hi.x);
        y0 = std::max(y0, clip.lo.y);
        y1 = std::min(y1, clip.hi.y);
        z0 = std::max(z0, clip.lo.z);
        z1 = std::min(z1, clip.hi.z);
        if (x0 > x1 || y0 > y1 || z0 > z1) {
            return BrushResult{};
        }
    }

    const bool auto_tx = !session.has_active_transaction();
    if (auto_tx) {
        session.begin_transaction("Brush Biome");
    }

    BrushResult result{};
    std::set<ChunkPos> touched_chunks;

    const std::int32_t cx0 = block_to_chunk(x0);
    const std::int32_t cx1 = block_to_chunk(x1);
    const std::int32_t cz0 = block_to_chunk(z0);
    const std::int32_t cz1 = block_to_chunk(z1);

    for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
        const std::int32_t wz_lo = std::max(z0, cz * 16);
        const std::int32_t wz_hi = std::min(z1, cz * 16 + 15);
        for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
            const std::int32_t wx_lo = std::max(x0, cx * 16);
            const std::int32_t wx_hi = std::min(x1, cx * 16 + 15);
            const ChunkPos cpos{cx, cz};

            auto chunk_res = session.get_chunk_shared(cpos);
            if (!chunk_res) {
                ++result.stats.chunks_skipped_errors;
                if (result.stats.first_chunk_error.empty()) {
                    result.stats.first_chunk_error = chunk_res.error().message;
                }
                continue;
            }
            std::shared_ptr<ChunkData> orig_chunk = std::move(chunk_res.value());
            if (!orig_chunk || !session.is_chunk_editable(*orig_chunk)) {
                continue;
            }

            std::shared_ptr<ChunkData> writable_chunk;
            for (std::int32_t z = wz_lo; z <= wz_hi; ++z) {
                const double dz = static_cast<double>(z - center.z);
                const int lz = block_local_in_section(z);
                for (std::int32_t x = wx_lo; x <= wx_hi; ++x) {
                    const double dx = static_cast<double>(x - center.x);
                    if (full_column && (dx * dx + dz * dz > r_sq)) {
                        continue;
                    }
                    const int lx = block_local_in_section(x);
                    for (std::int32_t y = y0; y <= y1; ++y) {
                        if (!full_column) {
                            const double dy = static_cast<double>(y - center.y);
                            if (dx * dx + dy * dy + dz * dz > r_sq) {
                                continue;
                            }
                        }
                        const ChunkData& cur_view = writable_chunk ? *writable_chunk : *orig_chunk;
                        if (cur_view.get_biome(lx, y, lz) == target_biome) {
                            continue;
                        }
                        if (!writable_chunk) {
                            session.record_chunk_for_transaction(cpos, *orig_chunk);
                            writable_chunk = std::make_shared<ChunkData>(*orig_chunk);
                        }
                        const BlockPos pos{x, y, z};
                        writable_chunk->set_biome(lx, y, lz, target_biome);
                        ++result.stats.blocks_changed;
                        expand_dirty(result, pos);
                    }
                }
            }

            if (writable_chunk) {
                writable_chunk->compact_palettes();
                session.publish_mutated_chunk(cpos, std::move(writable_chunk));
                touched_chunks.insert(cpos);
            }
        }
    }

    result.stats.chunks_touched = touched_chunks.size();
    if (auto_tx) {
        session.commit_transaction();
    }
    return result;
}

} // namespace mmep::world
