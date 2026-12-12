// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace mmep::io {

inline constexpr std::size_t kDefaultMaxDecompressedBytes = 256ULL * 1024ULL * 1024ULL;

[[nodiscard]] Result<std::vector<std::uint8_t>> zlib_compress(
    std::span<const std::uint8_t> input,
    int level = 6);

[[nodiscard]] Result<std::vector<std::uint8_t>> zlib_decompress(
    std::span<const std::uint8_t> input,
    std::size_t max_output_bytes = kDefaultMaxDecompressedBytes);

[[nodiscard]] Result<std::vector<std::uint8_t>> gzip_compress(
    std::span<const std::uint8_t> input,
    int level = 6);

[[nodiscard]] Result<std::vector<std::uint8_t>> gzip_decompress(
    std::span<const std::uint8_t> input,
    std::size_t max_output_bytes = kDefaultMaxDecompressedBytes);

// lz4-java LZ4BlockOutputStream / LZ4BlockInputStream format used by Minecraft 1.20.5+ (region compression type 4)
[[nodiscard]] Result<std::vector<std::uint8_t>> lz4_java_compress(
    std::span<const std::uint8_t> input,
    std::uint32_t block_size = 65536);

[[nodiscard]] Result<std::vector<std::uint8_t>> lz4_java_decompress(
    std::span<const std::uint8_t> input,
    std::size_t max_output_bytes = kDefaultMaxDecompressedBytes);

} // namespace mmep::io
