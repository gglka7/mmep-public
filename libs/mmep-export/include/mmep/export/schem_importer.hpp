// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/clipboard.hpp"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

namespace mmep::exporter {

struct SchemImportResult {
    world::VoxelClipboard clipboard;
    int schem_version = 2; // Sponge Schematic version (1, 2, or 3)
    std::string author;
};

// Decodes an already-parsed Sponge Schematic (.schem) v1/v2/v3 NBT tree into a VoxelClipboard.
[[nodiscard]] io::Result<SchemImportResult> import_schem_nbt(
    const nbt::NamedTag& named,
    std::string fallback_name = "Schematic");

// Parses Sponge Schematic (.schem) v1/v2/v3 bytes (GZip, Zlib, or raw NBT) into a VoxelClipboard.
[[nodiscard]] io::Result<SchemImportResult> import_schem_bytes(
    std::span<const std::uint8_t> bytes,
    std::string fallback_name = "Schematic");

// Loads a Sponge Schematic (.schem) v1/v2/v3 file from disk into a VoxelClipboard.
[[nodiscard]] io::Result<SchemImportResult> import_schem_file(
    const std::filesystem::path& path);

} // namespace mmep::exporter
