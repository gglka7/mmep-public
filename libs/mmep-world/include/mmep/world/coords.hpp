// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mmep::world {

// Три уровня координатных границ Minecraft Java Edition:
// 1. Стандартная граница мира (World Border): ±29,999,984 (диаметр 59,999,968)
// 2. Жёсткий предел строительства и команд /tp: ±30,000,000
// 3. Предел 26-битной упаковки BlockPos (64-bit packed long) и безопасного индексирования чанков: ±33,554,432
inline constexpr std::int32_t kMinecraftWorldBorderDefaultHalf = 29'999'984;
inline constexpr double kMinecraftWorldBorderDefaultSize = 59'999'968.0;
inline constexpr std::int32_t kMinecraftHardBuildLimit = 30'000'000;
inline constexpr std::int32_t kMinecraftPackedPosLimit = 33'554'432;

enum class CoordinateTier : std::uint8_t {
    InsideWorldBorder            = 0, // В пределах активного World Border
    OutsideBorderWithinBuild     = 1, // За World Border, но в пределах ±30,000,000
    BeyondHardBuildLimit         = 2, // За ±30,000,000, но в пределах ±33,554,432
    BeyondPackedPosLimit         = 3, // За ±33,554,432 (переполнение 26-бит packed BlockPos)
};

[[nodiscard]] inline CoordinateTier classify_coordinate_xz(
    double x,
    double z,
    double border_center_x = 0.0,
    double border_center_z = 0.0,
    double border_size = kMinecraftWorldBorderDefaultSize) noexcept {
    if (x < static_cast<double>(-kMinecraftPackedPosLimit) ||
        x >= static_cast<double>(kMinecraftPackedPosLimit) ||
        z < static_cast<double>(-kMinecraftPackedPosLimit) ||
        z >= static_cast<double>(kMinecraftPackedPosLimit)) {
        return CoordinateTier::BeyondPackedPosLimit;
    }
    const double ax = std::fabs(x);
    const double az = std::fabs(z);
    if (ax > static_cast<double>(kMinecraftHardBuildLimit) ||
        az > static_cast<double>(kMinecraftHardBuildLimit)) {
        return CoordinateTier::BeyondHardBuildLimit;
    }
    const double half = std::max(0.5, border_size * 0.5);
    if (x < border_center_x - half || x > border_center_x + half ||
        z < border_center_z - half || z > border_center_z + half) {
        return CoordinateTier::OutsideBorderWithinBuild;
    }
    return CoordinateTier::InsideWorldBorder;
}

[[nodiscard]] constexpr std::int32_t clamp_to_packed_pos_limit(std::int32_t coord) noexcept {
    return std::clamp(coord, -kMinecraftPackedPosLimit, kMinecraftPackedPosLimit - 1);
}

[[nodiscard]] inline double clamp_to_packed_pos_limit_d(double coord) noexcept {
    return std::clamp(
        coord,
        static_cast<double>(-kMinecraftPackedPosLimit),
        static_cast<double>(kMinecraftPackedPosLimit - 1));
}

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
