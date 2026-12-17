// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once
#include "mmep/io/result.hpp"
#include "mmep/nbt/tag.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/chunk_section.hpp"
#include "mmep/world/coords.hpp"
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace mmep::world {

inline constexpr std::int32_t kMinTier1DataVersion = 2825;
inline constexpr std::int32_t kMinPerBlockBiomeDataVersion = 5136; // Minecraft 26.4 16x16x16 per-block biomes
inline constexpr std::int32_t kMaxVerifiedDataVersion = 5200;

inline constexpr std::uint8_t kChunkBorderWest  = 1U << 0U; // lx == 0  (neighbor cx - 1)
inline constexpr std::uint8_t kChunkBorderEast  = 1U << 1U; // lx == 15 (neighbor cx + 1)
inline constexpr std::uint8_t kChunkBorderNorth = 1U << 2U; // lz == 0  (neighbor cz - 1)
inline constexpr std::uint8_t kChunkBorderSouth = 1U << 3U; // lz == 15 (neighbor cz + 1)

enum class PaletteSchema : std::uint8_t {
    LegacyNameProperties = 0, // 1.18 - 26.2: { Name, Properties }
    ModernIdProperties   = 1, // 26.3-s7+:    { id, properties } or compact string
};

struct RawBlockEntity {
    BlockPos pos;
    std::string id;
    std::vector<std::uint8_t> raw_nbt;
};

struct ChunkData {
    ChunkPos pos;
    std::int32_t data_version = 0;
    std::int32_t y_pos = -4;
    std::uint8_t source_compression_id = 2;
    PaletteSchema palette_schema = PaletteSchema::LegacyNameProperties;
    BiomeResolution default_biome_resolution = BiomeResolution::Grid4x4x4;

    bool dirty = false;
    bool read_only_warning = false;
    bool oversized_nbt_skipped = false;   // Book-ban / NBT-bomb chunk loaded geometry-only (protected from overwrites)
    bool light_invalidation_only = false; // Neighbor chunk touched only to reset lighting cache
    std::uint8_t border_dirty_mask = 0;   // Bitmask of kChunkBorder* edges modified
    std::uint64_t edit_revision = 0;      // Monotonic per-chunk mutation counter (for incremental autosave)
    std::string status;                   // Raw NBT Status/status (e.g., "minecraft:full")

    std::map<std::int8_t, std::shared_ptr<const ChunkSection>> sections;
    std::vector<RawBlockEntity> block_entities;
    nbt::NbtCompound passthrough_root;

    [[nodiscard]] bool is_proto_chunk() const noexcept {
        return !status.empty() && status != "minecraft:full" && status != "full";
    }

    [[nodiscard]] RuntimeStateId get_block(int lx, int world_y, int lz) const noexcept;
    void set_block(int lx, int world_y, int lz, RuntimeStateId state);
    [[nodiscard]] BiomeId get_biome(int lx, int world_y, int lz) const noexcept;
    void set_biome(int lx, int world_y, int lz, BiomeId biome);
    bool remove_block_entity_at(BlockPos pos);
    std::size_t remove_scheduled_ticks_at(BlockPos pos);
    std::size_t remove_scheduled_ticks_in_box(BlockPos min_pos, BlockPos max_pos);

    // Fast single-clone-per-section bulk operations (thread-safe on disjoint ChunkData instances)
    struct LocalEditResult {
        std::size_t blocks_changed = 0;
        std::size_t block_entities_removed = 0;
    };
    LocalEditResult fill_local_box(
        int lx0,
        int lx1,
        std::int32_t y0,
        std::int32_t y1,
        int lz0,
        int lz1,
        RuntimeStateId state);
    LocalEditResult replace_local_box(
        int lx0,
        int lx1,
        std::int32_t y0,
        std::int32_t y1,
        int lz0,
        int lz1,
        const std::function<bool(RuntimeStateId)>& match_pred,
        RuntimeStateId to_state);
    std::size_t fill_biome_local_box(
        int lx0,
        int lx1,
        std::int32_t y0,
        std::int32_t y1,
        int lz0,
        int lz1,
        BiomeId biome);

    [[nodiscard]] std::size_t approximate_memory_bytes() const noexcept;
};

[[nodiscard]] io::Result<ChunkData> decode_chunk_nbt(
    const nbt::NamedTag& root,
    BlockStateInterner& block_interner,
    BiomeInterner& biome_interner,
    std::uint8_t source_compression_id = 2);

[[nodiscard]] io::Result<nbt::NamedTag> encode_chunk_nbt(
    const ChunkData& chunk,
    const BlockStateInterner& block_interner,
    const BiomeInterner& biome_interner);

} // namespace mmep::world
