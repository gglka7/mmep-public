// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/coords.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace mmep::world {

class WorldSession;

struct BlockLayerDelta {
    RuntimeStateId base_state = kAirStateId;
    RuntimeStateId layer_state = kAirStateId;
};

struct EditLayer {
    std::uint64_t id = 0;
    std::string name;
    bool visible = true;
    bool locked = false;
    bool has_clip_box = false;
    BlockPos clip_min{0, 0, 0};
    BlockPos clip_max{0, 0, 0};
    std::map<BlockPos, BlockLayerDelta> deltas;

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
    [[nodiscard]] bool can_edit_pos(BlockPos pos, std::string* reason = nullptr) const;
    void record_active_edit(BlockPos pos, RuntimeStateId before_state, RuntimeStateId after_state);

    [[nodiscard]] io::Result<std::vector<ChunkPos>> set_layer_visible(
        WorldSession& session,
        std::uint64_t id,
        bool visible);

    [[nodiscard]] bool flatten_layer(std::uint64_t id);

    [[nodiscard]] io::Result<std::vector<ChunkPos>> delete_layer(
        WorldSession& session,
        std::uint64_t id);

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
