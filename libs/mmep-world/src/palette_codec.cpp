// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/palette_codec.hpp"
#include <algorithm>
#include <bit>

namespace mmep::world {

int compute_palette_bits(std::size_t palette_size, int min_bits) noexcept {
    if (palette_size <= 1) return 0;
    return std::max(min_bits, static_cast<int>(std::bit_width(palette_size - 1)));
}

std::size_t compute_packed_long_count(std::size_t entry_count, int bits_per_entry) noexcept {
    if (bits_per_entry <= 0 || entry_count == 0) return 0;
    const std::size_t per_long = 64U / static_cast<std::size_t>(bits_per_entry);
    return (entry_count + per_long - 1U) / per_long;
}

std::size_t compute_spanning_long_count(std::size_t entry_count, int bits_per_entry) noexcept {
    if (bits_per_entry <= 0 || entry_count == 0) return 0;
    const std::uint64_t total_bits =
        static_cast<std::uint64_t>(entry_count) * static_cast<std::uint64_t>(bits_per_entry);
    return static_cast<std::size_t>((total_bits + 63ULL) / 64ULL);
}

io::Result<std::vector<std::uint16_t>> unpack_palette_indices(
    std::span<const std::int64_t> packed_longs,
    std::size_t entry_count,
    std::size_t palette_size,
    int min_bits) {
    if (palette_size == 0 || palette_size > 65535) return io::make_error("Invalid palette size");
    if (palette_size == 1) return std::vector<std::uint16_t>(entry_count, 0);

    const int bits = compute_palette_bits(palette_size, min_bits);
    if (bits > 16) return io::make_error("Unsupported palette bits > 16");

    const std::size_t per_long = 64U / static_cast<std::size_t>(bits);
    const std::size_t needed = compute_packed_long_count(entry_count, bits);
    if (packed_longs.size() < needed) return io::make_error("Packed palette LongArray too short");

    const std::uint64_t mask = (1ULL << static_cast<unsigned>(bits)) - 1ULL;
    std::vector<std::uint16_t> out(entry_count);
    for (std::size_t i = 0; i < entry_count; ++i) {
        const auto word = static_cast<std::uint64_t>(packed_longs[i / per_long]);
        const unsigned shift = static_cast<unsigned>((i % per_long) * static_cast<std::size_t>(bits));
        const auto idx = static_cast<std::uint16_t>((word >> shift) & mask);
        if (idx >= palette_size) return io::make_error("Decoded palette index out of range");
        out[i] = idx;
    }
    return out;
}

io::Result<std::vector<std::int64_t>> pack_palette_indices(
    std::span<const std::uint16_t> indices,
    std::size_t palette_size,
    int min_bits) {
    if (palette_size == 0) return io::make_error("Empty palette");
    if (palette_size == 1) return std::vector<std::int64_t>{};

    const int bits = compute_palette_bits(palette_size, min_bits);
    if (bits > 16) return io::make_error("Unsupported palette bits > 16");

    const std::size_t per_long = 64U / static_cast<std::size_t>(bits);
    std::vector<std::int64_t> out(compute_packed_long_count(indices.size(), bits), 0);
    for (std::size_t i = 0; i < indices.size(); ++i) {
        if (indices[i] >= palette_size) return io::make_error("Palette index out of range");
        const std::size_t li = i / per_long;
        const unsigned shift = static_cast<unsigned>((i % per_long) * static_cast<std::size_t>(bits));
        out[li] = static_cast<std::int64_t>(
            static_cast<std::uint64_t>(out[li]) | (static_cast<std::uint64_t>(indices[i]) << shift));
    }
    return out;
}

io::Result<std::vector<std::uint16_t>> unpack_palette_indices_spanning(
    std::span<const std::int64_t> packed_longs,
    std::size_t entry_count,
    std::size_t palette_size,
    int min_bits) {
    if (palette_size == 0 || palette_size > 65535) return io::make_error("Invalid palette size");
    if (palette_size == 1) return std::vector<std::uint16_t>(entry_count, 0);

    const int bits = compute_palette_bits(palette_size, min_bits);
    if (bits <= 0 || bits > 16) return io::make_error("Unsupported spanning palette bits");

    const std::size_t needed = compute_spanning_long_count(entry_count, bits);
    if (packed_longs.size() < needed) {
        return io::make_error("Spanning palette LongArray too short");
    }

    const std::uint64_t mask = (bits == 16) ? 0xFFFFULL : ((1ULL << static_cast<unsigned>(bits)) - 1ULL);
    std::vector<std::uint16_t> out(entry_count);
    const auto u_bits = static_cast<std::uint64_t>(bits);
    for (std::size_t i = 0; i < entry_count; ++i) {
        const std::uint64_t bit_index = static_cast<std::uint64_t>(i) * u_bits;
        const auto start_long = static_cast<std::size_t>(bit_index >> 6U);
        const auto bit_offset = static_cast<unsigned>(bit_index & 63ULL);

        std::uint64_t val = static_cast<std::uint64_t>(packed_longs[start_long]) >> bit_offset;
        if (bit_offset + static_cast<unsigned>(bits) > 64U) {
            val |= static_cast<std::uint64_t>(packed_longs[start_long + 1U]) << (64U - bit_offset);
        }
        const auto idx = static_cast<std::uint16_t>(val & mask);
        if (idx >= palette_size) {
            return io::make_error("Decoded spanning palette index out of range");
        }
        out[i] = idx;
    }
    return out;
}

io::Result<std::vector<std::int64_t>> pack_palette_indices_spanning(
    std::span<const std::uint16_t> indices,
    std::size_t palette_size,
    int min_bits,
    bool emit_for_single_palette) {
    if (palette_size == 0 || palette_size > 65535) return io::make_error("Invalid palette size");
    if (palette_size == 1 && !emit_for_single_palette) return std::vector<std::int64_t>{};

    const int bits = (palette_size == 1)
        ? std::max(1, min_bits)
        : compute_palette_bits(palette_size, min_bits);
    if (bits <= 0 || bits > 16) return io::make_error("Unsupported spanning palette bits");

    const std::size_t long_count = compute_spanning_long_count(indices.size(), bits);
    std::vector<std::int64_t> out(long_count, 0);
    const auto u_bits = static_cast<std::uint64_t>(bits);
    for (std::size_t i = 0; i < indices.size(); ++i) {
        if (indices[i] >= palette_size) {
            return io::make_error("Spanning palette index out of range");
        }
        const std::uint64_t bit_index = static_cast<std::uint64_t>(i) * u_bits;
        const auto start_long = static_cast<std::size_t>(bit_index >> 6U);
        const auto bit_offset = static_cast<unsigned>(bit_index & 63ULL);
        const auto v = static_cast<std::uint64_t>(indices[i]);

        out[start_long] = static_cast<std::int64_t>(
            static_cast<std::uint64_t>(out[start_long]) | (v << bit_offset));
        if (bit_offset + static_cast<unsigned>(bits) > 64U) {
            out[start_long + 1U] = static_cast<std::int64_t>(
                static_cast<std::uint64_t>(out[start_long + 1U]) | (v >> (64U - bit_offset)));
        }
    }
    return out;
}

} // namespace mmep::world
