// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace mmep::exporter {

[[nodiscard]] io::Result<std::vector<std::uint8_t>> encode_rgba_to_png(
    int width,
    int height,
    std::span<const std::uint8_t> rgba);

[[nodiscard]] io::Result<bool> write_rgba_png_file(
    const std::filesystem::path& path,
    int width,
    int height,
    std::span<const std::uint8_t> rgba);

// Generates a 16x16 magenta/black checkerboard RGBA fallback texture for missing blocks.
[[nodiscard]] std::vector<std::uint8_t> make_missing_checkerboard_rgba();

} // namespace mmep::exporter
