// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/mod_adapter.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/result.hpp"
#include "mmep/mesher/mesh_data.hpp"
#include "mmep/mod_codecs/mod_codec.hpp"
#include "mmep/world/world_session.hpp"

#include <atomic>
#include <map>
#include <memory>
#include <set>
#include <string>

namespace mmep::mesher {

enum class AnimatableCategory : std::uint8_t {
    None = 0,
    Door,
    Trapdoor,
    FenceGate,
    Chest,
    Piston,
    Lever,
    Button,
    PressurePlate,
    Sign,
    Banner,
    Head,
    Bell,
    Count,
};

// Clean-room options for splitting animatable Minecraft blocks into separate Blender nodes
// with natural hinge/base pivots and optional spatial XYZ mask + ID filter.
struct AnimatableSplitOptions {
    bool enabled = false;
    bool doors = true;
    bool trapdoors = true;
    bool fence_gates = true;
    bool chests = true;
    bool pistons = false;
    bool levers = true;
    bool buttons = false;
    bool pressure_plates = false;
    bool signs = false;
    bool banners = false;
    bool heads = false;
    bool bells = false;

    // 0 = entire export box, 1 = only inside [mask_min..mask_max], 2 = exclude [mask_min..mask_max]
    int spatial_mask_mode = 0;
    world::BlockPos mask_min{0, 0, 0};
    world::BlockPos mask_max{0, 0, 0};
    std::string id_substring;
    std::size_t max_separated_objects = 4096;

    [[nodiscard]] bool is_category_enabled(AnimatableCategory cat) const noexcept {
        if (!enabled) return false;
        switch (cat) {
            case AnimatableCategory::Door:          return doors;
            case AnimatableCategory::Trapdoor:      return trapdoors;
            case AnimatableCategory::FenceGate:     return fence_gates;
            case AnimatableCategory::Chest:         return chests;
            case AnimatableCategory::Piston:        return pistons;
            case AnimatableCategory::Lever:         return levers;
            case AnimatableCategory::Button:        return buttons;
            case AnimatableCategory::PressurePlate: return pressure_plates;
            case AnimatableCategory::Sign:          return signs;
            case AnimatableCategory::Banner:        return banners;
            case AnimatableCategory::Head:          return heads;
            case AnimatableCategory::Bell:          return bells;
            case AnimatableCategory::None:
            case AnimatableCategory::Count:         return false;
        }
        return false;
    }

    [[nodiscard]] bool any_category_enabled() const noexcept {
        return enabled && (doors || trapdoors || fence_gates || chests || pistons ||
                           levers || buttons || pressure_plates || signs || banners || heads || bells);
    }
};

enum class MissingBlockMode : std::uint8_t {
    Include      = 0, // Включать прокси-кубы неизвестных блоков в основной меш
    SeparateNode = 1, // Отделить неизвестные блоки в отдельный узел MMEP_Missing_Blocks (без дыр в соседях)
    Exclude      = 2, // Полностью убрать неизвестные блоки из меша/экспорта (без дыр в соседях)
};

struct MeshOptions {
    bool face_culling = true;
    bool treat_outside_bounds_as_air = false; // Для среза выделения: рисовать сплошные внешние стенки по границам среза
    bool has_cutaway_bounds = false;          // Если true, внешние стенки среза строятся по [cutaway_min..cutaway_max] (для бесшовных тайлов!)
    world::BlockPos cutaway_min{0, 0, 0};
    world::BlockPos cutaway_max{0, 0, 0};
    bool cull_void_bottom = false;       // Cull downward faces on the lowest world layer (e.g. bedrock at Y=-64/0 facing void)
    std::int32_t world_min_y = -64;      // Lowest valid block Y of the world/dimension (used when cull_void_bottom is true)
    bool cull_caves = false;             // BFS from sky/open air to strip isolated underground caves
    bool surface_only = false;           // Fast large-area mode: meshes only visible top surface & cliffs (skips deep underground)
    bool surface_skip_nether_ceiling = false; // In Nether Surface-Only mode, skip bedrock ceiling down to first air before tracking surface
    bool custom_y_cut_enabled = false;   // Optional custom horizontal ceiling cut across ANY dimension (e.g. Y=126 in Nether, or slicing roofs)
    std::int32_t custom_y_cut_max = 320; // Inclusive upper Y boundary when custom_y_cut_enabled is true
    int surface_margin_below = 8;        // Depth margin below surface / cliff drop for overhangs, cave mouths & water
    bool center_xz_origin = false;       // If true, places local (0, 0, 0) at bottom-center of selection
    int biome_blend_radius = 2;          // 0 = sharp biome borders, 2 = 5x5 smooth biome blend
    bool include_fluids = true;          // Emit geometry for water, lava, waterlogged=true, seagrass/kelp
    bool include_entities = true;        // Emit geometry for authentic 3D entities (paintings, item frames, boats, armor stands, minecarts, end crystals, shulkers)
    bool include_display_entities = true;   // Рендерить minecraft:block_display / minecraft:item_display (кастомки датапаков 1.19.4+)
    bool separate_display_entities = false; // Отделить block_display/item_display в отдельный узел MMEP_DisplayEntities при экспорте в Blender
    bool include_generic_mob_markers = false; // Stylized placeholder markers for generic living mobs (hidden by default)
    bool solid_leaves = false;           // Render leaves as solid opaque cubes with internal face culling (huge triangle reduction)
    bool show_barrier_blocks = true;     // Render minecraft:barrier using crisp 3D prohibition cube (Cutout)
    bool emit_missing_cubes = true;      // Emit fallback proxy cube for missing/unloaded block models
    MissingBlockMode missing_block_mode = MissingBlockMode::Include; // Include / SeparateNode / Exclude
    bool highlight_missing_blocks = false; // Яркая контрастная подсветка неизвестных/недокачанных блоков (во вьюпорте и экспорте)
    bool colorize_missing_blocks = true; // Use procedural block colors instead of magenta checkerboards when models are missing
    bool deduplicate_double_sided_faces = false; // For Blender/OBJ/GLB raytracers: emit single sheet for cross plants & internal leaf seams (zero Z-fighting/shadow acne)
    bool split_by_block_type = false;    // Partition MeshBatch by block/entity ID (populates MeshResult::block_type_ids for SplitByBlockType export)

    // Опциональный фильтр видимости блоков (для 3D-вьюпорта и экспорта)
    bool hide_plants = false;            // Скрыть траву, цветы, листву, саженцы
    bool hide_stone_and_deepslate = false; // Скрыть камень/глубинный сланец (удобно для просмотра руд/построек)
    std::set<std::string> excluded_block_ids; // Точные ID блоков, исключённых из меша
    std::string only_block_substring;    // Если не пусто — строить только блоки, содержащие подстроку (без учёта регистра)
    const assets::ModAdapterRegistry* adapters = nullptr; // Опциональный реестр декларативных JSON-адаптеров модов
    const mod_codecs::ModCodecRegistry* mod_codecs = nullptr; // Опциональный реестр модульных C++ кодеков модов (nullptr = встроенные)
    AnimatableSplitOptions animatable_split{}; // Разделение анимируемых блоков на отдельные объекты (Blender GLB/OBJ)
    const std::atomic<bool>* cancel_flag = nullptr; // Опциональный флаг отмены мешинга (при отмене экспорта)
};

// Thread-safe read-only snapshot of preloaded chunks for lock-free multithreaded meshing.
struct ChunkGridSnapshot {
    const world::BlockStateInterner* block_interner = nullptr;
    const world::BiomeInterner* biome_interner = nullptr;
    std::map<world::ChunkPos, std::shared_ptr<const world::ChunkData>> chunks;
};

// Meshes [min_pos..max_pos] from an immutable chunk snapshot (safe to call concurrently from worker threads).
[[nodiscard]] io::Result<MeshResult> mesh_snapshot_box(
    const ChunkGridSnapshot& snapshot,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    const MeshOptions& options = {});

// Builds an ultra-fast macro-column opaque LOD mesh (cell_size = 2 or 4 blocks) for distant chunks.
// Uses ~50-250 triangles per chunk (20x-80x smaller than full detail) for smooth whole-world 3D viewing.
[[nodiscard]] io::Result<MeshResult> mesh_snapshot_chunk_lod(
    const ChunkGridSnapshot& snapshot,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    world::ChunkPos chunk_pos,
    int cell_size,
    std::int32_t min_y,
    std::int32_t max_y,
    const MeshOptions& options = {});

// Generates clean, origin-relative 3D mesh batches for an arbitrary world box [min_pos..max_pos].
// Reads 1-block neighbor border outside the box for seamless Face Culling and biome blending.
[[nodiscard]] io::Result<MeshResult> mesh_world_box(
    world::WorldSession& session,
    assets::ModelResolver& models,
    assets::TextureRegistry& textures,
    assets::BiomeColorRegistry& biomes,
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    const MeshOptions& options = {});

[[nodiscard]] AnimatableCategory classify_animatable_block(std::string_view block_id) noexcept;
[[nodiscard]] std::string_view animatable_category_name(AnimatableCategory cat) noexcept;
[[nodiscard]] std::map<AnimatableCategory, std::size_t> count_animatable_blocks_in_box(
    world::WorldSession& session,
    world::BlockPos min_pos,
    world::BlockPos max_pos,
    const AnimatableSplitOptions& split_opts);

} // namespace mmep::mesher
