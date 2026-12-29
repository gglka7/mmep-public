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

// Modding API v2: Declarative parametric 3D geometry primitives in `mmep_adapter.json`.
enum class ParametricPrimitiveKind : std::uint8_t {
    Box        = 0, // Axis-aligned box [from..to] in 0..16 pixel coordinates
    Cylinder   = 1, // N-sided cylinder/pillar/pipe around center with radius & height (0..16 coords)
    SlopedRoof = 2, // Triangular-prism sloped roof [from..to] rising toward -Z (rotates with `facing`)
    SignBoard  = 3, // Sign/plaque board [from..to] with full 0..1 front/back UVs & optional support post
};

struct ParametricPrimitive {
    ParametricPrimitiveKind kind = ParametricPrimitiveKind::Box;
    std::array<float, 3> from = {0.0f, 0.0f, 0.0f};   // Box / SlopedRoof / SignBoard min (0..16)
    std::array<float, 3> to = {16.0f, 16.0f, 16.0f};  // Box / SlopedRoof / SignBoard max (0..16)
    std::array<float, 3> center = {8.0f, 8.0f, 8.0f}; // Cylinder center (0..16)
    std::array<float, 3> origin = {8.0f, 8.0f, 8.0f}; // Local rotation pivot (0..16, default block center)
    std::array<float, 3> rotation_deg = {0.0f, 0.0f, 0.0f}; // Local Euler rotation [rx, ry, rz] in degrees
    float radius = 4.0f;                               // Cylinder radius (pixels)
    float height = 16.0f;                              // Cylinder height (pixels)
    char axis = 'y';                                   // Cylinder axis ('x', 'y', 'z')
    int segments = 12;                                 // Cylinder sides [4..24]
    bool sign_has_post = false;                        // SignBoard: emit vertical support post under board
    float post_width = 1.34f;                          // SignBoard: post width in pixels [0.25..8.0]
    std::string post_texture;                          // SignBoard: optional post texture override
    std::string texture;                               // Default texture ID (e.g. "mymod:block/pipe")
    // Per-face texture overrides indexed by Direction: [0]=down, [1]=up, [2]=north, [3]=south, [4]=west, [5]=east
    std::array<std::string, 6> face_textures;
    std::optional<AdapterTintSpec> tint;
    std::optional<AlphaClass> alpha;
    std::uint8_t emissive = 0;                         // 0..15
};

struct ParametricGeometryRule {
    bool facing_rotate = true; // Auto-rotate primitives by blockstate `facing` or `rotation` property
    bool full_opaque = false;
    std::array<float, 3> rotation_deg = {0.0f, 0.0f, 0.0f}; // Optional rule-wide base rotation around [8,8,8]
    std::vector<ParametricPrimitive> primitives;
};

// Declarative JSON adapter registry (schema v1 & v2: `mmep_adapter.json`).
// Allows mod authors, modpack maintainers, and users to teach MMEP how to resolve
// virtual/dynamic/runtime-generated modded blocks, tinting rules, alpha buckets,
// texture aliases, invisible technical blocks, and v2 parametric 3D geometry without recompiling.
class ModAdapterRegistry {
public:
    ModAdapterRegistry() = default;

    void clear();

    // Loads built-in defaults for popular modding ecosystems (pure data rules, zero external deps).
    void load_builtin_defaults();

    // Parses a single schema v1 & v2 JSON adapter document (never throws).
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
    [[nodiscard]] const ParametricGeometryRule* find_geometry_template(std::string_view block_id) const noexcept;

    [[nodiscard]] std::size_t total_rule_count() const noexcept;
    [[nodiscard]] std::size_t block_alias_count() const noexcept { return block_aliases_.size(); }
    [[nodiscard]] std::size_t texture_alias_count() const noexcept { return texture_aliases_.size(); }
    [[nodiscard]] std::size_t block_tint_count() const noexcept { return block_tints_.size(); }
    [[nodiscard]] std::size_t alpha_override_count() const noexcept { return alpha_overrides_.size(); }
    [[nodiscard]] std::size_t hidden_block_count() const noexcept { return hidden_technical_blocks_.size(); }
    [[nodiscard]] std::size_t geometry_template_count() const noexcept { return geometry_templates_.size(); }
    [[nodiscard]] const std::vector<std::string>& loaded_sources() const noexcept { return loaded_sources_; }

    struct TransparentStringHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view sv) const noexcept {
            return std::hash<std::string_view>{}(sv);
        }
        std::size_t operator()(const std::string& s) const noexcept {
            return std::hash<std::string_view>{}(s);
        }
    };

    using BlockAliasMap = std::unordered_map<std::string, BlockAliasRule, TransparentStringHash, std::equal_to<>>;
    using TextureAliasMap = std::unordered_map<std::string, std::string, TransparentStringHash, std::equal_to<>>;
    using BlockTintMap = std::unordered_map<std::string, AdapterTintSpec, TransparentStringHash, std::equal_to<>>;
    using AlphaOverrideMap = std::unordered_map<std::string, AlphaClass, TransparentStringHash, std::equal_to<>>;
    using HiddenBlockSet = std::unordered_set<std::string, TransparentStringHash, std::equal_to<>>;
    using GeometryTemplateMap = std::unordered_map<std::string, ParametricGeometryRule, TransparentStringHash, std::equal_to<>>;

    [[nodiscard]] const BlockAliasMap& block_aliases() const noexcept { return block_aliases_; }
    [[nodiscard]] const TextureAliasMap& texture_aliases() const noexcept { return texture_aliases_; }
    [[nodiscard]] const BlockTintMap& block_tints() const noexcept { return block_tints_; }
    [[nodiscard]] const AlphaOverrideMap& alpha_overrides() const noexcept { return alpha_overrides_; }
    [[nodiscard]] const HiddenBlockSet& hidden_technical_blocks() const noexcept { return hidden_technical_blocks_; }
    [[nodiscard]] const GeometryTemplateMap& geometry_templates() const noexcept { return geometry_templates_; }

private:
    BlockAliasMap block_aliases_;
    TextureAliasMap texture_aliases_;
    BlockTintMap block_tints_;
    AlphaOverrideMap alpha_overrides_;
    HiddenBlockSet hidden_technical_blocks_;
    GeometryTemplateMap geometry_templates_;
    std::vector<std::string> loaded_sources_;
};

// Generates a valid Modding API v2 `mmep_adapter.json` starter template covering all
// unknown/missing block IDs (infers sign_board / sloped_roof / cylinder / box templates).
[[nodiscard]] std::string generate_missing_blocks_adapter_template_v2(
    const std::map<std::string, std::size_t>& missing_block_counts);

} // namespace mmep::assets
