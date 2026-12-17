// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/world/block_state.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace mmep::world {

struct LegacyBlockIdMeta {
    std::uint16_t id = 0;
    std::uint8_t meta = 0;

    bool operator==(const LegacyBlockIdMeta&) const noexcept = default;
};

// Converts Minecraft 1.2 - 1.12.2 numerical (block_id, metadata) into a modern 1.13+ BlockState.
// Unknown/modded IDs (>= 256 or unused) preserve exact numeric data as legacy:block_<id>[meta=<m>].
[[nodiscard]] BlockState legacy_block_to_modern(std::uint16_t block_id, std::uint8_t meta);

// Converts a modern BlockState (or legacy:block_<id>[meta=<m>]) back to pre-1.13 (block_id, meta).
// Returns std::nullopt for post-1.13 blocks that have no pre-flattening equivalent.
[[nodiscard]] std::optional<LegacyBlockIdMeta> modern_block_to_legacy(const BlockState& state) noexcept;

// Converts legacy numeric biome IDs (Minecraft 1.2 - 1.17.1) to modern biome resource IDs.
[[nodiscard]] std::string_view legacy_biome_id_to_name(std::int32_t biome_id) noexcept;

// Converts a modern biome resource ID back to a legacy numeric biome ID (defaults to 1 = plains).
[[nodiscard]] std::int32_t biome_name_to_legacy_id(std::string_view biome_name) noexcept;

} // namespace mmep::world
