// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once
#include <cstdint>

namespace mmep::world {

struct BlockPos {
    std::int32_t x = 0, y = 0, z = 0;
    [[nodiscard]] friend bool operator==(const BlockPos&, const BlockPos&) noexcept = default;
    [[nodiscard]] friend auto operator<=>(const BlockPos&, const BlockPos&) noexcept = default;
};

struct ChunkPos {
    std::int32_t x = 0, z = 0;
    [[nodiscard]] friend bool operator==(const ChunkPos&, const ChunkPos&) noexcept = default;
    [[nodiscard]] friend auto operator<=>(const ChunkPos&, const ChunkPos&) noexcept = default;
};

struct RegionPos {
    std::int32_t x = 0, z = 0;
    [[nodiscard]] friend bool operator==(const RegionPos&, const RegionPos&) noexcept = default;
    [[nodiscard]] friend auto operator<=>(const RegionPos&, const RegionPos&) noexcept = default;
};

[[nodiscard]] constexpr std::int32_t block_to_chunk(std::int32_t c) noexcept { return c >> 4; }
[[nodiscard]] constexpr std::int32_t block_to_section_y(std::int32_t y) noexcept { return y >> 4; }
[[nodiscard]] constexpr std::int32_t chunk_to_region(std::int32_t c) noexcept { return c >> 5; }
[[nodiscard]] constexpr int block_local_in_section(std::int32_t c) noexcept { return static_cast<int>(c & 15); }
[[nodiscard]] constexpr int chunk_local_in_region(std::int32_t c) noexcept { return static_cast<int>(c & 31); }

[[nodiscard]] constexpr std::uint16_t section_block_index(int lx, int ly, int lz) noexcept {
    return static_cast<std::uint16_t>(((ly & 15) << 8) | ((lz & 15) << 4) | (lx & 15));
}

[[nodiscard]] constexpr std::uint16_t biome_4x4x4_index(int bx, int by, int bz) noexcept {
    return static_cast<std::uint16_t>(((by & 3) << 4) | ((bz & 3) << 2) | (bx & 3));
}

} // namespace mmep::world
