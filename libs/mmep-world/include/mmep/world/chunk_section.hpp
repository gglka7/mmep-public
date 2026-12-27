// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once
#include "mmep/nbt/tag.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/coords.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace mmep::world {

enum class BiomeResolution : std::uint8_t {
    Grid4x4x4 = 0,       // 1.18 - 26.3 (64 entries)
    PerBlock16x16x16 = 1 // 26.4+       (4096 entries)
};

class ChunkSection {
public:
    static constexpr std::size_t kBlockCount = 4096;
    static constexpr std::size_t kBiome4x4x4Count = 64;

    ChunkSection();
    [[nodiscard]] std::shared_ptr<ChunkSection> clone_mutable() const;

    [[nodiscard]] bool has_block_states() const noexcept { return has_block_states_; }
    void set_has_block_states(bool v) noexcept { has_block_states_ = v; }
    [[nodiscard]] bool is_uniform_blocks() const noexcept { return block_palette_.size() <= 1; }

    [[nodiscard]] RuntimeStateId get_block(int lx, int ly, int lz) const noexcept;
    void set_block(int lx, int ly, int lz, RuntimeStateId state);
    void fill_blocks(RuntimeStateId state);
    void load_blocks_from_palette(std::vector<RuntimeStateId> palette, const std::vector<std::uint16_t>& indices);
    [[nodiscard]] const std::vector<RuntimeStateId>& block_palette() const noexcept { return block_palette_; }
    [[nodiscard]] std::vector<std::uint16_t> export_block_indices() const;

    [[nodiscard]] bool has_biomes() const noexcept { return has_biomes_; }
    void set_has_biomes(bool v) noexcept { has_biomes_ = v; }
    [[nodiscard]] BiomeResolution biome_resolution() const noexcept { return biome_res_; }

    [[nodiscard]] BiomeId get_biome(int lx, int ly, int lz) const noexcept;
    void set_biome(int lx, int ly, int lz, BiomeId biome);
    void fill_biomes(BiomeId biome, BiomeResolution res);
    void load_biomes_from_palette(BiomeResolution res, std::vector<BiomeId> palette, const std::vector<std::uint16_t>& indices);
    [[nodiscard]] const std::vector<BiomeId>& biome_palette() const noexcept { return biome_palette_; }
    [[nodiscard]] std::vector<std::uint16_t> export_biome_indices() const;

    // Removes unreferenced palette entries, collapses uniform sections, and narrows 16-bit -> 8-bit indices when <= 256.
    void compact_block_palette();
    void compact_biome_palette();

    [[nodiscard]] nbt::NbtCompound& passthrough_nbt() noexcept { return passthrough_nbt_; }
    [[nodiscard]] const nbt::NbtCompound& passthrough_nbt() const noexcept { return passthrough_nbt_; }
    [[nodiscard]] std::size_t approximate_memory_bytes() const noexcept;

private:
    std::uint16_t find_or_add_block_palette(RuntimeStateId state);
    std::uint16_t find_or_add_biome_palette(BiomeId biome);
    void materialize_block_storage();
    void materialize_biome_storage();

    bool has_block_states_ = true;
    std::vector<RuntimeStateId> block_palette_{kAirStateId};
    std::vector<std::uint8_t> block_indices8_;
    std::vector<std::uint16_t> block_indices16_;

    bool has_biomes_ = true;
    BiomeResolution biome_res_ = BiomeResolution::Grid4x4x4;
    std::vector<BiomeId> biome_palette_{kDefaultBiomeId};
    std::vector<std::uint8_t> biome_indices8_;
    std::vector<std::uint16_t> biome_indices16_;

    nbt::NbtCompound passthrough_nbt_;
};

} // namespace mmep::world
