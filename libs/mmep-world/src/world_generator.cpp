// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/world_generator.hpp"

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/clipboard.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/region_file.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::world {
namespace {

struct PresetConfig {
    std::string name;
    std::int32_t data_version = 4189;
    std::string mc_version = "1.21.4";
    ChunkStorageFormat storage = ChunkStorageFormat::Modern118Plus;
    PaletteSchema palette_schema = PaletteSchema::LegacyNameProperties;
    BiomeResolution biome_res = BiomeResolution::Grid4x4x4;
    std::int32_t min_y = -64;
    std::int32_t sea_y = 62;
    std::int32_t spawn_y = 74;
    double border_size = 512.0;
    bool legacy_biomes_3d = false;
    bool is_snapshot = false;
};

PresetConfig make_preset_config(std::string_view preset) {
    PresetConfig cfg;
    cfg.name = std::string(preset);
    if (preset == "legacy-1.16") {
        cfg.data_version = 2586;
        cfg.mc_version = "1.16.5";
        cfg.storage = ChunkStorageFormat::Anvil116To117;
        cfg.min_y = 0;
        cfg.sea_y = 62;
        cfg.spawn_y = 74;
        cfg.border_size = 512.0;
        cfg.legacy_biomes_3d = true;
    } else if (preset == "legacy-1.12") {
        cfg.data_version = 1343;
        cfg.mc_version = "1.12.2";
        cfg.storage = ChunkStorageFormat::AnvilPreFlattening;
        cfg.min_y = 0;
        cfg.sea_y = 62;
        cfg.spawn_y = 74;
        cfg.border_size = 512.0;
        cfg.legacy_biomes_3d = false;
    } else if (preset == "modern-26") {
        cfg.data_version = 5140;
        cfg.mc_version = "26.4-snapshot-2";
        cfg.storage = ChunkStorageFormat::Modern118Plus;
        cfg.palette_schema = PaletteSchema::ModernIdProperties;
        cfg.biome_res = BiomeResolution::PerBlock16x16x16;
        cfg.min_y = -64;
        cfg.sea_y = 62;
        cfg.spawn_y = 74;
        cfg.border_size = 512.0;
        cfg.is_snapshot = true;
    } else if (preset == "april-fools") {
        cfg.data_version = 3827;
        cfg.mc_version = "24w14potato (April Fools)";
        cfg.storage = ChunkStorageFormat::Modern118Plus;
        cfg.min_y = -64;
        cfg.sea_y = 62;
        cfg.spawn_y = 74;
        cfg.border_size = 512.0;
        cfg.is_snapshot = true;
    } else if (preset == "debug-grid") {
        cfg.data_version = 4189;
        cfg.mc_version = "1.21.4";
        cfg.storage = ChunkStorageFormat::Modern118Plus;
        cfg.min_y = 0;
        cfg.sea_y = 0;
        cfg.spawn_y = 72;
        cfg.border_size = 256.0;
    } else if (preset == "book-ban") {
        cfg.data_version = 4189;
        cfg.mc_version = "1.21.4";
        cfg.storage = ChunkStorageFormat::Modern118Plus;
        cfg.min_y = -64;
        cfg.sea_y = 62;
        cfg.spawn_y = 74;
        cfg.border_size = 256.0;
    } else if (preset == "megaworld") {
        cfg.data_version = 4189;
        cfg.mc_version = "1.21.4";
        cfg.storage = ChunkStorageFormat::Modern118Plus;
        cfg.min_y = -64;
        cfg.sea_y = 62;
        cfg.spawn_y = 74;
        cfg.border_size = 4096.0;
    } else {
        cfg.data_version = 4189;
        cfg.mc_version = "1.21.4";
        cfg.storage = ChunkStorageFormat::Modern118Plus;
        cfg.min_y = -64;
        cfg.sea_y = 62;
        cfg.spawn_y = 74;
        cfg.border_size = 512.0;
    }
    return cfg;
}

std::uint32_t hash2d(int x, int z, std::uint64_t seed) noexcept {
    std::uint64_t h = static_cast<std::uint64_t>(x) * 0x9E3779B97F4A7C15ULL ^
                      static_cast<std::uint64_t>(z) * 0xBF58476D1CE4E5B9ULL ^ seed;
    h ^= (h >> 30U);
    h *= 0xBF58476D1CE4E5B9ULL;
    h ^= (h >> 27U);
    return static_cast<std::uint32_t>(h);
}

io::Result<bool> write_level_dat(
    const std::filesystem::path& world_dir,
    const PresetConfig& cfg,
    const std::string& level_name,
    std::int32_t spawn_x,
    std::int32_t spawn_y,
    std::int32_t spawn_z,
    std::int64_t seed) {
    nbt::NbtCompound data;
    data.set("LevelName", nbt::NbtTag(level_name));
    data.set("version", nbt::NbtTag(static_cast<std::int32_t>(19133)));
    data.set("DataVersion", nbt::NbtTag(cfg.data_version));
    data.set("GameType", nbt::NbtTag(static_cast<std::int32_t>(1))); // Creative
    data.set("allowCommands", nbt::NbtTag(static_cast<std::int8_t>(1)));
    data.set("hardcore", nbt::NbtTag(static_cast<std::int8_t>(0)));
    data.set("SpawnX", nbt::NbtTag(spawn_x));
    data.set("SpawnY", nbt::NbtTag(spawn_y));
    data.set("SpawnZ", nbt::NbtTag(spawn_z));
    data.set("RandomSeed", nbt::NbtTag(seed));

    // World Border по умолчанию для мгновенной проверки границ мира
    data.set("BorderCenterX", nbt::NbtTag(0.0));
    data.set("BorderCenterZ", nbt::NbtTag(0.0));
    data.set("BorderSize", nbt::NbtTag(cfg.border_size));
    data.set("BorderWarningBlocks", nbt::NbtTag(5.0));
    data.set("BorderWarningTime", nbt::NbtTag(15.0));
    data.set("BorderSafeZone", nbt::NbtTag(5.0));
    data.set("BorderDamagePerBlock", nbt::NbtTag(0.2));

    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    data.set("LastPlayed", nbt::NbtTag(static_cast<std::int64_t>(now_ms)));

    nbt::NbtCompound ver;
    ver.set("Id", nbt::NbtTag(cfg.data_version));
    ver.set("Name", nbt::NbtTag(cfg.mc_version));
    ver.set("Snapshot", nbt::NbtTag(static_cast<std::int8_t>(cfg.is_snapshot ? 1 : 0)));
    data.set("Version", nbt::NbtTag(std::move(ver)));

    nbt::NbtCompound root;
    root.set("Data", nbt::NbtTag(std::move(data)));
    auto raw = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(root))});
    if (!raw) return raw.error();
    auto gz = io::gzip_compress(raw.value());
    if (!gz) return gz.error();
    return io::write_file_atomic_durable(world_dir / "level.dat", gz.value());
}

RawBlockEntity make_chest_be(BlockPos pos, int book_count) {
    nbt::NbtCompound be;
    be.set("id", nbt::NbtTag(std::string("minecraft:chest")));
    be.set("x", nbt::NbtTag(pos.x));
    be.set("y", nbt::NbtTag(pos.y));
    be.set("z", nbt::NbtTag(pos.z));

    nbt::NbtList items;
    items.element_type = nbt::TagType::Compound;
    const std::string page_text(1024, 'B');
    for (int slot = 0; slot < book_count; ++slot) {
        nbt::NbtCompound item;
        item.set("Slot", nbt::NbtTag(static_cast<std::int8_t>(slot % 27)));
        item.set("id", nbt::NbtTag(std::string("minecraft:written_book")));
        item.set("Count", nbt::NbtTag(static_cast<std::int8_t>(1)));

        nbt::NbtCompound tag;
        tag.set("title", nbt::NbtTag("StressBook_" + std::to_string(slot)));
        tag.set("author", nbt::NbtTag(std::string("MMEP_Bench")));
        nbt::NbtList pages;
        pages.element_type = nbt::TagType::String;
        for (int p = 0; p < 50; ++p) {
            pages.items.push_back(nbt::NbtTag(page_text));
        }
        tag.set("pages", nbt::NbtTag(std::move(pages)));
        item.set("tag", nbt::NbtTag(std::move(tag)));
        items.items.push_back(nbt::NbtTag(std::move(item)));
    }
    be.set("Items", nbt::NbtTag(std::move(items)));

    RawBlockEntity raw;
    raw.pos = pos;
    raw.id = "minecraft:chest";
    auto bytes = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(be))});
    if (bytes) {
        raw.raw_nbt = std::move(bytes.value());
    }
    return raw;
}

ChunkData build_terrain_chunk(
    int cx,
    int cz,
    const PresetConfig& cfg,
    std::uint64_t seed,
    BlockStateInterner& b_int,
    BiomeInterner& bm_int,
    bool add_book_ban_payload) {
    const auto bedrock = b_int.intern_simple("minecraft:bedrock");
    const auto stone = b_int.intern_simple("minecraft:stone");
    const auto deepslate = b_int.intern_simple(
        cfg.storage == ChunkStorageFormat::Modern118Plus ? "minecraft:deepslate" : "minecraft:stone");
    const auto dirt = b_int.intern_simple("minecraft:dirt");
    const auto grass = b_int.intern_simple("minecraft:grass_block");
    const auto sand = b_int.intern_simple("minecraft:sand");
    const auto water = b_int.intern_simple("minecraft:water");
    const auto coal_ore = b_int.intern_simple("minecraft:coal_ore");
    const auto iron_ore = b_int.intern_simple("minecraft:iron_ore");
    const auto diamond_ore = b_int.intern_simple("minecraft:diamond_ore");
    const auto oak_log = b_int.intern_simple("minecraft:oak_log");
    const auto oak_leaves = b_int.intern_simple("minecraft:oak_leaves");
    const auto birch_log = b_int.intern_simple("minecraft:birch_log");
    const auto birch_leaves = b_int.intern_simple("minecraft:birch_leaves");
    const auto spruce_log = b_int.intern_simple("minecraft:spruce_log");
    const auto spruce_leaves = b_int.intern_simple("minecraft:spruce_leaves");
    const auto stone_bricks = b_int.intern_simple("minecraft:stone_bricks");
    const auto oak_planks = b_int.intern_simple("minecraft:oak_planks");
    const auto glass = b_int.intern_simple("minecraft:glass");
    const auto chest = b_int.intern_simple("minecraft:chest");
    const auto torch = b_int.intern_simple("minecraft:torch");

    const auto bm_plains = bm_int.intern("minecraft:plains");
    const auto bm_forest = bm_int.intern("minecraft:forest");
    const auto bm_desert = bm_int.intern("minecraft:desert");
    const auto bm_taiga = bm_int.intern("minecraft:taiga");

    ChunkData c;
    c.pos = {cx, cz};
    c.data_version = cfg.data_version;
    c.y_pos = (cfg.min_y < 0) ? (cfg.min_y / 16) : 0;
    c.storage_format = cfg.storage;
    c.palette_schema = cfg.palette_schema;
    c.default_biome_resolution = cfg.biome_res;
    c.legacy_biomes_3d = cfg.legacy_biomes_3d;
    c.status = (cfg.storage == ChunkStorageFormat::Modern118Plus) ? "minecraft:full" : "full";

    const int quad = ((cx >= 0) ? 1 : 0) | ((cz >= 0) ? 2 : 0);
    const BiomeId chunk_biome = (quad == 0) ? bm_taiga
                              : (quad == 1) ? bm_forest
                              : (quad == 2) ? bm_desert
                                            : bm_plains;

    const std::int32_t stone_floor = std::max<std::int32_t>(cfg.min_y, 0);
    if (cfg.min_y < 0) {
        c.fill_local_box(0, 15, cfg.min_y, cfg.min_y, 0, 15, bedrock);
        c.fill_local_box(0, 15, cfg.min_y + 1, -1, 0, 15, deepslate);
    } else {
        c.fill_local_box(0, 15, 0, 0, 0, 15, bedrock);
    }

    int surf_y[16][16]{};
    for (int lz = 0; lz < 16; ++lz) {
        for (int lx = 0; lx < 16; ++lx) {
            const double wx = static_cast<double>(cx * 16 + lx);
            const double wz = static_cast<double>(cz * 16 + lz);
            const double h_d =
                66.0 +
                11.0 * std::sin(wx * 0.045 + static_cast<double>(seed & 0xFFU)) +
                9.0 * std::cos(wz * 0.052) +
                4.5 * std::sin((wx + wz) * 0.11);
            const int h = std::clamp(static_cast<int>(std::lround(h_d)), 48, 108);
            surf_y[lz][lx] = h;

            for (int y = std::max(1, stone_floor); y < h - 3; ++y) {
                RuntimeStateId mat = stone;
                const std::uint32_t ore_h = hash2d(cx * 16 + lx + y * 13, cz * 16 + lz - y * 7, seed);
                if (y < 16 && (ore_h & 0xFFU) == 0U) mat = diamond_ore;
                else if (y < 48 && (ore_h & 0x7FU) == 1U) mat = iron_ore;
                else if ((ore_h & 0x3FU) == 2U) mat = coal_ore;
                c.set_block(lx, y, lz, mat);
            }
            const bool is_desert = (chunk_biome == bm_desert);
            const bool underwater = (h <= cfg.sea_y);
            for (int y = std::max(1, h - 3); y < h; ++y) {
                c.set_block(lx, y, lz, (is_desert || underwater) ? sand : dirt);
            }
            c.set_block(lx, h, lz, (is_desert || underwater) ? sand : grass);
            if (underwater) {
                for (int y = h + 1; y <= cfg.sea_y; ++y) {
                    c.set_block(lx, y, lz, water);
                }
            }
        }
    }

    // Деревья на суше
    const std::uint32_t ch_hash = hash2d(cx, cz, seed);
    if (chunk_biome != bm_desert && (ch_hash & 0x03U) != 0U) {
        const int tx = 4 + static_cast<int>((ch_hash >> 4U) % 8U);
        const int tz = 4 + static_cast<int>((ch_hash >> 8U) % 8U);
        const int ty = surf_y[tz][tx];
        if (ty > cfg.sea_y + 1) {
            const auto log_id = (chunk_biome == bm_taiga) ? spruce_log
                              : ((ch_hash & 0x10U) ? birch_log : oak_log);
            const auto lvs_id = (chunk_biome == bm_taiga) ? spruce_leaves
                              : ((ch_hash & 0x10U) ? birch_leaves : oak_leaves);
            for (int y = ty + 1; y <= ty + 5; ++y) {
                c.set_block(tx, y, tz, log_id);
            }
            for (int dy = 3; dy <= 5; ++dy) {
                const int r = (dy == 5) ? 1 : 2;
                for (int dz = -r; dz <= r; ++dz) {
                    for (int dx = -r; dx <= r; ++dx) {
                        if (dx == 0 && dz == 0 && dy < 5) continue;
                        if (tx + dx >= 0 && tx + dx < 16 && tz + dz >= 0 && tz + dz < 16) {
                            c.set_block(tx + dx, ty + dy, tz + dz, lvs_id);
                        }
                    }
                }
            }
            c.set_block(tx, ty + 6, tz, lvs_id);
        }
    }

    // Сторожевая башня с сундуком и факелом в чанке (0, 0)
    if (cx == 0 && cz == 0) {
        const int by = std::max(cfg.sea_y + 1, surf_y[8][8]);
        c.fill_local_box(5, 10, by, by, 5, 10, stone_bricks);
        for (int y = by + 1; y <= by + 4; ++y) {
            for (int x = 5; x <= 10; ++x) {
                c.set_block(x, y, 5, (y == by + 2 && (x == 7 || x == 8)) ? glass : oak_planks);
                c.set_block(x, y, 10, (y == by + 2 && (x == 7 || x == 8)) ? glass : oak_planks);
            }
            for (int z = 6; z <= 9; ++z) {
                c.set_block(5, y, z, (y == by + 2 && (z == 7 || z == 8)) ? glass : oak_planks);
                c.set_block(10, y, z, (y == by + 2 && (z == 7 || z == 8)) ? glass : oak_planks);
            }
        }
        c.fill_local_box(5, 10, by + 5, by + 5, 5, 10, stone_bricks);
        c.set_block(7, by + 1, 7, chest);
        c.set_block(8, by + 1, 7, torch);
        c.block_entities.push_back(make_chest_be({7, by + 1, 7}, add_book_ban_payload ? 200 : 2));
    } else if (add_book_ban_payload) {
        const int by = std::max(cfg.sea_y + 1, surf_y[8][8]);
        c.set_block(8, by + 1, 8, chest);
        c.block_entities.push_back(make_chest_be({cx * 16 + 8, by + 1, cz * 16 + 8}, 200));
    }

    c.fill_biome_local_box(0, 15, cfg.min_y, 127, 0, 15, chunk_biome);
    c.dirty = false;
    return c;
}

std::vector<BlockState> build_debug_grid_palette() {
    std::vector<std::string> specs = {
        // Базовый рельеф и камни
        "minecraft:grass_block", "minecraft:grass_block[snowy=true]", "minecraft:dirt", "minecraft:podzol",
        "minecraft:stone", "minecraft:cobblestone", "minecraft:deepslate", "minecraft:granite",
        "minecraft:diorite", "minecraft:andesite", "minecraft:sand", "minecraft:red_sand",
        "minecraft:gravel", "minecraft:bedrock", "minecraft:obsidian", "minecraft:crying_obsidian",
        // Древесина и листва (вкл. неокрашенные cherry / pale_oak / azalea)
        "minecraft:oak_log", "minecraft:spruce_log", "minecraft:birch_log", "minecraft:jungle_log",
        "minecraft:acacia_log", "minecraft:dark_oak_log", "minecraft:cherry_log", "minecraft:pale_oak_log",
        "minecraft:oak_leaves[persistent=true]", "minecraft:spruce_leaves[persistent=true]",
        "minecraft:birch_leaves[persistent=true]", "minecraft:jungle_leaves[persistent=true]",
        "minecraft:cherry_leaves[persistent=true]", "minecraft:pale_oak_leaves[persistent=true]",
        "minecraft:azalea_leaves[persistent=true]", "minecraft:flowering_azalea_leaves[persistent=true]",
        // Трава, цветы и растения
        "minecraft:short_grass", "minecraft:fern", "minecraft:lily_pad",
        "minecraft:pink_petals[facing=north,flower_amount=4]",
        "minecraft:leaf_litter[facing=north,segment_amount=4]",
        "minecraft:wildflowers[facing=north,flower_amount=4]",
        "minecraft:dandelion", "minecraft:poppy", "minecraft:blue_orchid",
        "minecraft:sugar_cane", "minecraft:bamboo", "minecraft:cactus",
        // Стебли age 0..7
        "minecraft:melon_stem[age=0]", "minecraft:melon_stem[age=2]", "minecraft:melon_stem[age=4]",
        "minecraft:melon_stem[age=6]", "minecraft:melon_stem[age=7]", "minecraft:attached_pumpkin_stem[facing=north]",
        // Редстоун power 0..15 (проверка красного градиента)
        "minecraft:redstone_wire[power=0,north=side,south=side,east=side,west=side]",
        "minecraft:redstone_wire[power=3,north=side,south=side,east=side,west=side]",
        "minecraft:redstone_wire[power=7,north=side,south=side,east=side,west=side]",
        "minecraft:redstone_wire[power=11,north=side,south=side,east=side,west=side]",
        "minecraft:redstone_wire[power=15,north=side,south=side,east=side,west=side]",
        // Жидкости, waterlogged, heavy_core, stonecutter, lightning_rod, барьер
        "minecraft:water[level=0]", "minecraft:lava[level=0]",
        "minecraft:oak_stairs[facing=north,half=bottom,waterlogged=true]",
        "minecraft:oak_slab[type=bottom,waterlogged=true]",
        "minecraft:copper_grate[waterlogged=true]",
        "minecraft:oak_fence[waterlogged=true]",
        "minecraft:heavy_core", "minecraft:heavy_core[waterlogged=true]",
        "minecraft:stonecutter[facing=north]",
        "minecraft:lightning_rod[facing=up]",
        "minecraft:lightning_rod[facing=up,powered=true]",
        "minecraft:oxidized_lightning_rod[facing=up]",
        "minecraft:barrier",
        // Сундуки (обычный, ловушка, эндер, медные)
        "minecraft:chest[facing=south]",
        "minecraft:trapped_chest[facing=south]",
        "minecraft:ender_chest[facing=south]",
        "minecraft:copper_chest[facing=south]",
        "minecraft:exposed_copper_chest[facing=south]",
        "minecraft:weathered_copper_chest[facing=south]",
        "minecraft:oxidized_copper_chest[facing=south]",
        // Статуи медных големов (все 4 позы и стадии окисления)
        "minecraft:copper_golem_statue[facing=south,copper_golem_pose=standing]",
        "minecraft:exposed_copper_golem_statue[facing=south,copper_golem_pose=sitting]",
        "minecraft:weathered_copper_golem_statue[facing=south,copper_golem_pose=running]",
        "minecraft:oxidized_copper_golem_statue[facing=south,copper_golem_pose=star]",
        // Головы игроков и мобов (с реальными текстурами вместо soul_sand)
        "minecraft:player_head[rotation=0]",
        "minecraft:zombie_head[rotation=2]",
        "minecraft:creeper_head[rotation=4]",
        "minecraft:skeleton_skull[rotation=8]",
        "minecraft:wither_skeleton_skull[rotation=10]",
        "minecraft:piglin_head[rotation=12]",
        "minecraft:dragon_head[rotation=0]",
        // Прочие BlockEntities и декор
        "minecraft:shulker_box[facing=up]", "minecraft:decorated_pot",
        "minecraft:oak_sign[rotation=0]", "minecraft:lantern", "minecraft:glowstone",
        "minecraft:torch", "minecraft:sea_lantern", "minecraft:beacon",
        "minecraft:crafting_table", "minecraft:furnace[facing=south,lit=true]", "minecraft:anvil",
        // Руды и металлы
        "minecraft:coal_ore", "minecraft:iron_ore", "minecraft:copper_ore", "minecraft:gold_ore",
        "minecraft:redstone_ore", "minecraft:emerald_ore", "minecraft:lapis_ore", "minecraft:diamond_ore",
        "minecraft:iron_block", "minecraft:gold_block", "minecraft:diamond_block", "minecraft:emerald_block",
        "minecraft:copper_block", "minecraft:oxidized_copper", "minecraft:redstone_block",
        // Стёкла, шерсть, бетон, Незер и Энд
        "minecraft:glass", "minecraft:white_stained_glass", "minecraft:red_stained_glass",
        "minecraft:lime_stained_glass", "minecraft:blue_stained_glass", "minecraft:purple_stained_glass",
        "minecraft:white_wool", "minecraft:orange_wool", "minecraft:magenta_wool", "minecraft:light_blue_wool",
        "minecraft:yellow_wool", "minecraft:lime_wool", "minecraft:pink_wool", "minecraft:cyan_wool",
        "minecraft:purple_wool", "minecraft:blue_wool", "minecraft:red_wool", "minecraft:black_wool",
        "minecraft:white_concrete", "minecraft:red_concrete", "minecraft:yellow_concrete", "minecraft:blue_concrete",
        "minecraft:terracotta", "minecraft:prismarine", "minecraft:purpur_block", "minecraft:end_stone_bricks",
        "minecraft:netherrack", "minecraft:nether_bricks", "minecraft:magma_block", "minecraft:bone_block",
    };

    std::vector<BlockState> out;
    out.reserve(specs.size());
    for (const auto& s : specs) {
        if (auto p = parse_blockstate_string(s)) {
            out.push_back(std::move(p.value()));
        }
    }
    return out;
}

} // namespace

const std::vector<BenchWorldPresetInfo>& bench_world_presets() noexcept {
    static const std::vector<BenchWorldPresetInfo> kPresets = {
        {
            "standard",
            "Стандарт 1.21.4",
            "bench-standard",
            "Рельеф 1.21.4 (4 биома, руды, деревья, сторожевая башня, сундук и граница мира).",
        },
        {
            "debug-grid",
            "Галерея блоков + сущн.",
            "bench-debug-grid",
            "Полный стенд блоков и сущностей: сундуки, големы, головы, кровати, картины, рамки, лодки, стойки, вагонетки.",
        },
        {
            "megaworld",
            "Континент + LOD",
            "bench-megaworld",
            "Непрерывный 16×16-чанковый континент + 4 дальних острова в 4 регионах (400+ ч.) для теста LOD и 2D-карты.",
        },
        {
            "modern-26",
            "Snapshot 26.4",
            "bench-modern-26",
            "Новейший формат 26.4 (compact id/properties, 16×16×16 биомы, медные сундуки и големы).",
        },
        {
            "april-fools",
            "April Fools (24w14)",
            "bench-april-fools",
            "Тест первоапрельских снапшотов (нестандартный DataVersion, измерение potato, шуточные блоки).",
        },
        {
            "legacy-1.16",
            "Legacy 1.16.5",
            "bench-legacy-1.16",
            "Формат Anvil 1.16–1.17 (3D-биомы, Y 0..255) для проверки совместимости старых миров.",
        },
        {
            "legacy-1.12",
            "Legacy 1.12.2",
            "bench-legacy-1.12",
            "До-flattening формат Anvil 1.12.2 (числовые ID и метаданные блоков).",
        },
        {
            "book-ban",
            "Стресс NBT (Книги)",
            "bench-book-ban",
            "Стресс-тест чанков с сундуками, переполненными 200 книгами с огромным NBT.",
        },
    };
    return kPresets;
}

const BenchWorldPresetInfo* find_bench_world_preset(std::string_view preset) noexcept {
    for (const auto& p : bench_world_presets()) {
        if (p.id == preset) {
            return &p;
        }
    }
    return nullptr;
}

bool is_valid_bench_world_preset(std::string_view preset) noexcept {
    return find_bench_world_preset(preset) != nullptr;
}

io::Result<BenchWorldReport> generate_bench_world(const BenchWorldOptions& opts) {
    if (!is_valid_bench_world_preset(opts.preset)) {
        return io::make_error("Неизвестный пресет тестового мира: " + opts.preset);
    }
    if (opts.output_dir.empty()) {
        return io::make_error("Не указана выходная папка тестового мира");
    }

    const int req_chunks = std::clamp(opts.chunks, 4, 4096);
    const int mega_regions_side = std::clamp(opts.regions_side, 2, 16);
    const std::uint64_t seed = opts.seed;

    const auto t0 = std::chrono::steady_clock::now();
    std::error_code ec;
    std::filesystem::create_directories(opts.output_dir / "region", ec);
    if (ec) {
        return io::make_error("Не удалось создать папку тестового мира: " + ec.message());
    }

    const PresetConfig cfg = make_preset_config(opts.preset);
    BlockStateInterner b_int;
    BiomeInterner bm_int;

    std::map<RegionPos, std::map<RegionChunkKey, std::optional<RawChunkPayload>>> region_batches;
    std::size_t total_chunks = 0;

    auto push_chunk = [&](const ChunkData& c) -> io::Result<bool> {
        auto encoded = encode_chunk_nbt(c, b_int, bm_int);
        if (!encoded) return encoded.error();
        auto wire = nbt::serialize_nbt(encoded.value());
        if (!wire) return wire.error();
        const RegionPos rpos{chunk_to_region(c.pos.x), chunk_to_region(c.pos.z)};
        const RegionChunkKey key{chunk_local_in_region(c.pos.x), chunk_local_in_region(c.pos.z)};
        region_batches[rpos][key] = RawChunkPayload{kChunkCompZlib, 1700000000U, std::move(wire.value())};
        ++total_chunks;
        return true;
    };

    if (opts.preset == "debug-grid") {
        const auto palette = build_debug_grid_palette();
        const int cols = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(palette.size()))));
        const auto floor_block = b_int.intern_simple("minecraft:light_gray_concrete");
        const auto plains = bm_int.intern("minecraft:plains");

        std::map<ChunkPos, ChunkData> chunks;
        auto get_or_make = [&](ChunkPos cp) -> ChunkData& {
            auto [it, inserted] = chunks.emplace(cp, ChunkData{});
            if (inserted) {
                auto& c = it->second;
                c.pos = cp;
                c.data_version = cfg.data_version;
                c.y_pos = 0;
                c.storage_format = cfg.storage;
                c.status = "minecraft:full";
                c.fill_local_box(0, 15, 60, 60, 0, 15, floor_block);
                c.fill_biome_local_box(0, 15, 0, 95, 0, 15, plains);
            }
            return it->second;
        };

        auto place_world_block = [&](int gx, int gy, int gz, const BlockState& bs) {
            const ChunkPos cp{block_to_chunk(gx), block_to_chunk(gz)};
            auto& c = get_or_make(cp);
            c.set_block(
                block_local_in_section(gx),
                gy,
                block_local_in_section(gz),
                b_int.intern(bs));
        };

        for (std::size_t i = 0; i < palette.size(); ++i) {
            const int gx = static_cast<int>(i % static_cast<std::size_t>(cols)) * 2 + 1;
            const int gz = static_cast<int>(i / static_cast<std::size_t>(cols)) * 2 + 1;
            place_world_block(gx, 70, gz, palette[i]);
        }

        // Отдельный ряд тестовых сборок: двойные сундуки, стеклянные панели, стол со ступенями (uvlock),
        // снег layers=8 рядом с layers=1, куст еловой листвы, сталактит, горшок с маком и наклонная вода/лава
        const int showcase_z = (static_cast<int>(palette.size()) / std::max(1, cols) + 2) * 2 + 1;
        auto place_spec = [&](int gx, int gy, int gz, std::string_view spec) {
            if (auto p = parse_blockstate_string(spec)) {
                place_world_block(gx, gy, gz, p.value());
            }
        };
        place_spec(2, 70, showcase_z, "minecraft:chest[facing=south,type=left]");
        place_spec(1, 70, showcase_z, "minecraft:chest[facing=south,type=right]");
        place_spec(6, 70, showcase_z, "minecraft:copper_chest[facing=south,type=left]");
        place_spec(5, 70, showcase_z, "minecraft:copper_chest[facing=south,type=right]");

        // 3x2 окно из обычных и голубых стеклянных панелей (проверка стыков и прозрачности)
        for (int dy = 0; dy < 2; ++dy) {
            place_spec(9,  70 + dy, showcase_z, "minecraft:glass_pane[east=true,west=false,north=false,south=false]");
            place_spec(10, 70 + dy, showcase_z, "minecraft:glass_pane[east=true,west=true,north=false,south=false]");
            place_spec(11, 70 + dy, showcase_z, "minecraft:glass_pane[east=false,west=true,north=false,south=false]");
            place_spec(13, 70 + dy, showcase_z, "minecraft:light_blue_stained_glass_pane[east=true,west=false,north=false,south=false]");
            place_spec(14, 70 + dy, showcase_z, "minecraft:light_blue_stained_glass_pane[east=true,west=true,north=false,south=false]");
            place_spec(15, 70 + dy, showcase_z, "minecraft:light_blue_stained_glass_pane[east=false,west=true,north=false,south=false]");
        }

        // Стол: перевёрнутые еловые ступени + плита + горшок с маком (проверка uvlock и cross без чёрных точек)
        place_spec(17, 70, showcase_z, "minecraft:spruce_stairs[facing=east,half=top,shape=straight]");
        place_spec(18, 70, showcase_z, "minecraft:spruce_slab[type=top]");
        place_spec(19, 70, showcase_z, "minecraft:spruce_stairs[facing=west,half=top,shape=straight]");
        place_spec(18, 71, showcase_z, "minecraft:potted_poppy");

        // Снег layers=8 рядом с layers=1 (проверка отсутствия X-Ray дыр)
        place_spec(21, 70, showcase_z, "minecraft:snow[layers=8]");
        place_spec(22, 70, showcase_z, "minecraft:snow[layers=1]");

        // 2x2x2 еловая листва (проверка отсутствия Z-fighting в Cycles) + сталактит
        for (int dy = 0; dy < 2; ++dy) {
            for (int dz = 0; dz < 2; ++dz) {
                for (int dx = 0; dx < 2; ++dx) {
                    place_spec(24 + dx, 70 + dy, showcase_z + dz, "minecraft:spruce_leaves[persistent=true]");
                }
            }
        }
        place_spec(27, 70, showcase_z, "minecraft:pointed_dripstone[thickness=base,vertical_direction=up]");
        place_spec(27, 71, showcase_z, "minecraft:pointed_dripstone[thickness=tip,vertical_direction=up]");

        // Наклонный поток воды и лавы (level 0..4) + старый ID minecraft:grass (проверка алиаса 1.20.1 -> 26.x)
        for (int k = 0; k < 5; ++k) {
            place_spec(1 + k, 70, showcase_z + 3, "minecraft:water[level=" + std::to_string(k) + "]");
            place_spec(8 + k, 70, showcase_z + 3, "minecraft:lava[level=" + std::to_string(k) + "]");
        }
        place_spec(15, 70, showcase_z + 3, "minecraft:grass");
        place_spec(17, 70, showcase_z + 3, "minecraft:chain[axis=y]");
        // Кровати и баннер
        place_spec(20, 70, showcase_z + 3, "minecraft:red_bed[facing=north,part=foot]");
        place_spec(20, 70, showcase_z + 2, "minecraft:red_bed[facing=north,part=head]");
        place_spec(22, 70, showcase_z + 3, "minecraft:blue_bed[facing=north,part=foot]");
        place_spec(22, 70, showcase_z + 2, "minecraft:blue_bed[facing=north,part=head]");
        place_spec(24, 70, showcase_z + 3, "minecraft:red_banner[rotation=0]");

        // Галерея сущностей (entities/r.0.0.mca): стена с картинами и рамками, лодки/плот, стойка для брони и вагонетки
        const int ent_z = showcase_z + 7;
        for (int wx = 1; wx <= 17; ++wx) {
            for (int wy = 70; wy <= 73; ++wy) {
                place_spec(wx, wy, ent_z - 1, "minecraft:quartz_bricks");
            }
        }
        for (int wx = 19; wx <= 29; ++wx) {
            place_spec(wx, 69, ent_z + 1, "minecraft:stone_bricks");
            place_spec(wx, 70, ent_z + 1, "minecraft:rail[shape=east_west]");
        }

        // Формируем entities/r.X.Z.mca по чанкам
        std::map<ChunkPos, std::vector<nbt::NbtCompound>> entities_by_chunk;
        auto push_ent = [&](int ex_blk, int ez_blk, nbt::NbtCompound ent) {
            entities_by_chunk[ChunkPos{block_to_chunk(ex_blk), block_to_chunk(ez_blk)}].push_back(std::move(ent));
        };
        auto make_pos_list = [](double x, double y, double z) {
            nbt::NbtList l;
            l.element_type = nbt::TagType::Double;
            l.items.push_back(nbt::NbtTag(x));
            l.items.push_back(nbt::NbtTag(y));
            l.items.push_back(nbt::NbtTag(z));
            return l;
        };
        auto make_rot_list = [](float yaw, float pitch) {
            nbt::NbtList l;
            l.element_type = nbt::TagType::Float;
            l.items.push_back(nbt::NbtTag(yaw));
            l.items.push_back(nbt::NbtTag(pitch));
            return l;
        };

        // 1. Картины на стене (facing=South -> +Z)
        auto add_painting = [&](double px, double py, double pz, std::string variant) {
            nbt::NbtCompound e;
            e.set("id", nbt::NbtTag(std::string("minecraft:painting")));
            e.set("Pos", nbt::NbtTag(make_pos_list(px, py, pz)));
            e.set("Rotation", nbt::NbtTag(make_rot_list(0.0f, 0.0f)));
            e.set("facing", nbt::NbtTag(static_cast<std::int8_t>(0))); // 2D South (+Z) for DV 4189
            e.set("variant", nbt::NbtTag(std::move(variant)));
            push_ent(static_cast<int>(std::floor(px)), static_cast<int>(std::floor(pz)), std::move(e));
        };
        add_painting(2.5, 71.5, static_cast<double>(ent_z) + 0.03125, "minecraft:kebab");
        add_painting(5.0, 72.0, static_cast<double>(ent_z) + 0.03125, "minecraft:wither");
        add_painting(9.0, 72.0, static_cast<double>(ent_z) + 0.03125, "minecraft:fighters");

        // 2. Рамка и светящиеся рамки (с 3D-предметами и 3D-блоком)
        auto add_item_frame = [&](double px, double py, double pz, bool glow, std::string item_id, std::int8_t rot = 0) {
            nbt::NbtCompound e;
            e.set("id", nbt::NbtTag(std::string(glow ? "minecraft:glow_item_frame" : "minecraft:item_frame")));
            e.set("Pos", nbt::NbtTag(make_pos_list(px, py, pz)));
            e.set("Facing", nbt::NbtTag(static_cast<std::int8_t>(3))); // 3D South (+Z)
            nbt::NbtCompound itm;
            itm.set("id", nbt::NbtTag(std::move(item_id)));
            itm.set("count", nbt::NbtTag(static_cast<std::int32_t>(1)));
            e.set("Item", nbt::NbtTag(std::move(itm)));
            e.set("ItemRotation", nbt::NbtTag(rot));
            push_ent(static_cast<int>(std::floor(px)), static_cast<int>(std::floor(pz)), std::move(e));
        };
        add_item_frame(12.5, 71.5, static_cast<double>(ent_z) + 0.03125, false, "minecraft:diamond_sword", 0);
        add_item_frame(14.5, 71.5, static_cast<double>(ent_z) + 0.03125, true, "minecraft:golden_apple", 0);
        add_item_frame(16.5, 71.5, static_cast<double>(ent_z) + 0.03125, true, "minecraft:diamond_block", 1);

        // 3. Лодка, грузовая лодка (вишнёвая), бамбуковый плот, стойка для брони и 5 вагонеток
        auto add_simple_ent = [&](std::string id, double px, double py, double pz, float yaw,
                                  std::string variant = {}, bool show_arms = false) {
            nbt::NbtCompound e;
            e.set("id", nbt::NbtTag(std::move(id)));
            e.set("Pos", nbt::NbtTag(make_pos_list(px, py, pz)));
            e.set("Rotation", nbt::NbtTag(make_rot_list(yaw, 0.0f)));
            if (!variant.empty()) e.set("Type", nbt::NbtTag(std::move(variant)));
            if (show_arms) e.set("ShowArms", nbt::NbtTag(static_cast<std::int8_t>(1)));
            push_ent(static_cast<int>(std::floor(px)), static_cast<int>(std::floor(pz)), std::move(e));
        };
        add_simple_ent("minecraft:oak_boat", 3.5, 70.0, static_cast<double>(ent_z) + 3.0, 25.0f, "oak");
        add_simple_ent("minecraft:cherry_chest_boat", 7.5, 70.0, static_cast<double>(ent_z) + 3.0, -20.0f, "cherry");
        add_simple_ent("minecraft:bamboo_chest_raft", 11.5, 70.0, static_cast<double>(ent_z) + 3.2, 15.0f, "bamboo");
        add_simple_ent("minecraft:armor_stand", 15.5, 70.0, static_cast<double>(ent_z) + 2.5, 0.0f, {}, true);
        add_simple_ent("minecraft:minecart", 20.0, 70.06, static_cast<double>(ent_z) + 1.5, 0.0f);
        add_simple_ent("minecraft:chest_minecart", 22.0, 70.06, static_cast<double>(ent_z) + 1.5, 0.0f);
        add_simple_ent("minecraft:tnt_minecart", 24.0, 70.06, static_cast<double>(ent_z) + 1.5, 0.0f);
        add_simple_ent("minecraft:furnace_minecart", 26.0, 70.06, static_cast<double>(ent_z) + 1.5, 0.0f);
        add_simple_ent("minecraft:hopper_minecart", 28.0, 70.06, static_cast<double>(ent_z) + 1.5, 0.0f);

        for (auto& [cp, c] : chunks) {
            (void)cp;
            c.dirty = false;
            if (auto r = push_chunk(c); !r) {
                return r.error();
            }
        }

        // Записываем entities/r.X.Z.mca
        if (!entities_by_chunk.empty()) {
            std::filesystem::create_directories(opts.output_dir / "entities", ec);
            std::map<RegionPos, std::map<RegionChunkKey, std::optional<RawChunkPayload>>> ent_regions;
            for (auto& [cp, elist] : entities_by_chunk) {
                nbt::NbtCompound root;
                root.set("DataVersion", nbt::NbtTag(cfg.data_version));
                nbt::IntArray pos_arr = {cp.x, cp.z};
                root.set("Position", nbt::NbtTag(std::move(pos_arr)));
                nbt::NbtList nl;
                nl.element_type = nbt::TagType::Compound;
                for (auto& ecmp : elist) {
                    nl.items.push_back(nbt::NbtTag(std::move(ecmp)));
                }
                root.set("Entities", nbt::NbtTag(std::move(nl)));
                auto wire = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(root))});
                if (!wire) return wire.error();
                const RegionPos rpos{chunk_to_region(cp.x), chunk_to_region(cp.z)};
                const RegionChunkKey key{chunk_local_in_region(cp.x), chunk_local_in_region(cp.z)};
                ent_regions[rpos][key] = RawChunkPayload{kChunkCompZlib, 1700000000U, std::move(wire.value())};
            }
            for (auto& [rpos, emap] : ent_regions) {
                const auto emca = opts.output_dir / "entities" /
                    ("r." + std::to_string(rpos.x) + "." + std::to_string(rpos.z) + ".mca");
                if (auto wr = write_region_chunks_atomic(emca, rpos, emap); !wr) {
                    return wr.error();
                }
            }
        }
    } else if (opts.preset == "megaworld") {
        // Реалистичный непрерывный многобиомный континент 16x16 чанков (256 ч. в центре через 4 региона)
        // + 4 крупных дальних острова (6x6 чанков каждый) в соседних регионах для полноценного теста LOD и 2D-карты!
        const int main_half = std::clamp(mega_regions_side + 3, 6, 12); // при regions_side=5 -> 16x16 = 256 ч.
        for (int cz = -main_half; cz < main_half; ++cz) {
            for (int cx = -main_half; cx < main_half; ++cx) {
                auto c = build_terrain_chunk(cx, cz, cfg, seed, b_int, bm_int, false);
                if (auto r = push_chunk(c); !r) {
                    return r.error();
                }
            }
        }
        // 4 живописных дальних острова-аванпоста в соседних регионах (без рваных 4x4 столбов)
        constexpr int kOutpostCenters[4][2] = {
            {36, 36},
            {-42, 36},
            {36, -42},
            {-42, -42},
        };
        for (const auto& oc : kOutpostCenters) {
            for (int dz = 0; dz < 6; ++dz) {
                for (int dx = 0; dx < 6; ++dx) {
                    auto c = build_terrain_chunk(oc[0] + dx, oc[1] + dz, cfg, seed + 77ULL, b_int, bm_int, false);
                    if (auto r = push_chunk(c); !r) {
                        return r.error();
                    }
                }
            }
        }
    } else {
        const int side = (opts.preset == "book-ban")
            ? 4
            : std::max(2, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(req_chunks)))));
        const int half = side / 2;
        for (int cz = -half; cz < -half + side; ++cz) {
            for (int cx = -half; cx < -half + side; ++cx) {
                const bool bomb = (opts.preset == "book-ban") && ((cx == 0 && cz == 0) || (cx == 1 && cz == 0));
                auto c = build_terrain_chunk(cx, cz, cfg, seed, b_int, bm_int, bomb);
                if (opts.preset == "april-fools" && cx == 0 && cz == 0) {
                    // Добавляем шуточные блоки April Fools (24w14potato / 20w14infinite)
                    const auto pot = b_int.intern_simple("minecraft:poisonous_potato_block");
                    const auto flt = b_int.intern_simple("minecraft:floatater");
                    const auto ant = b_int.intern_simple("minecraft:ant");
                    c.set_block(4, cfg.spawn_y + 1, 4, pot);
                    c.set_block(5, cfg.spawn_y + 1, 4, flt);
                    c.set_block(6, cfg.spawn_y + 1, 4, ant);
                } else if (opts.preset == "modern-26" && cx == 0 && cz == 0) {
                    if (auto cc = parse_blockstate_string("minecraft:copper_chest[facing=south]")) {
                        c.set_block(4, cfg.spawn_y + 1, 4, b_int.intern(cc.value()));
                    }
                    if (auto cg = parse_blockstate_string("minecraft:copper_golem_statue[facing=south,copper_golem_pose=star]")) {
                        c.set_block(6, cfg.spawn_y + 1, 4, b_int.intern(cg.value()));
                    }
                }
                if (auto r = push_chunk(c); !r) {
                    return r.error();
                }
            }
        }
    }

    for (auto& [rpos, chunk_map] : region_batches) {
        const auto mca_path = opts.output_dir / "region" /
            ("r." + std::to_string(rpos.x) + "." + std::to_string(rpos.z) + ".mca");
        auto wr = write_region_chunks_atomic(mca_path, rpos, chunk_map);
        if (!wr) {
            return wr.error();
        }
    }

    // Для April Fools дополнительно создаём нестандартное измерение dimensions/minecraft/potato/
    if (opts.preset == "april-fools") {
        const auto dim_reg_dir = opts.output_dir / "dimensions" / "minecraft" / "potato" / "region";
        std::filesystem::create_directories(dim_reg_dir, ec);
        std::map<RegionChunkKey, std::optional<RawChunkPayload>> pot_chunks;
        for (int cz = 0; cz < 2; ++cz) {
            for (int cx = 0; cx < 2; ++cx) {
                auto c = build_terrain_chunk(cx, cz, cfg, seed + 2414ULL, b_int, bm_int, false);
                const auto pot = b_int.intern_simple("minecraft:poisonous_potato_block");
                c.fill_local_box(6, 9, cfg.spawn_y + 1, cfg.spawn_y + 3, 6, 9, pot);
                auto encoded = encode_chunk_nbt(c, b_int, bm_int);
                if (!encoded) return encoded.error();
                auto wire = nbt::serialize_nbt(encoded.value());
                if (!wire) return wire.error();
                pot_chunks[{cx, cz}] = RawChunkPayload{kChunkCompZlib, 1700000000U, std::move(wire.value())};
            }
        }
        if (auto wr = write_region_chunks_atomic(dim_reg_dir / "r.0.0.mca", RegionPos{0, 0}, pot_chunks); !wr) {
            return wr.error();
        }
    }

    const std::string level_name = "MMEP Bench (" + opts.preset + ")";
    if (auto lr = write_level_dat(
            opts.output_dir,
            cfg,
            level_name,
            8,
            cfg.spawn_y,
            8,
            static_cast<std::int64_t>(seed));
        !lr) {
        return lr.error();
    }

    // Записываем маркер версии генератора, чтобы устаревшие кэшированные тестовые миры обновлялись автоматически
    {
        const std::string ver_str = std::string(kBenchWorldGeneratorVersion) + "\n";
        std::vector<std::uint8_t> ver_bytes(ver_str.begin(), ver_str.end());
        (void)io::write_file_atomic_durable(opts.output_dir / ".mmep_bench_version", ver_bytes);
    }

    BenchWorldReport report;
    report.output_dir = opts.output_dir;
    report.preset = opts.preset;
    report.mc_version = cfg.mc_version;
    report.data_version = cfg.data_version;
    report.chunks_written = total_chunks;
    report.regions_written = region_batches.size();
    report.seed = seed;
    report.elapsed_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
    return report;
}

} // namespace mmep::world
