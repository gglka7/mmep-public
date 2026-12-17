// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_gen_world.hpp"

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/clipboard.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/region_file.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::cli {
namespace {

struct PresetConfig {
    std::string name;
    std::int32_t data_version = 4189;
    std::string mc_version = "1.21.4";
    world::ChunkStorageFormat storage = world::ChunkStorageFormat::Modern118Plus;
    std::int32_t min_y = -64;
    std::int32_t sea_y = 62;
    std::int32_t spawn_y = 74;
    bool legacy_biomes_3d = false;
};

PresetConfig make_preset_config(std::string_view preset) {
    PresetConfig cfg;
    cfg.name = std::string(preset);
    if (preset == "legacy-1.16") {
        cfg.data_version = 2586;
        cfg.mc_version = "1.16.5";
        cfg.storage = world::ChunkStorageFormat::Anvil116To117;
        cfg.min_y = 0;
        cfg.sea_y = 62;
        cfg.spawn_y = 74;
        cfg.legacy_biomes_3d = true;
    } else if (preset == "legacy-1.12") {
        cfg.data_version = 1343;
        cfg.mc_version = "1.12.2";
        cfg.storage = world::ChunkStorageFormat::AnvilPreFlattening;
        cfg.min_y = 0;
        cfg.sea_y = 62;
        cfg.spawn_y = 74;
        cfg.legacy_biomes_3d = false;
    } else if (preset == "debug-grid") {
        cfg.data_version = 4189;
        cfg.mc_version = "1.21.4";
        cfg.storage = world::ChunkStorageFormat::Modern118Plus;
        cfg.min_y = 0;
        cfg.sea_y = 0;
        cfg.spawn_y = 72;
    } else {
        cfg.data_version = 4189;
        cfg.mc_version = "1.21.4";
        cfg.storage = world::ChunkStorageFormat::Modern118Plus;
        cfg.min_y = -64;
        cfg.sea_y = 62;
        cfg.spawn_y = 74;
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
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    data.set("LastPlayed", nbt::NbtTag(static_cast<std::int64_t>(now_ms)));

    nbt::NbtCompound ver;
    ver.set("Id", nbt::NbtTag(cfg.data_version));
    ver.set("Name", nbt::NbtTag(cfg.mc_version));
    ver.set("Snapshot", nbt::NbtTag(static_cast<std::int8_t>(0)));
    data.set("Version", nbt::NbtTag(std::move(ver)));

    nbt::NbtCompound root;
    root.set("Data", nbt::NbtTag(std::move(data)));
    auto raw = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(root))});
    if (!raw) return raw.error();
    auto gz = io::gzip_compress(raw.value());
    if (!gz) return gz.error();
    return io::write_file_atomic_durable(world_dir / "level.dat", gz.value());
}

world::RawBlockEntity make_chest_be(world::BlockPos pos, int book_count) {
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

    world::RawBlockEntity raw;
    raw.pos = pos;
    raw.id = "minecraft:chest";
    auto bytes = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(be))});
    if (bytes) {
        raw.raw_nbt = std::move(bytes.value());
    }
    return raw;
}

world::ChunkData build_terrain_chunk(
    int cx,
    int cz,
    const PresetConfig& cfg,
    std::uint64_t seed,
    world::BlockStateInterner& b_int,
    world::BiomeInterner& bm_int,
    bool add_book_ban_payload) {
    const auto bedrock = b_int.intern_simple("minecraft:bedrock");
    const auto stone = b_int.intern_simple("minecraft:stone");
    const auto deepslate = b_int.intern_simple(
        cfg.storage == world::ChunkStorageFormat::Modern118Plus ? "minecraft:deepslate" : "minecraft:stone");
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

    world::ChunkData c;
    c.pos = {cx, cz};
    c.data_version = cfg.data_version;
    c.y_pos = (cfg.min_y < 0) ? (cfg.min_y / 16) : 0;
    c.storage_format = cfg.storage;
    c.legacy_biomes_3d = cfg.legacy_biomes_3d;
    c.status = (cfg.storage == world::ChunkStorageFormat::Modern118Plus) ? "minecraft:full" : "full";

    const int quad = ((cx >= 0) ? 1 : 0) | ((cz >= 0) ? 2 : 0);
    const world::BiomeId chunk_biome = (quad == 0) ? bm_taiga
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
                world::RuntimeStateId mat = stone;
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

    // Trees on dry land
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

    // Small watchtower with chest & torch in origin chunk (0, 0)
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

    // Apply biomes to all sections
    c.fill_biome_local_box(0, 15, cfg.min_y, 127, 0, 15, chunk_biome);
    c.dirty = false;
    return c;
}

std::vector<world::BlockState> build_debug_grid_palette() {
    std::vector<std::string> specs = {
        // Basic terrain & stones
        "minecraft:grass_block", "minecraft:grass_block[snowy=true]", "minecraft:dirt", "minecraft:podzol",
        "minecraft:stone", "minecraft:cobblestone", "minecraft:deepslate", "minecraft:granite",
        "minecraft:diorite", "minecraft:andesite", "minecraft:sand", "minecraft:red_sand",
        "minecraft:gravel", "minecraft:bedrock", "minecraft:obsidian", "minecraft:crying_obsidian",
        // Wood & leaves (including untinted cherry / pale_oak / azalea)
        "minecraft:oak_log", "minecraft:spruce_log", "minecraft:birch_log", "minecraft:jungle_log",
        "minecraft:acacia_log", "minecraft:dark_oak_log", "minecraft:cherry_log", "minecraft:pale_oak_log",
        "minecraft:oak_leaves[persistent=true]", "minecraft:spruce_leaves[persistent=true]",
        "minecraft:birch_leaves[persistent=true]", "minecraft:jungle_leaves[persistent=true]",
        "minecraft:cherry_leaves[persistent=true]", "minecraft:pale_oak_leaves[persistent=true]",
        "minecraft:azalea_leaves[persistent=true]", "minecraft:flowering_azalea_leaves[persistent=true]",
        // Foliage & flowers
        "minecraft:short_grass", "minecraft:fern", "minecraft:lily_pad", "minecraft:pink_petals",
        "minecraft:leaf_litter", "minecraft:dandelion", "minecraft:poppy", "minecraft:blue_orchid",
        "minecraft:sugar_cane", "minecraft:bamboo", "minecraft:cactus",
        // Stems age 0..7
        "minecraft:melon_stem[age=0]", "minecraft:melon_stem[age=2]", "minecraft:melon_stem[age=4]",
        "minecraft:melon_stem[age=6]", "minecraft:melon_stem[age=7]", "minecraft:attached_pumpkin_stem[facing=north]",
        // Redstone wire power 0..15 (verifies red gradient, never green!)
        "minecraft:redstone_wire[power=0,north=side,south=side,east=side,west=side]",
        "minecraft:redstone_wire[power=3,north=side,south=side,east=side,west=side]",
        "minecraft:redstone_wire[power=7,north=side,south=side,east=side,west=side]",
        "minecraft:redstone_wire[power=11,north=side,south=side,east=side,west=side]",
        "minecraft:redstone_wire[power=15,north=side,south=side,east=side,west=side]",
        // Water & waterlogged Z-fighting check + bare texture key heavy_core + stonecutter + lightning_rod
        "minecraft:water[level=0]", "minecraft:lava[level=0]",
        "minecraft:oak_stairs[facing=north,half=bottom,waterlogged=true]",
        "minecraft:oak_slab[type=bottom,waterlogged=true]",
        "minecraft:copper_grate[waterlogged=true]",
        "minecraft:oak_fence[waterlogged=true]",
        "minecraft:heavy_core", "minecraft:heavy_core[waterlogged=true]",
        "minecraft:stonecutter[facing=north]", "minecraft:lightning_rod[facing=up]",
        // Builtin BlockEntities & decor
        "minecraft:chest[facing=south]", "minecraft:ender_chest[facing=south]",
        "minecraft:shulker_box[facing=up]", "minecraft:decorated_pot",
        "minecraft:oak_sign[rotation=0]", "minecraft:lantern", "minecraft:glowstone",
        "minecraft:torch", "minecraft:sea_lantern", "minecraft:beacon",
        "minecraft:crafting_table", "minecraft:furnace[facing=south,lit=true]", "minecraft:anvil",
        // Ores & metals
        "minecraft:coal_ore", "minecraft:iron_ore", "minecraft:copper_ore", "minecraft:gold_ore",
        "minecraft:redstone_ore", "minecraft:emerald_ore", "minecraft:lapis_ore", "minecraft:diamond_ore",
        "minecraft:iron_block", "minecraft:gold_block", "minecraft:diamond_block", "minecraft:emerald_block",
        "minecraft:copper_block", "minecraft:oxidized_copper", "minecraft:redstone_block",
        // Glass & colors
        "minecraft:glass", "minecraft:white_stained_glass", "minecraft:red_stained_glass",
        "minecraft:lime_stained_glass", "minecraft:blue_stained_glass", "minecraft:purple_stained_glass",
        "minecraft:white_wool", "minecraft:orange_wool", "minecraft:magenta_wool", "minecraft:light_blue_wool",
        "minecraft:yellow_wool", "minecraft:lime_wool", "minecraft:pink_wool", "minecraft:cyan_wool",
        "minecraft:purple_wool", "minecraft:blue_wool", "minecraft:red_wool", "minecraft:black_wool",
        "minecraft:white_concrete", "minecraft:red_concrete", "minecraft:yellow_concrete", "minecraft:blue_concrete",
        "minecraft:terracotta", "minecraft:prismarine", "minecraft:purpur_block", "minecraft:end_stone_bricks",
        "minecraft:netherrack", "minecraft:nether_bricks", "minecraft:magma_block", "minecraft:bone_block",
    };

    std::vector<world::BlockState> out;
    out.reserve(specs.size());
    for (const auto& s : specs) {
        if (auto p = world::parse_blockstate_string(s)) {
            out.push_back(std::move(p.value()));
        }
    }
    return out;
}

} // namespace

int cmd_gen_bench_world(int argc, char** argv) {
    if (argc < 3 || std::string_view(argv[2]) == "--help") {
        std::cout
            << "Usage: mmep-cli gen-bench-world <out_dir> [options]\n"
            << "Options:\n"
            << "  --preset <standard|debug-grid|book-ban|legacy-1.16|legacy-1.12|megaworld>\n"
            << "  --chunks <N>    Approximate chunk count for standard/legacy presets (default: 64)\n"
            << "  --regions <R>   Grid side in .mca regions for megaworld preset (default: 5 -> 5x5 = 25 regions)\n"
            << "  --seed <S>      Deterministic RNG seed (default: 202604)\n";
        return argc < 3 ? 1 : 0;
    }

    const std::filesystem::path out_dir = io::path_from_utf8(argv[2]);
    std::string preset = "standard";
    int req_chunks = 64;
    int mega_regions_side = 5;
    std::uint64_t seed = 202604ULL;

    for (int i = 3; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto take_val = [&](std::string_view key) -> std::optional<std::string_view> {
            if (arg.starts_with(key) && arg.size() > key.size() && arg[key.size()] == '=') {
                return arg.substr(key.size() + 1);
            }
            if (arg == key && i + 1 < argc) {
                return std::string_view(argv[++i]);
            }
            return std::nullopt;
        };

        if (auto v = take_val("--preset")) {
            preset = std::string(*v);
        } else if (auto v = take_val("--chunks")) {
            try { req_chunks = std::clamp(std::stoi(std::string(*v)), 4, 4096); }
            catch (...) { spdlog::error("Invalid --chunks"); return 1; }
        } else if (auto v = take_val("--regions")) {
            try { mega_regions_side = std::clamp(std::stoi(std::string(*v)), 2, 16); }
            catch (...) { spdlog::error("Invalid --regions"); return 1; }
        } else if (auto v = take_val("--seed")) {
            try { seed = std::stoull(std::string(*v)); }
            catch (...) { spdlog::error("Invalid --seed"); return 1; }
        }
    }

    if (preset != "standard" && preset != "debug-grid" && preset != "book-ban" &&
        preset != "legacy-1.16" && preset != "legacy-1.12" && preset != "megaworld") {
        spdlog::error("Unknown preset '{}'. Expected: standard|debug-grid|book-ban|legacy-1.16|legacy-1.12|megaworld", preset);
        return 1;
    }

    const auto t0 = std::chrono::steady_clock::now();
    std::error_code ec;
    std::filesystem::create_directories(out_dir / "region", ec);
    if (ec) {
        spdlog::error("Failed creating output directory: {}", ec.message());
        return 1;
    }

    const PresetConfig cfg = make_preset_config(preset);
    world::BlockStateInterner b_int;
    world::BiomeInterner bm_int;

    std::map<world::RegionPos, std::map<world::RegionChunkKey, std::optional<world::RawChunkPayload>>> region_batches;
    std::size_t total_chunks = 0;

    auto push_chunk = [&](const world::ChunkData& c) -> io::Result<bool> {
        auto encoded = world::encode_chunk_nbt(c, b_int, bm_int);
        if (!encoded) return encoded.error();
        auto wire = nbt::serialize_nbt(encoded.value());
        if (!wire) return wire.error();
        const world::RegionPos rpos{world::chunk_to_region(c.pos.x), world::chunk_to_region(c.pos.z)};
        const world::RegionChunkKey key{world::chunk_local_in_region(c.pos.x), world::chunk_local_in_region(c.pos.z)};
        region_batches[rpos][key] = world::RawChunkPayload{world::kChunkCompZlib, 1700000000U, std::move(wire.value())};
        ++total_chunks;
        return true;
    };

    if (preset == "debug-grid") {
        const auto palette = build_debug_grid_palette();
        const int cols = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(palette.size()))));
        const auto barrier = b_int.intern_simple("minecraft:barrier");
        const auto plains = bm_int.intern("minecraft:plains");

        std::map<world::ChunkPos, world::ChunkData> chunks;
        auto get_or_make = [&](world::ChunkPos cp) -> world::ChunkData& {
            auto [it, inserted] = chunks.emplace(cp, world::ChunkData{});
            if (inserted) {
                auto& c = it->second;
                c.pos = cp;
                c.data_version = cfg.data_version;
                c.y_pos = 0;
                c.storage_format = cfg.storage;
                c.status = "minecraft:full";
                c.fill_local_box(0, 15, 60, 60, 0, 15, barrier);
                c.fill_biome_local_box(0, 15, 0, 95, 0, 15, plains);
            }
            return it->second;
        };

        for (std::size_t i = 0; i < palette.size(); ++i) {
            const int gx = static_cast<int>(i % static_cast<std::size_t>(cols)) * 2 + 1;
            const int gz = static_cast<int>(i / static_cast<std::size_t>(cols)) * 2 + 1;
            const world::ChunkPos cp{world::block_to_chunk(gx), world::block_to_chunk(gz)};
            auto& c = get_or_make(cp);
            c.set_block(
                world::block_local_in_section(gx),
                70,
                world::block_local_in_section(gz),
                b_int.intern(palette[i]));
        }
        for (auto& [cp, c] : chunks) {
            (void)cp;
            c.dirty = false;
            if (auto r = push_chunk(c); !r) {
                spdlog::error("Chunk encode failed: {}", r.error().message);
                return 1;
            }
        }
    } else if (preset == "megaworld") {
        const int half_r = mega_regions_side / 2;
        for (int rz = -half_r; rz < -half_r + mega_regions_side; ++rz) {
            for (int rx = -half_r; rx < -half_r + mega_regions_side; ++rx) {
                // Place a 4x4 chunk island (16 chunks) at the center of each 512x512 region
                const int base_cx = rx * 32 + 14;
                const int base_cz = rz * 32 + 14;
                for (int dz = 0; dz < 4; ++dz) {
                    for (int dx = 0; dx < 4; ++dx) {
                        auto c = build_terrain_chunk(base_cx + dx, base_cz + dz, cfg, seed, b_int, bm_int, false);
                        if (auto r = push_chunk(c); !r) {
                            spdlog::error("Megaworld chunk encode failed: {}", r.error().message);
                            return 1;
                        }
                    }
                }
            }
        }
    } else {
        const int side = (preset == "book-ban")
            ? 4
            : std::max(2, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(req_chunks)))));
        const int half = side / 2;
        for (int cz = -half; cz < -half + side; ++cz) {
            for (int cx = -half; cx < -half + side; ++cx) {
                const bool bomb = (preset == "book-ban") && ((cx == 0 && cz == 0) || (cx == 1 && cz == 0));
                auto c = build_terrain_chunk(cx, cz, cfg, seed, b_int, bm_int, bomb);
                if (auto r = push_chunk(c); !r) {
                    spdlog::error("Chunk encode failed: {}", r.error().message);
                    return 1;
                }
            }
        }
    }

    for (auto& [rpos, chunk_map] : region_batches) {
        const auto mca_path = out_dir / "region" /
            ("r." + std::to_string(rpos.x) + "." + std::to_string(rpos.z) + ".mca");
        auto wr = world::write_region_chunks_atomic(mca_path, rpos, chunk_map);
        if (!wr) {
            spdlog::error("Failed writing {}: {}", io::path_to_utf8(mca_path), wr.error().message);
            return 1;
        }
    }

    const std::string level_name = "MMEP Bench (" + preset + ")";
    if (auto lr = write_level_dat(out_dir, cfg, level_name, 8, cfg.spawn_y, 8, static_cast<std::int64_t>(seed)); !lr) {
        spdlog::error("Failed writing level.dat: {}", lr.error().message);
        return 1;
    }

    const double ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();

    nlohmann::json report = {
        {"output_dir", io::path_to_utf8(out_dir)},
        {"preset", preset},
        {"mc_version", cfg.mc_version},
        {"DataVersion", cfg.data_version},
        {"chunks_written", total_chunks},
        {"regions_written", region_batches.size()},
        {"seed", seed},
        {"elapsed_ms", ms}
    };
    std::cout << report.dump(2) << '\n';
    return 0;
}

} // namespace mmep::cli
