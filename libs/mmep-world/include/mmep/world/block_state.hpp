// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once
#include "mmep/io/result.hpp"
#include "mmep/nbt/tag.hpp"
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace mmep::world {

using RuntimeStateId = std::uint32_t;
using BiomeId = std::uint32_t;

inline constexpr RuntimeStateId kAirStateId = 0;
inline constexpr BiomeId kDefaultBiomeId = 0;

struct BlockState {
    std::string id;
    std::map<std::string, std::string> properties;
    std::optional<nbt::NbtTag> raw_palette_nbt;
    bool compact_string_form = false;

    [[nodiscard]] std::string canonical_key() const;
    [[nodiscard]] std::string display_key() const;
    [[nodiscard]] bool is_air() const noexcept;
    [[nodiscard]] static BlockState from_canonical_key(std::string_view key);
};

// Normalizes whitespace/case, prepends "minecraft:" if no namespace is present,
// and validates strict Minecraft ResourceLocation syntax ([a-z0-9_.-]+:[a-z0-9_./-]+).
[[nodiscard]] io::Result<std::string> normalize_and_validate_resource_id(std::string_view raw);

class BlockStateInterner {
public:
    BlockStateInterner();
    [[nodiscard]] RuntimeStateId intern(BlockState state);
    [[nodiscard]] RuntimeStateId intern_simple(std::string_view block_id);
    [[nodiscard]] const BlockState& get(RuntimeStateId id) const;
    [[nodiscard]] std::size_t size() const noexcept;

private:
    mutable std::shared_mutex mutex_;
    std::deque<BlockState> states_;
    std::unordered_map<std::string, RuntimeStateId> key_to_id_;
};

class BiomeInterner {
public:
    BiomeInterner();
    [[nodiscard]] BiomeId intern(std::string_view biome_id);
    [[nodiscard]] const std::string& get(BiomeId id) const;
    [[nodiscard]] std::size_t size() const noexcept;

private:
    mutable std::shared_mutex mutex_;
    std::deque<std::string> biomes_;
    std::unordered_map<std::string, BiomeId> id_map_;
};

} // namespace mmep::world
