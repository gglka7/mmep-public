// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/world_session.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>

namespace mmep::exporter {

struct SchemExportOptions {
    bool vanilla_only = false; // If true, skips non-minecraft:* blocks (for vanilla Mine-imator 2.1)
    bool include_block_entities = true;
    bool include_biomes = true;
    std::string schematic_name = "MMEP Export";
};

struct SchemExportStats {
    int width = 0;
    int height = 0;
    int length = 0;
    std::int32_t data_version = 0;
    std::size_t palette_size = 0;
    std::size_t block_entities_exported = 0;
    std::size_t skipped_modded_blocks = 0;
    std::set<std::string> skipped_modded_ids;
    std::size_t file_bytes = 0;
};

// Exports a world box [min_pos..max_pos] to Sponge Schematic v2 (.schem, GZip NBT).
// Compatible with Mine-imator 2.1, WorldEdit, FAWE, Litematica, and Axiom.
[[nodiscard]] io::Result<SchemExportStats> export_world_box_to_schem_v2(
    world::WorldSession& session,
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    const std::filesystem::path& schem_path,
    const SchemExportOptions& options = {});

} // namespace mmep::exporter
