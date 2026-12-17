// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/world/clipboard.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace mmep::exporter {

enum class StructureFormat : std::uint8_t {
    SpongeSchem = 0, // Sponge Schematic (.schem v1/v2/v3)
    Litematic   = 1, // Litematica (.litematic v4-v7)
    VanillaNbt  = 2, // Vanilla Minecraft Structure Block / Jigsaw (.nbt)
};

struct StructureImportResult {
    world::VoxelClipboard clipboard;
    StructureFormat format = StructureFormat::SpongeSchem;
    int format_version = 0; // Sponge 1..3, Litematica 4..7, or Vanilla DataVersion
    std::string author;
    std::string description;
    std::size_t region_count = 1;
};

[[nodiscard]] std::string_view structure_format_name(StructureFormat fmt) noexcept;

// Parses Litematica (.litematic) bytes (GZip/Zlib/raw NBT) with multi-region & negative Size support.
[[nodiscard]] io::Result<StructureImportResult> import_litematic_bytes(
    std::span<const std::uint8_t> bytes,
    std::string fallback_name = "Litematic");

// Parses Vanilla Minecraft Structure Block (.nbt) bytes (GZip/Zlib/raw NBT).
[[nodiscard]] io::Result<StructureImportResult> import_vanilla_nbt_structure_bytes(
    std::span<const std::uint8_t> bytes,
    std::string fallback_name = "Structure");

// Auto-detects and imports .schem (Sponge v1/v2/v3), .litematic, or .nbt (Vanilla Structure).
[[nodiscard]] io::Result<StructureImportResult> import_any_structure_bytes(
    std::span<const std::uint8_t> bytes,
    std::string fallback_name = "Structure");

[[nodiscard]] io::Result<StructureImportResult> import_any_structure_file(
    const std::filesystem::path& path);

} // namespace mmep::exporter
