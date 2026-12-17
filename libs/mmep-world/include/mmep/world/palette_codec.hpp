// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once
#include "mmep/io/result.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace mmep::world {

[[nodiscard]] int compute_palette_bits(std::size_t palette_size, int min_bits) noexcept;
[[nodiscard]] std::size_t compute_packed_long_count(std::size_t entry_count, int bits_per_entry) noexcept;
[[nodiscard]] std::size_t compute_spanning_long_count(std::size_t entry_count, int bits_per_entry) noexcept;

// Padded 64-bit packing (Minecraft 1.16+): entries never cross 64-bit word boundaries.
[[nodiscard]] io::Result<std::vector<std::uint16_t>> unpack_palette_indices(
    std::span<const std::int64_t> packed_longs,
    std::size_t entry_count,
    std::size_t palette_size,
    int min_bits);

[[nodiscard]] io::Result<std::vector<std::int64_t>> pack_palette_indices(
    std::span<const std::uint16_t> indices,
    std::size_t palette_size,
    int min_bits);

// Dense spanning bit-packing (Minecraft 1.13-1.15.2 & Litematica .litematic): entries may cross 64-bit boundaries.
[[nodiscard]] io::Result<std::vector<std::uint16_t>> unpack_palette_indices_spanning(
    std::span<const std::int64_t> packed_longs,
    std::size_t entry_count,
    std::size_t palette_size,
    int min_bits);

[[nodiscard]] io::Result<std::vector<std::int64_t>> pack_palette_indices_spanning(
    std::span<const std::uint16_t> indices,
    std::size_t palette_size,
    int min_bits,
    bool emit_for_single_palette = false);

} // namespace mmep::world
