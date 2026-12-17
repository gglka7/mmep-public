// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/nbt/tag.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::nbt {

enum class CompressionKind {
    Uncompressed,
    Gzip,
    Zlib,
    Lz4Java,
};

[[nodiscard]] std::string_view compression_kind_name(CompressionKind kind) noexcept;
[[nodiscard]] CompressionKind detect_compression(std::span<const std::uint8_t> data) noexcept;

// Java Modified UTF-8 (JVM §4.4.7) <-> standard UTF-8
[[nodiscard]] std::string mutf8_to_utf8(std::string_view mutf8);
[[nodiscard]] std::string utf8_to_mutf8(std::string_view utf8);

struct ParseOptions {
    bool nameless_root = false; // true for 1.20.2+ network NBT
    std::uint32_t max_depth = 512;
    std::size_t max_decompressed_bytes = 256ULL * 1024ULL * 1024ULL;
    // Guards against NBT bombs / book-ban chunks with millions of nested tags or huge text strings.
    std::size_t max_total_tags = 2'000'000ULL;
    std::size_t max_total_alloc_bytes = 128ULL * 1024ULL * 1024ULL;
    // Fast zero-allocation skip mode for chunk rendering / 2D maps: parses only block/biome/header keys
    // and skips block_entities, entities, ticks, structures, and heightmaps in-place.
    bool chunk_geometry_only = false;
};

struct WriteOptions {
    bool nameless_root = false;
    CompressionKind compression = CompressionKind::Uncompressed;
    int compression_level = 6; // used for Gzip / Zlib
};

[[nodiscard]] io::Result<NamedTag> parse_nbt_raw(
    std::span<const std::uint8_t> data,
    const ParseOptions& options = {});

[[nodiscard]] io::Result<NamedTag> parse_nbt_auto(
    std::span<const std::uint8_t> data,
    CompressionKind* detected_compression = nullptr,
    const ParseOptions& options = {});

[[nodiscard]] io::Result<NamedTag> read_nbt_file(
    const std::filesystem::path& path,
    CompressionKind* detected_compression = nullptr,
    const ParseOptions& options = {});

[[nodiscard]] io::Result<std::vector<std::uint8_t>> serialize_nbt(
    const NamedTag& root,
    const WriteOptions& options = {});

[[nodiscard]] io::Result<std::string> summarize_to_json(
    const NamedTag& root,
    std::uint32_t max_depth = 6,
    std::size_t max_list_preview = 12);

} // namespace mmep::nbt
