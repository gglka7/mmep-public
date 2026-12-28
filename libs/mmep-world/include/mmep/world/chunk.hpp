// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once
#include "mmep/io/result.hpp"
#include "mmep/nbt/tag.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/chunk_section.hpp"
#include "mmep/world/coords.hpp"
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace mmep::world {

inline constexpr std::int32_t kMinFlatteningDataVersion = 1451;    // Minecraft 1.13 (17w47a)
inline constexpr std::int32_t kMin3DBiomeDataVersion = 2203;       // Minecraft 1.15 (19w36a)
inline constexpr std::int32_t kMinPaddedLongsDataVersion = 2529;   // Minecraft 1.16 (20w17a)
inline constexpr std::int32_t kMinTier1DataVersion = 2825;         // Minecraft 1.18 (21w37a)
inline constexpr std::int32_t kMinPerBlockBiomeDataVersion = 5119; // Minecraft 26.4-snapshot-1+ 16x16x16 per-block biomes
inline constexpr std::int32_t kMaxVerifiedDataVersion = 5200;

enum class ChunkStorageFormat : std::uint8_t {
    Modern118Plus      = 0, // 1.18+: root sections, padded longs, paletted biomes
    Anvil116To117      = 1, // 1.16 - 1.17.1: Level wrapper, padded BlockStates, IntArray Biomes
    Anvil113To115      = 2, // 1.13 - 1.15.2: Level wrapper, spanning unpadded BlockStates, IntArray Biomes
    AnvilPreFlattening = 3, // 1.2 - 1.12.2: Level wrapper, Blocks/Add/Data nibbles, ByteArray Biomes
};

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

// Lightweight parsed world entity (loaded read-only from entities/r.X.Z.mca in 1.17+ or chunk Entities in <=1.16)
// for 3D rendering and GLB/OBJ export (paintings, item frames, boats, armor stands, minecarts).
struct WorldEntity {
    std::string id;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    float yaw_deg = 0.0f;
    float pitch_deg = 0.0f;
    bool has_tile_pos = false;
    BlockPos tile_pos{0, 0, 0};
    // Normalized 3D facing: 0=Down, 1=Up, 2=North(-Z), 3=South(+Z), 4=West(-X), 5=East(+X), -1=unset
    int facing = -1;
    std::string variant;       // Painting motif/variant or Boat wood type
    std::string item_id;       // Displayed item inside ItemFrame / GlowItemFrame
    int item_rotation = 0;     // ItemFrame rotation 0..7
    bool invisible = false;
    bool show_arms = false;    // ArmorStand ShowArms
    bool no_base_plate = false;// ArmorStand NoBasePlate
    bool is_small = false;     // ArmorStand Small
    bool show_bottom = true;   // EndCrystal ShowBottom (true by default in vanilla)
    std::int8_t color = -1;    // Shulker Color dye id 0..15 (-1 = default uncolored purple)
    int attach_face = 0;       // Shulker AttachFace (0=Down..5=East)
    std::string custom_name;   // Optional entity CustomName
    bool is_living_mob = false;// True for other LivingEntity mobs (renders compact 3D mob marker)

    // Display Entities (MC 1.19.4-26.4+: minecraft:block_display & minecraft:item_display)
    bool has_display_data = false;
    BlockState display_block_state{};
    std::array<float, 16> display_matrix = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    }; // Row-major 4x4 transformation (T * L * S * R or raw 16-float matrix)
    std::string display_billboard;      // fixed / vertical / horizontal / center
    std::string display_item_transform; // none / ground / fixed / gui / head / ...
};

struct ChunkData {
    ChunkPos pos;
    std::int32_t data_version = 0;
    std::int32_t y_pos = -4;
    std::uint8_t source_compression_id = 2;
    ChunkStorageFormat storage_format = ChunkStorageFormat::Modern118Plus;
    PaletteSchema palette_schema = PaletteSchema::LegacyNameProperties;
    BiomeResolution default_biome_resolution = BiomeResolution::Grid4x4x4;
    bool has_data_version = true;
    bool legacy_biomes_3d = false; // true for 1.15-1.17 IntArray(1024), false for 2D(256)

    bool dirty = false;
    bool biomes_modified = false;         // Tracks explicit biome edits (preserves lossless legacy Level.Biomes when false)
    bool read_only_warning = false;
    bool oversized_nbt_skipped = false;   // Book-ban / NBT-bomb chunk loaded geometry-only (protected from overwrites)
    bool light_invalidation_only = false; // Neighbor chunk touched only to reset lighting cache
    std::uint8_t border_dirty_mask = 0;   // Bitmask of kChunkBorder* edges modified
    std::uint64_t edit_revision = 0;      // Monotonic per-chunk mutation counter (for incremental autosave)
    std::string status;                   // Raw NBT Status/status (e.g., "minecraft:full")

    std::map<std::int8_t, std::shared_ptr<const ChunkSection>> sections;
    std::vector<RawBlockEntity> block_entities;
    std::vector<WorldEntity> entities;    // Read-only parsed entities for 3D rendering & export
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

    void compact_palettes();

    [[nodiscard]] std::size_t approximate_memory_bytes() const noexcept;
};

[[nodiscard]] std::vector<WorldEntity> parse_entities_nbt_list(
    const nbt::NbtList& list,
    std::int32_t data_version = 4189);

[[nodiscard]] io::Result<ChunkData> decode_chunk_nbt(
    const nbt::NamedTag& root,
    BlockStateInterner& block_interner,
    BiomeInterner& biome_interner,
    std::uint8_t source_compression_id = 2,
    const std::unordered_map<std::uint16_t, std::string>* fml_block_ids = nullptr);

[[nodiscard]] io::Result<nbt::NamedTag> encode_chunk_nbt(
    const ChunkData& chunk,
    const BlockStateInterner& block_interner,
    const BiomeInterner& biome_interner,
    const std::unordered_map<std::uint16_t, std::string>* fml_block_ids = nullptr,
    bool force_light_invalidation = false);

} // namespace mmep::world
