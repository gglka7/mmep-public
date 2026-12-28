// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/nbt/tag.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/world_session.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::world {

struct ClipboardBlockEntity {
    BlockPos local_pos{0, 0, 0};
    std::string id;
    nbt::NbtCompound data; // Extra NBT tags excluding x/y/z/id/Id/Pos
};

struct VoxelClipboard {
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t length = 0;

    // Local compact palette: index 0 is always minecraft:air
    std::vector<BlockState> palette;
    // Block indices in Sponge order: (y * length + z) * width + x
    std::vector<std::uint32_t> blocks;

    // Optional biome data (same Sponge order if non-empty)
    std::vector<std::string> biome_palette;
    std::vector<std::uint32_t> biomes;

    std::vector<ClipboardBlockEntity> block_entities;

    std::string name;
    std::int32_t data_version = 3465;
    BlockPos source_offset{0, 0, 0};

    [[nodiscard]] std::size_t volume() const noexcept {
        if (width <= 0 || height <= 0 || length <= 0) {
            return 0;
        }
        const auto w = static_cast<std::size_t>(width);
        const auto h = static_cast<std::size_t>(height);
        const auto l = static_cast<std::size_t>(length);
        constexpr std::size_t kMaxSize = std::numeric_limits<std::size_t>::max();
        if (w > kMaxSize / h) {
            return 0;
        }
        const std::size_t wh = w * h;
        if (wh > kMaxSize / l) {
            return 0;
        }
        return wh * l;
    }

    [[nodiscard]] bool has_valid_storage() const noexcept {
        const std::size_t vol = volume();
        return vol > 0 && blocks.size() >= vol;
    }

    [[nodiscard]] bool empty() const noexcept {
        return !has_valid_storage();
    }

    [[nodiscard]] std::size_t index(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept {
        return (static_cast<std::size_t>(y) * static_cast<std::size_t>(length) +
                static_cast<std::size_t>(z)) *
                   static_cast<std::size_t>(width) +
               static_cast<std::size_t>(x);
    }

    [[nodiscard]] const BlockState& block_at(std::int32_t x, std::int32_t y, std::int32_t z) const;
    [[nodiscard]] std::size_t non_air_count() const noexcept;

    [[nodiscard]] VoxelClipboard rotated_y_90(int quarter_turns_cw) const;
    [[nodiscard]] VoxelClipboard flipped(bool flip_x, bool flip_z) const;

    void rotate_y_90(int quarter_turns_cw);
    void flip(bool flip_x, bool flip_z);
    // Trims outer completely empty (air-only) layers on all 6 faces, updating source_offset and BE coords.
    // Returns true if bounds were tightened; no-op if empty or already tight.
    bool trim_empty_bounds();
};

// Parses a Minecraft / Sponge blockstate string like "minecraft:oak_stairs[facing=north,half=top]".
[[nodiscard]] io::Result<BlockState> parse_blockstate_string(std::string_view text);

// Rotates directional blockstate properties clockwise around +Y (looking down from +Y: N -> E -> S -> W).
[[nodiscard]] BlockState transform_block_state_rotate_y_90(
    const BlockState& state,
    int quarter_turns_cw);

// Mirrors directional blockstate properties along X (East <-> West) and/or Z (North <-> South).
[[nodiscard]] BlockState transform_block_state_flip(
    const BlockState& state,
    bool flip_x,
    bool flip_z);

struct PasteOptions {
    bool skip_air = true;
    bool include_block_entities = true;
    bool paste_biomes = false;
    bool record_undo = true;
    bool skip_missing_chunks = true;
};

struct PasteStats {
    std::size_t blocks_pasted = 0;
    std::size_t blocks_clipped_y = 0;
    std::size_t block_entities_pasted = 0;
    std::size_t chunks_touched = 0;
    std::size_t chunks_skipped = 0;
    bool has_dirty_bounds = false;
    BlockPos dirty_min{0, 0, 0};
    BlockPos dirty_max{0, 0, 0};
};

[[nodiscard]] io::Result<VoxelClipboard> copy_box_from_session(
    WorldSession& session,
    BlockPos min_pos,
    BlockPos max_pos,
    bool include_biomes = false,
    bool include_block_entities = true);

[[nodiscard]] io::Result<VoxelClipboard> cut_box_from_session(
    WorldSession& session,
    BlockPos min_pos,
    BlockPos max_pos,
    bool include_biomes = false,
    bool include_block_entities = true);

[[nodiscard]] io::Result<PasteStats> paste_clipboard_into_session(
    WorldSession& session,
    const VoxelClipboard& clip,
    BlockPos anchor,
    const PasteOptions& opts = {});

// Materializes a VoxelClipboard (e.g., imported .litematic / .schem / .nbt) as a clean standalone
// Minecraft Java void world (level.dat + region/*.mca) so it can be opened, viewed, edited, and
// exported directly without requiring an existing Minecraft save. Returns non-empty chunk count.
[[nodiscard]] io::Result<std::size_t> write_clipboard_as_temp_world(
    const VoxelClipboard& clip,
    const std::filesystem::path& world_dir,
    BlockPos anchor = {0, 0, 0});

} // namespace mmep::world
