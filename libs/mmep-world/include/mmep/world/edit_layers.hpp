// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/coords.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mmep::world {

class WorldSession;

struct BlockLayerDelta {
    RuntimeStateId base_state = kAirStateId;
    RuntimeStateId layer_state = kAirStateId;
};

// Packs chunk-local (lx: 0..15, lz: 0..15, world_y: -32768..32767) into 24 bits of a uint32_t.
[[nodiscard]] inline std::uint32_t pack_layer_local_pos(int lx, std::int32_t world_y, int lz) noexcept {
    const std::uint32_t uy = static_cast<std::uint32_t>(world_y + 32768) & 0xFFFFU;
    return (static_cast<std::uint32_t>(lx & 15) << 20U) |
           (static_cast<std::uint32_t>(lz & 15) << 16U) |
           uy;
}

[[nodiscard]] inline BlockPos unpack_layer_local_pos(ChunkPos cpos, std::uint32_t packed) noexcept {
    const int lx = static_cast<int>((packed >> 20U) & 15U);
    const int lz = static_cast<int>((packed >> 16U) & 15U);
    const std::int32_t wy = static_cast<std::int32_t>(packed & 0xFFFFU) - 32768;
    return BlockPos{cpos.x * 16 + lx, wy, cpos.z * 16 + lz};
}

struct EditLayer {
    static constexpr std::size_t kDefaultMaxDeltas = 2'000'000ULL;

    std::uint64_t id = 0;
    std::string name;
    bool visible = true;
    bool locked = false;
    bool has_clip_box = false;
    bool hit_delta_limit = false;
    BlockPos clip_min{0, 0, 0};
    BlockPos clip_max{0, 0, 0};

    // Chunk-sparse delta storage: grouped by ChunkPos with 32-bit packed local coordinates
    std::map<ChunkPos, std::unordered_map<std::uint32_t, BlockLayerDelta>> chunk_deltas;
    std::size_t total_delta_count = 0;

    [[nodiscard]] bool empty() const noexcept { return total_delta_count == 0; }
    [[nodiscard]] std::size_t delta_count() const noexcept { return total_delta_count; }
    [[nodiscard]] std::size_t chunk_count() const noexcept { return chunk_deltas.size(); }
    [[nodiscard]] std::size_t approximate_memory_bytes() const noexcept {
        std::size_t bytes = sizeof(EditLayer) + chunk_deltas.size() * 64ULL;
        for (const auto& [cp, m] : chunk_deltas) {
            (void)cp;
            bytes += m.size() * 24ULL + m.bucket_count() * sizeof(void*);
        }
        return bytes;
    }

    [[nodiscard]] const BlockLayerDelta* find_delta(BlockPos pos) const noexcept {
        const ChunkPos cp{block_to_chunk(pos.x), block_to_chunk(pos.z)};
        const auto cit = chunk_deltas.find(cp);
        if (cit == chunk_deltas.end()) {
            return nullptr;
        }
        const std::uint32_t key = pack_layer_local_pos(
            block_local_in_section(pos.x), pos.y, block_local_in_section(pos.z));
        const auto dit = cit->second.find(key);
        return (dit != cit->second.end()) ? &dit->second : nullptr;
    }

    [[nodiscard]] BlockLayerDelta* find_delta_mut(BlockPos pos) noexcept {
        const ChunkPos cp{block_to_chunk(pos.x), block_to_chunk(pos.z)};
        const auto cit = chunk_deltas.find(cp);
        if (cit == chunk_deltas.end()) {
            return nullptr;
        }
        const std::uint32_t key = pack_layer_local_pos(
            block_local_in_section(pos.x), pos.y, block_local_in_section(pos.z));
        const auto dit = cit->second.find(key);
        return (dit != cit->second.end()) ? &dit->second : nullptr;
    }

    [[nodiscard]] bool allows_pos(BlockPos p) const noexcept {
        if (!has_clip_box) {
            return true;
        }
        const std::int32_t x0 = clip_min.x < clip_max.x ? clip_min.x : clip_max.x;
        const std::int32_t x1 = clip_min.x < clip_max.x ? clip_max.x : clip_min.x;
        const std::int32_t y0 = clip_min.y < clip_max.y ? clip_min.y : clip_max.y;
        const std::int32_t y1 = clip_min.y < clip_max.y ? clip_max.y : clip_min.y;
        const std::int32_t z0 = clip_min.z < clip_max.z ? clip_min.z : clip_max.z;
        const std::int32_t z1 = clip_min.z < clip_max.z ? clip_max.z : clip_min.z;
        return p.x >= x0 && p.x <= x1 && p.y >= y0 && p.y <= y1 && p.z >= z0 && p.z <= z1;
    }
};

// Non-destructive Photoshop-style user edit layer stack over a WorldSession.
// active_layer_id == 0 means edits go directly to the base world.
class EditLayerStack {
public:
    [[nodiscard]] std::uint64_t active_layer_id() const noexcept { return active_layer_id_; }
    void set_active_layer(std::uint64_t id) noexcept;

    [[nodiscard]] const std::vector<EditLayer>& layers() const noexcept { return layers_; }
    [[nodiscard]] EditLayer* active_layer() noexcept;
    [[nodiscard]] const EditLayer* active_layer() const noexcept;
    [[nodiscard]] EditLayer* find_layer(std::uint64_t id) noexcept;
    [[nodiscard]] const EditLayer* find_layer(std::uint64_t id) const noexcept;

    std::uint64_t create_layer(std::string name);
    bool rename_layer(std::uint64_t id, std::string new_name);
    [[nodiscard]] std::optional<std::pair<BlockPos, BlockPos>> layer_bounds(std::uint64_t id) const noexcept;
    [[nodiscard]] bool can_edit_pos(BlockPos pos, std::string* reason = nullptr) const;
    void record_active_edit(BlockPos pos, RuntimeStateId before_state, RuntimeStateId after_state);

    [[nodiscard]] io::Result<std::vector<ChunkPos>> set_layer_visible(
        WorldSession& session,
        std::uint64_t id,
        bool visible);

    // Moves layer in stack order (delta > 0 moves closer to top/front; delta < 0 moves closer to base).
    // Recomputes overlapping visible blocks in WorldSession cleanly.
    [[nodiscard]] io::Result<std::vector<ChunkPos>> move_layer(
        WorldSession& session,
        std::uint64_t id,
        int delta);

    // Clears all block edits recorded in this layer while keeping the layer in the stack.
    [[nodiscard]] io::Result<std::vector<ChunkPos>> clear_layer(
        WorldSession& session,
        std::uint64_t id);

    // Merges this layer down into the layer immediately below it (or flattens into base if lowest).
    [[nodiscard]] bool merge_down(std::uint64_t id);
    [[nodiscard]] io::Result<std::vector<ChunkPos>> merge_down(
        WorldSession& session,
        std::uint64_t id);

    [[nodiscard]] bool flatten_layer(std::uint64_t id);
    void flatten_all() noexcept;

    [[nodiscard]] io::Result<std::vector<ChunkPos>> delete_layer(
        WorldSession& session,
        std::uint64_t id);

    // Restores a previously serialized layer (for .mmep v2 session restore).
    void restore_layer(EditLayer layer, bool make_active = false);

    void clear() noexcept;

private:
    [[nodiscard]] RuntimeStateId compute_effective_state(
        BlockPos pos,
        RuntimeStateId original_base) const noexcept;

    std::vector<EditLayer> layers_;
    std::uint64_t next_id_ = 1;
    std::uint64_t active_layer_id_ = 0; // 0 = Base World
};

} // namespace mmep::world
