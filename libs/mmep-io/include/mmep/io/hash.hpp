// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace mmep::io {

[[nodiscard]] std::uint32_t xxhash32(std::span<const std::uint8_t> data, std::uint32_t seed = 0) noexcept;

[[nodiscard]] std::array<std::uint8_t, 20> sha1_bytes(std::span<const std::uint8_t> data) noexcept;
[[nodiscard]] std::string sha1_hex(std::span<const std::uint8_t> data);

[[nodiscard]] std::array<std::uint8_t, 64> sha512_bytes(std::span<const std::uint8_t> data) noexcept;
[[nodiscard]] std::string sha512_hex(std::span<const std::uint8_t> data);

[[nodiscard]] Result<std::vector<std::uint8_t>> read_file_bytes(
    const std::filesystem::path& path,
    std::size_t max_bytes = 512ULL * 1024ULL * 1024ULL);

[[nodiscard]] Result<std::string> sha1_file_hex(const std::filesystem::path& path);
[[nodiscard]] Result<std::string> sha512_file_hex(const std::filesystem::path& path);

} // namespace mmep::io
