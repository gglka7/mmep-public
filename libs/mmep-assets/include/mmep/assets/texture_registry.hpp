// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/io/result.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mmep::assets {

enum class AlphaClass : std::uint8_t {
    Opaque      = 0, // All pixels alpha == 255
    Cutout      = 1, // Binary transparency (leaves, glass, flowers -> MASK)
    Translucent = 2, // Partial alpha 1..254 (water, ice, stained glass -> BLEND)
};

[[nodiscard]] std::string_view alpha_class_name(AlphaClass cls) noexcept;

struct AnimationMeta {
    bool animated = false;
    int frame_time = 1;
    bool interpolate = false;
    int frame_count = 1;
};

enum class SpriteSheetKind : std::uint8_t {
    None             = 0,
    FusionConnecting = 1, // Fusion mod: pieced (5x1), horizontal (4x1), vertical (1x4), simple (4x4), full/compact (8x8)
    FusionRandom     = 2, // Fusion mod: random MxN grid
    CtmHorizontal    = 3, // CTM / Chisel: CTMH / sctm / ar (2x2 or 4x1)
    CtmVertical      = 4, // CTM / Chisel: pillar (1x4 or 2x2)
    CtmPattern       = 5, // CTM / Chisel: pattern MxN world-aligned grid
    CtmRandom        = 6, // CTM / Chisel: random / R MxN variant grid
    CtmSimple        = 7, // CTM / Chisel: ctm companion 2x2 sheet (*-ctm.png)
    CtmProxy         = 8, // CTM / Chisel: delegates to proxy texture .png.mcmeta
};

struct SpriteSheetMeta {
    SpriteSheetKind kind = SpriteSheetKind::None;
    int cols = 1;
    int rows = 1;
    std::string layout;            // e.g. "pieced", "horizontal", "vertical", "simple", "full", "compact"
    std::string ctm_proxy_texture; // optional companion/proxy texture ID referenced by .png.mcmeta
};

// GPU-API-independent decoded texture (ready for SDL_GPU texture arrays and Blender GLB atlas).
struct DecodedTexture {
    std::string id;
    int full_width = 0;
    int full_height = 0;
    int frame_width = 0;
    int frame_height = 0;
    AlphaClass alpha_class = AlphaClass::Opaque;
    bool is_grayscale = true; // True when visible pixels have low RGB chroma (safe for biome tinting)
    AnimationMeta animation;
    SpriteSheetMeta sprite_sheet;
    std::array<std::uint8_t, 4> average_rgba = {255, 255, 255, 255};
    std::vector<std::uint8_t> rgba_first_frame; // frame_width * frame_height * 4
};

// Decodes a PNG image buffer directly into a DecodedTexture (also useful for colormaps and tests).
[[nodiscard]] io::Result<DecodedTexture> decode_png_texture(
    std::string id,
    std::span<const std::uint8_t> png_bytes,
    std::string_view mcmeta_json = {});

// Thread-safe lazy texture decoder & cache over AssetVfs.
class TextureRegistry {
public:
    explicit TextureRegistry(const AssetVfs& vfs);
    ~TextureRegistry();
    TextureRegistry(const TextureRegistry&) = delete;
    TextureRegistry& operator=(const TextureRegistry&) = delete;

    void clear_cache();

    [[nodiscard]] io::Result<std::shared_ptr<const DecodedTexture>> load_texture(
        std::string_view texture_id);

    // Extracts and caches a single (tile_x, tile_y) sub-tile from a Fusion/CTM spritesheet texture
    // as an isolated procedural texture (`mmep:tile/<tex_id>#<tx>_<ty>`) for zero mipmap bleed.
    [[nodiscard]] io::Result<std::shared_ptr<const DecodedTexture>> load_texture_tile(
        std::string_view texture_id,
        int tile_x,
        int tile_y);

    // Extracts and caches a single (tile_x, tile_y) sub-tile from an explicit (cols x rows) spritesheet
    // without requiring .mcmeta metadata (used by Create *_connected.png sheets and Lua plugins).
    [[nodiscard]] io::Result<std::shared_ptr<const DecodedTexture>> load_grid_tile(
        std::string_view sheet_texture_id,
        int cols,
        int rows,
        int tile_x,
        int tile_y);

    // Composites a 4-quadrant CTM / Fusion pieced tile (TL, TR, BL, BR) into an isolated single tile
    // (`mmep:qtile/<base>#<cache_tag>`) for 8-neighbor connected textures with zero mipmap bleed.
    // A quadrant tile of (-1, -1) reads that quadrant from base_texture_id; otherwise from sheet_texture_id
    // using (sheet_cols, sheet_rows).
    [[nodiscard]] io::Result<std::shared_ptr<const DecodedTexture>> load_quadrant_tile(
        std::string_view base_texture_id,
        std::string_view sheet_texture_id,
        int sheet_cols,
        int sheet_rows,
        std::array<std::pair<int, int>, 4> quad_tiles,
        std::string_view cache_tag);

    // Composites 4 quadrants (TL, TR, BL, BR) from up to 4 independent texture IDs (e.g. Athena CTM
    // 5-texture sets: empty, center, horizontal, vertical, particle) with zero mipmap bleed.
    [[nodiscard]] io::Result<std::shared_ptr<const DecodedTexture>> load_multi_quadrant_tile(
        std::array<std::string_view, 4> quad_texture_ids,
        std::string_view cache_tag);

    [[nodiscard]] const AssetVfs& vfs() const noexcept { return vfs_; }

    // Returns an already cached texture (disk-decoded or procedural) without touching VFS.
    [[nodiscard]] std::shared_ptr<const DecodedTexture> find_cached_texture(
        std::string_view texture_id) const;

    // Thread-safely registers (or returns existing) CPU-generated procedural texture
    // (e.g. composited banner layers). Key should use a unique namespace like "mmep:banner/...".
    // If out_inserted is non-null, sets *out_inserted = true iff this call inserted a new cache entry.
    [[nodiscard]] std::shared_ptr<const DecodedTexture> register_procedural_texture(
        std::string_view texture_id,
        int width,
        int height,
        std::vector<std::uint8_t> rgba,
        std::optional<AlphaClass> forced_alpha = std::nullopt,
        bool* out_inserted = nullptr);

    [[nodiscard]] std::size_t cached_count() const;

    // Per-registry procedural texture counters (reset on clear_cache / new export session)
    [[nodiscard]] std::size_t procedural_sign_count() const noexcept {
        return procedural_sign_count_.load(std::memory_order_relaxed);
    }
    void increment_procedural_sign_count() noexcept {
        procedural_sign_count_.fetch_add(1, std::memory_order_relaxed);
    }
    [[nodiscard]] std::size_t procedural_head_count() const noexcept {
        return procedural_head_count_.load(std::memory_order_relaxed);
    }
    void increment_procedural_head_count() noexcept {
        procedural_head_count_.fetch_add(1, std::memory_order_relaxed);
    }
    [[nodiscard]] std::size_t procedural_banner_count() const noexcept {
        return procedural_banner_count_.load(std::memory_order_relaxed);
    }
    void increment_procedural_banner_count() noexcept {
        procedural_banner_count_.fetch_add(1, std::memory_order_relaxed);
    }

private:
    const AssetVfs& vfs_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::shared_ptr<const DecodedTexture>> cache_;
    std::atomic<std::size_t> procedural_sign_count_{0};
    std::atomic<std::size_t> procedural_head_count_{0};
    std::atomic<std::size_t> procedural_banner_count_{0};
};

} // namespace mmep::assets
