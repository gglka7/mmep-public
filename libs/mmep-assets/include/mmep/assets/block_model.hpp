// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/io/result.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mmep::assets {

enum class Direction : std::uint8_t {
    Down  = 0, // -Y
    Up    = 1, // +Y
    North = 2, // -Z
    South = 3, // +Z
    West  = 4, // -X
    East  = 5, // +X
};

[[nodiscard]] std::optional<Direction> parse_direction(std::string_view name) noexcept;
[[nodiscard]] std::string_view direction_name(Direction dir) noexcept;

struct ModelFace {
    std::array<float, 4> uv = {0.0f, 0.0f, 16.0f, 16.0f}; // Minecraft [u1, v1, u2, v2] in 0..16
    std::string raw_texture;                              // Unresolved #var or resource location (preserved for child inheritance)
    std::string texture;                                  // Resolved texture resource location
    std::optional<Direction> cullface;
    int rotation = 0;                                     // 0, 90, 180, 270
    int tintindex = -1;                                   // >= 0 means biome-tinted face
    bool force_translucent = false;                       // Minecraft 26.x object texture flag
};

struct ElementRotation {
    std::array<float, 3> origin = {8.0f, 8.0f, 8.0f};
    char axis = 'y';                                      // 'x', 'y', 'z' (classic single-axis)
    float angle = 0.0f;                                   // arbitrary angle in degrees (1.21.6+)
    bool is_euler = false;                                // MC 1.21.11+/26.x multi-axis Euler rotation {x, y, z}
    std::array<float, 3> euler_deg = {0.0f, 0.0f, 0.0f};
    bool rescale = false;
};

struct ModelElement {
    std::array<float, 3> from = {0.0f, 0.0f, 0.0f};
    std::array<float, 3> to = {16.0f, 16.0f, 16.0f};
    std::optional<ElementRotation> rotation;
    bool shade = true;
    std::optional<Direction> shade_direction_override;    // MC 26.3+ replacement for shade=false
    int light_emission = 0;                               // MC 1.21.11+/26.x element light emission (0..15)
    std::array<std::optional<ModelFace>, 6> faces;
};

// Triangle loaded from Forge / NeoForge custom OBJ block models ("loader": "neoforge:obj" / "forge:obj")
struct ObjTriangle {
    std::array<std::array<float, 3>, 3> pos{};
    std::array<std::array<float, 3>, 3> normal{};
    std::array<std::array<float, 2>, 3> uv{};
    std::string material;
};

struct BlockModel {
    std::string id;
    std::string custom_loader;                                    // Optional Forge/NeoForge/Fusion/BuildersDelight loader ID
    bool ambient_occlusion = true;
    std::unordered_map<std::string, std::string> raw_textures;    // Unresolved key -> #var or resource location (preserved for child inheritance)
    std::unordered_map<std::string, std::string> textures;        // key -> resolved resource location
    std::unordered_set<std::string> force_translucent_textures;   // keys marked force_translucent=true (MC 26.x)
    std::vector<ModelElement> elements;
    std::vector<ObjTriangle> obj_triangles;
    bool is_full_opaque_cube = false;                             // Derived strictly from geometry
};

struct ModelVariantRef {
    std::string model_id;
    int x = 0;
    int y = 0;
    int z = 0; // MC 1.21.11+ Z-axis blockstate variant rotation
    bool uvlock = false;
    int weight = 1;
};

struct AppliedModelPart {
    std::shared_ptr<const BlockModel> model;
    int rot_x = 0;
    int rot_y = 0;
    int rot_z = 0;
    bool uvlock = false;
};

struct ResolvedBlockAppearance {
    std::vector<AppliedModelPart> parts;
    bool is_full_opaque_cube = false;
    bool is_missing_fallback = false;
};

// Deterministic position hash used to select weighted blockstate variants reproducibly.
[[nodiscard]] std::uint64_t hash_block_position(
    std::int32_t x,
    std::int32_t y,
    std::int32_t z) noexcept;

// Resolves Minecraft vanilla and modded blockstates + models lazily with caching.
// Caches resolved appearances by projecting BlockState onto ONLY properties referenced
// by the block's blockstate JSON (prevents combinatorial explosion on modded pipes/cables).
class ModelResolver {
public:
    explicit ModelResolver(const AssetVfs& vfs);
    ~ModelResolver();
    ModelResolver(const ModelResolver&) = delete;
    ModelResolver& operator=(const ModelResolver&) = delete;

    // Clears all cached blockstates and models (call after toggling mods/resource packs in VFS).
    void clear_cache();

    // Loads and resolves a single model (with parent inheritance, texture resolution, and OBJ loader).
    [[nodiscard]] io::Result<std::shared_ptr<const BlockModel>> load_model(std::string_view model_id);

    // Resolves a full BlockState to one or more positioned BlockModel parts (variants + multipart).
    [[nodiscard]] ResolvedBlockAppearance resolve(
        std::string_view block_id,
        const std::map<std::string, std::string>& properties,
        std::uint64_t position_hash = 0);

    // Returns sorted property names actually referenced by this block's blockstate JSON.
    [[nodiscard]] std::vector<std::string> get_relevant_properties(std::string_view block_id);

    // Lists all block IDs that have a blockstate JSON across all enabled VFS layers (vanilla + mods).
    [[nodiscard]] std::vector<std::string> list_block_ids() const;

    [[nodiscard]] std::size_t cached_model_count() const;
    [[nodiscard]] std::size_t cached_appearance_count() const;

private:
    struct ParsedBlockState;

    io::Result<std::shared_ptr<const BlockModel>> load_model_locked(
        std::string_view model_id,
        int depth);

    std::shared_ptr<const ParsedBlockState> load_blockstate_locked(std::string_view block_id);

    const AssetVfs& vfs_;
    mutable std::mutex mutex_;
    std::unordered_set<std::string> active_model_stack_;
    std::unordered_map<std::string, std::shared_ptr<const BlockModel>> model_cache_;
    std::unordered_map<std::string, std::shared_ptr<const ParsedBlockState>> blockstate_cache_;
    std::unordered_map<std::string, ResolvedBlockAppearance> appearance_cache_;
};

} // namespace mmep::assets
