// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/block_visuals.hpp"
#include "mmep/assets/mod_adapter.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/coords.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::mod_codecs {

// Lightweight quad emitted by a mod block codec in mesh-origin-relative coordinates.
struct ModQuad {
    std::string texture_id;
    std::optional<assets::AlphaClass> alpha_override;
    std::array<std::array<float, 3>, 4> corners{};
    std::array<float, 3> normal = {0.0f, 1.0f, 0.0f};
    std::array<std::array<float, 2>, 4> uvs{};
    std::array<std::uint8_t, 4> color = {255, 255, 255, 255};
    std::uint8_t emissive = 0;
};

// Abstract sink implemented by the mesher so mod codecs stay decoupled from MeshCollector internals.
class ModQuadEmitter {
public:
    virtual ~ModQuadEmitter() = default;
    virtual void emit_quad(const ModQuad& quad) = 0;
};

// Read-only per-block meshing context passed to IModBlockCodec::emit_block().
// Uses raw function pointers + opaque host pointer to guarantee zero heap allocations per block.
struct ModCodecContext {
    world::BlockPos pos{0, 0, 0};
    std::array<float, 3> local_base = {0.0f, 0.0f, 0.0f};
    const world::BlockState* state = nullptr;
    const world::RawBlockEntity* block_entity = nullptr;
    const assets::ResolvedBlockAppearance* appearance = nullptr;
    const world::BlockStateInterner* block_interner = nullptr;
    assets::ModelResolver* models = nullptr;
    assets::TextureRegistry* textures = nullptr;
    assets::BiomeColorRegistry* biomes = nullptr;
    const assets::ModAdapterRegistry* adapters = nullptr;

    bool face_culling = true;
    bool solid_leaves = false;
    bool cull_void_bottom = false;
    std::int32_t world_min_y = -64;

    void* host_ctx = nullptr;
    world::RuntimeStateId (*get_block_fn)(void*, std::int32_t, std::int32_t, std::int32_t) = nullptr;
    bool (*is_full_opaque_neighbor_fn)(void*, world::RuntimeStateId) = nullptr;
    std::array<std::uint8_t, 4> (*sample_biome_tint_fn)(
        void*,
        std::int32_t,
        std::int32_t,
        std::int32_t,
        assets::BlockTintKind,
        const world::BlockState*,
        int) = nullptr;

    [[nodiscard]] world::RuntimeStateId get_block(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept {
        return get_block_fn ? get_block_fn(host_ctx, x, y, z) : world::kAirStateId;
    }

    [[nodiscard]] bool is_full_opaque_neighbor(world::RuntimeStateId sid) const noexcept {
        return is_full_opaque_neighbor_fn ? is_full_opaque_neighbor_fn(host_ctx, sid) : false;
    }

    [[nodiscard]] std::array<std::uint8_t, 4> sample_biome_tint(
        assets::BlockTintKind kind,
        const world::BlockState* tint_state = nullptr,
        int tint_index = 0) const {
        if (sample_biome_tint_fn) {
            return sample_biome_tint_fn(
                host_ctx, pos.x, pos.y, pos.z, kind, tint_state ? tint_state : state, tint_index);
        }
        return {255, 255, 255, 255};
    }
};

// Clean-room modular interface for mod-specific block/BlockEntity geometry decoders.
// Implementations MUST be completely stateless and thread-safe for concurrent meshing.
class IModBlockCodec {
public:
    virtual ~IModBlockCodec() = default;

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;

    // Higher priority codecs are checked first when multiple codecs could match a block.
    [[nodiscard]] virtual int priority() const noexcept { return 0; }

    // Fast pre-check called per block during meshing (must avoid heavy I/O or allocations).
    [[nodiscard]] virtual bool handles_block(
        std::string_view block_id,
        const world::RawBlockEntity* block_entity,
        const assets::ResolvedBlockAppearance* appearance,
        const assets::ModAdapterRegistry* adapters = nullptr) const noexcept = 0;

    // Optional override for whether this block acts as a full opaque neighbor occluder.
    [[nodiscard]] virtual std::optional<bool> occluder_override(
        std::string_view block_id,
        const assets::ModAdapterRegistry* adapters = nullptr) const noexcept {
        (void)block_id;
        (void)adapters;
        return std::nullopt;
    }

    // Emits custom geometry for the block in ctx.
    // Returns true if the codec took ownership of rendering this block (skips standard JSON fallback);
    // returns false to fall back gracefully to standard model meshing.
    [[nodiscard]] virtual bool emit_block(const ModCodecContext& ctx, ModQuadEmitter& out) const = 0;
};

// Registry of modular mod block codecs (built-in + optional user/plugin codecs).
class ModCodecRegistry {
public:
    ModCodecRegistry() = default;

    void clear();
    void register_codec(std::unique_ptr<IModBlockCodec> codec);
    void register_builtin_codecs();

    [[nodiscard]] const IModBlockCodec* find_codec(
        std::string_view block_id,
        const world::RawBlockEntity* block_entity,
        const assets::ResolvedBlockAppearance* appearance,
        const assets::ModAdapterRegistry* adapters = nullptr) const noexcept;

    // Tries all matching codecs in priority order until one returns true from emit_block().
    // Prevents higher-priority conditional codecs (e.g. uncamouflaged FramedBlocks/Copycats)
    // from shadowing lower-priority codecs (e.g. ParametricAdapterCodec / ConnectedTexturesCodec).
    [[nodiscard]] bool try_emit_block(
        const ModCodecContext& ctx,
        ModQuadEmitter& out) const;

    [[nodiscard]] std::optional<bool> occluder_override(
        std::string_view block_id,
        const assets::ModAdapterRegistry* adapters = nullptr) const noexcept;

    [[nodiscard]] std::size_t codec_count() const noexcept { return codecs_.size(); }
    [[nodiscard]] std::vector<std::string_view> codec_names() const;

private:
    std::vector<std::unique_ptr<IModBlockCodec>> codecs_;
};

// Thread-safe default registry pre-populated with all built-in clean-room mod codecs.
[[nodiscard]] const ModCodecRegistry& default_mod_codec_registry();

// Built-in codec factories (each implemented cleanly in its own translation unit).
[[nodiscard]] std::unique_ptr<IModBlockCodec> create_little_tiles_codec();
[[nodiscard]] std::unique_ptr<IModBlockCodec> create_chisels_and_bits_codec();
[[nodiscard]] std::unique_ptr<IModBlockCodec> create_yuushya_modelling_codec();
[[nodiscard]] std::unique_ptr<IModBlockCodec> create_create_codec();
[[nodiscard]] std::unique_ptr<IModBlockCodec> create_framed_blocks_codec();
[[nodiscard]] std::unique_ptr<IModBlockCodec> create_domum_ornamentum_codec();
[[nodiscard]] std::unique_ptr<IModBlockCodec> create_parametric_adapter_codec();
[[nodiscard]] std::unique_ptr<IModBlockCodec> create_athena_ctm_codec();
[[nodiscard]] std::unique_ptr<IModBlockCodec> create_connected_textures_codec();

} // namespace mmep::mod_codecs
