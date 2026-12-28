// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/result.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mmep::assets {

enum class AdapterTintKind : std::uint8_t {
    None    = 0,
    Grass   = 1,
    Foliage = 2,
    Water   = 3,
    Fixed   = 4,
};

struct AdapterTintSpec {
    AdapterTintKind kind = AdapterTintKind::None;
    std::array<std::uint8_t, 4> fixed_rgba = {255, 255, 255, 255};
};

struct BlockAliasRule {
    std::string target_block_id;
    std::map<std::string, std::string> property_overrides;
    std::optional<AdapterTintSpec> tint;
};

// Declarative JSON adapter registry (schema v1: `mmep_adapter.json`).
// Allows mod authors, modpack maintainers, and users to teach MMEP how to resolve
// virtual/dynamic/runtime-generated modded blocks, tinting rules, alpha buckets,
// texture aliases, and invisible technical blocks without recompiling MMEP.
class ModAdapterRegistry {
public:
    ModAdapterRegistry() = default;

    void clear();

    // Loads built-in defaults for popular modding ecosystems (pure data rules, zero external deps).
    void load_builtin_defaults();

    // Parses a single schema v1 JSON adapter document (never throws).
    // Returns the number of rules merged from this document.
    [[nodiscard]] io::Result<std::size_t> load_from_json(
        std::string_view json_text,
        std::string_view source_name = "inline");

    // Scans a mounted AssetVfs for `mmep_adapter.json` and `assets/<ns>/mmep_adapter.json`.
    std::size_t load_from_vfs(const AssetVfs& vfs);

    // Scans a directory for `*.json` adapter files (sorted deterministically by filename).
    std::size_t load_from_directory(const std::filesystem::path& dir);

    // Lookups (thread-safe for read-only use once loaded).
    [[nodiscard]] const BlockAliasRule* find_block_alias(std::string_view block_id) const noexcept;
    [[nodiscard]] std::optional<std::string_view> find_texture_alias(std::string_view texture_id) const noexcept;
    [[nodiscard]] const AdapterTintSpec* find_block_tint(std::string_view block_id) const noexcept;
    [[nodiscard]] std::optional<AlphaClass> find_alpha_override(std::string_view block_id) const noexcept;
    [[nodiscard]] bool is_hidden_technical_block(std::string_view block_id) const noexcept;

    [[nodiscard]] std::size_t total_rule_count() const noexcept;
    [[nodiscard]] std::size_t block_alias_count() const noexcept { return block_aliases_.size(); }
    [[nodiscard]] std::size_t texture_alias_count() const noexcept { return texture_aliases_.size(); }
    [[nodiscard]] std::size_t block_tint_count() const noexcept { return block_tints_.size(); }
    [[nodiscard]] std::size_t alpha_override_count() const noexcept { return alpha_overrides_.size(); }
    [[nodiscard]] std::size_t hidden_block_count() const noexcept { return hidden_technical_blocks_.size(); }
    [[nodiscard]] const std::vector<std::string>& loaded_sources() const noexcept { return loaded_sources_; }

private:
    struct TransparentStringHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view sv) const noexcept {
            return std::hash<std::string_view>{}(sv);
        }
        std::size_t operator()(const std::string& s) const noexcept {
            return std::hash<std::string_view>{}(s);
        }
    };

    std::unordered_map<std::string, BlockAliasRule, TransparentStringHash, std::equal_to<>> block_aliases_;
    std::unordered_map<std::string, std::string, TransparentStringHash, std::equal_to<>> texture_aliases_;
    std::unordered_map<std::string, AdapterTintSpec, TransparentStringHash, std::equal_to<>> block_tints_;
    std::unordered_map<std::string, AlphaClass, TransparentStringHash, std::equal_to<>> alpha_overrides_;
    std::unordered_set<std::string, TransparentStringHash, std::equal_to<>> hidden_technical_blocks_;
    std::vector<std::string> loaded_sources_;
};

} // namespace mmep::assets
