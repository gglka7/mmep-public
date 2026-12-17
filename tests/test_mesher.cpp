// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_test_macros.hpp>
#include <stb_image_write.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::vector<std::uint8_t> to_bytes(std::string_view sv) {
    return std::vector<std::uint8_t>(sv.begin(), sv.end());
}

std::vector<std::uint8_t> make_solid_png(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    std::vector<std::uint8_t> px = {
        r, g, b, a,  r, g, b, a,
        r, g, b, a,  r, g, b, a
    };
    std::vector<std::uint8_t> out;
    auto cb = [](void* ctx, void* data, int size) {
        auto* vec = static_cast<std::vector<std::uint8_t>*>(ctx);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        vec->insert(vec->end(), bytes, bytes + size);
    };
    const int ok = stbi_write_png_to_func(cb, &out, 2, 2, 4, px.data(), 8);
    REQUIRE(ok != 0);
    return out;
}

struct TempMeshWorld {
    std::filesystem::path dir;

    explicit TempMeshWorld(std::string suffix) {
        dir = std::filesystem::temp_directory_path() / ("mmep_mesh_" + suffix);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir / "region", ec);
    }

    ~TempMeshWorld() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

void write_single_chunk_world(
    const std::filesystem::path& world_dir,
    const mmep::world::ChunkData& chunk,
    const mmep::world::BlockStateInterner& b_int,
    const mmep::world::BiomeInterner& bm_int) {
    auto nbt_res = mmep::world::encode_chunk_nbt(chunk, b_int, bm_int);
    REQUIRE(nbt_res.ok());
    auto wire_res = mmep::nbt::serialize_nbt(nbt_res.value());
    REQUIRE(wire_res.ok());

    std::map<mmep::world::RegionChunkKey, std::optional<mmep::world::RawChunkPayload>> updates;
    updates[{0, 0}] = mmep::world::RawChunkPayload{
        mmep::world::kChunkCompZlib, 1000, std::move(wire_res.value())};
    REQUIRE(mmep::world::write_region_chunks_atomic(
                world_dir / "region" / "r.0.0.mca", mmep::world::RegionPos{0, 0}, updates)
                .ok());
}

} // namespace

TEST_CASE("WorldMesher face-culls 2x2x2 cube, handles glass, waterlogged, and grass overlay", "[mesher]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;

    auto pack_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", make_solid_png(128, 128, 128, 255)},
        {"assets/minecraft/textures/block/glass.png", make_solid_png(200, 220, 255, 128)},
        {"assets/minecraft/textures/block/water_still.png", make_solid_png(40, 100, 220, 160)},
        {"assets/minecraft/textures/block/grass_side_overlay.png", make_solid_png(255, 255, 255, 255)},
        {"assets/minecraft/textures/colormap/grass.png", make_solid_png(90, 180, 60, 255)},

        {"assets/minecraft/models/block/cube_all.json", to_bytes(R"({
            "elements": [{
                "from": [0, 0, 0], "to": [16, 16, 16],
                "faces": {
                    "down":  { "texture": "#all", "cullface": "down" },
                    "up":    { "texture": "#all", "cullface": "up" },
                    "north": { "texture": "#all", "cullface": "north" },
                    "south": { "texture": "#all", "cullface": "south" },
                    "west":  { "texture": "#all", "cullface": "west" },
                    "east":  { "texture": "#all", "cullface": "east" }
                }
            }]
        })")},
        {"assets/minecraft/models/block/stone.json", to_bytes(R"({
            "parent": "minecraft:block/cube_all",
            "textures": { "all": "minecraft:block/stone" }
        })")},
        {"assets/minecraft/models/block/glass.json", to_bytes(R"({
            "parent": "minecraft:block/cube_all",
            "textures": { "all": "minecraft:block/glass" }
        })")},
        {"assets/minecraft/models/block/grass_block.json", to_bytes(R"({
            "elements": [
                {
                    "from": [0, 0, 0], "to": [16, 16, 16],
                    "faces": {
                        "south": { "texture": "minecraft:block/stone", "cullface": "south" }
                    }
                },
                {
                    "from": [0, 0, 0], "to": [16, 16, 16],
                    "faces": {
                        "south": { "texture": "minecraft:block/grass_side_overlay", "cullface": "south", "tintindex": 0 }
                    }
                }
            ]
        })")},
        {"assets/minecraft/models/block/slab.json", to_bytes(R"({
            "elements": [{
                "from": [0, 0, 0], "to": [16, 8, 16],
                "faces": {
                    "up": { "texture": "minecraft:block/stone" }
                }
            }]
        })")},

        {"assets/minecraft/blockstates/stone.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        {"assets/minecraft/blockstates/glass.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/glass"}}})")},
        {"assets/minecraft/blockstates/grass_block.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/grass_block"}}})")},
        {"assets/minecraft/blockstates/oak_slab.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/slab"}}})")}
    });
    REQUIRE(pack_zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"vanilla", "Vanilla", SourceLayer::VanillaBase, {}, true, 0},
                                      pack_zip.value()).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    SECTION("2x2x2 solid stone cube culls all 24 internal faces cleanly") {
        TempMeshWorld tmp("cube2x2");
        BlockStateInterner b_int;
        BiomeInterner bm_int;

        ChunkData c;
        c.pos = ChunkPos{0, 0};
        c.data_version = 4189;
        const auto stone = b_int.intern_simple("minecraft:stone");
        for (int y = 0; y < 2; ++y) {
            for (int z = 0; z < 2; ++z) {
                for (int x = 0; x < 2; ++x) {
                    c.set_block(x, y, z, stone);
                }
            }
        }
        write_single_chunk_world(tmp.dir, c, b_int, bm_int);

        WorldSessionOptions ro;
        ro.read_only = true;
        auto ws = WorldSession::open(tmp.dir, "minecraft:overworld", ro);
        REQUIRE(ws.ok());

        auto mesh_res = mesh_world_box(
            *ws.value(), models, textures, biomes, BlockPos{0, 0, 0}, BlockPos{1, 1, 1});
        REQUIRE(mesh_res.ok());

        const auto& m = mesh_res.value();
        REQUIRE(m.stats.non_air_blocks == 8);
        REQUIRE(m.stats.faces_emitted == 24);
        REQUIRE(m.stats.faces_culled == 24);
        REQUIRE(m.stats.total_triangles == 48);
        REQUIRE(m.batches.size() == 1);
        REQUIRE(m.batches[0].bucket == AlphaClass::Opaque);
    }

    SECTION("Adjacent translucent glass culls internal face; waterlogged slab emits slab + water; grass overlay offsets") {
        TempMeshWorld tmp("specials");
        BlockStateInterner b_int;
        BiomeInterner bm_int;

        ChunkData c;
        c.pos = ChunkPos{0, 0};
        c.data_version = 4189;
        const auto glass = b_int.intern_simple("minecraft:glass");
        const auto grass = b_int.intern_simple("minecraft:grass_block");

        BlockState wl_slab;
        wl_slab.id = "minecraft:oak_slab";
        wl_slab.properties = {{"waterlogged", "true"}};
        const auto slab_id = b_int.intern(wl_slab);

        // Two adjacent glass blocks at (0,0,0) and (1,0,0) -> 10 outer faces, 2 internal faces culled
        c.set_block(0, 0, 0, glass);
        c.set_block(1, 0, 0, glass);
        // Waterlogged slab at (4,0,0) -> 1 slab face + 6 water faces
        c.set_block(4, 0, 0, slab_id);
        // Grass block at (8,0,0) -> base south face at z=1.0 + overlay south face at z=1.001 tinted green
        c.set_block(8, 0, 0, grass);

        write_single_chunk_world(tmp.dir, c, b_int, bm_int);

        WorldSessionOptions ro;
        ro.read_only = true;
        auto ws = WorldSession::open(tmp.dir, "minecraft:overworld", ro);
        REQUIRE(ws.ok());

        auto mesh_res = mesh_world_box(
            *ws.value(), models, textures, biomes, BlockPos{0, 0, 0}, BlockPos{8, 0, 0});
        REQUIRE(mesh_res.ok());

        const auto& m = mesh_res.value();
        REQUIRE(m.stats.faces_culled == 2); // Shared face between the two glass blocks
        bool found_water_batch = false;
        bool found_tinted_overlay = false;

        for (const auto& batch : m.batches) {
            const auto& tid = m.texture_ids[batch.texture_index];
            if (tid == "minecraft:block/water_still" && batch.bucket == AlphaClass::Translucent) {
                found_water_batch = true;
                REQUIRE(batch.vertices.size() == 24); // 6 faces * 4 vertices
            }
            if (tid == "minecraft:block/grass_side_overlay") {
                found_tinted_overlay = true;
                REQUIRE(batch.vertices.size() == 4);
                // Must have biome green tint applied and anti-Z-fighting offset (+0.001 along +Z)
                REQUIRE(batch.vertices[0].color[0] == 90);
                REQUIRE(batch.vertices[0].color[1] == 180);
                REQUIRE(batch.vertices[0].color[2] == 60);
                REQUIRE(std::fabs(batch.vertices[0].pos[2] - 1.001f) < 1e-4f);
            }
        }
        REQUIRE(found_water_batch);
        REQUIRE(found_tinted_overlay);
    }
}

TEST_CASE("WorldMesher Cave Culling strips isolated sealed underground caves", "[mesher][caves]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;

    auto pack_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", make_solid_png(128, 128, 128, 255)},
        {"assets/minecraft/models/block/stone.json", to_bytes(R"({
            "elements": [{
                "from": [0, 0, 0], "to": [16, 16, 16],
                "faces": {
                    "down":  { "texture": "minecraft:block/stone", "cullface": "down" },
                    "up":    { "texture": "minecraft:block/stone", "cullface": "up" },
                    "north": { "texture": "minecraft:block/stone", "cullface": "north" },
                    "south": { "texture": "minecraft:block/stone", "cullface": "south" },
                    "west":  { "texture": "minecraft:block/stone", "cullface": "west" },
                    "east":  { "texture": "minecraft:block/stone", "cullface": "east" }
                }
            }]
        })")},
        {"assets/minecraft/blockstates/stone.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")}
    });
    REQUIRE(pack_zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"vanilla", "Vanilla", SourceLayer::VanillaBase, {}, true, 0},
                                      pack_zip.value()).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    // 5x5x5 solid stone block with a sealed 1x1x1 hollow cave at center (2,2,2) and open air layer at y=5
    TempMeshWorld tmp("cave_cull");
    BlockStateInterner b_int;
    BiomeInterner bm_int;
    ChunkData c;
    c.pos = ChunkPos{0, 0};
    c.data_version = 4189;
    const auto stone = b_int.intern_simple("minecraft:stone");
    for (int y = 0; y < 5; ++y) {
        for (int z = 0; z < 5; ++z) {
            for (int x = 0; x < 5; ++x) {
                if (x == 2 && y == 2 && z == 2) continue; // Sealed hollow pocket
                c.set_block(x, y, z, stone);
            }
        }
    }
    write_single_chunk_world(tmp.dir, c, b_int, bm_int);

    WorldSessionOptions ro;
    ro.read_only = true;
    auto ws = WorldSession::open(tmp.dir, "minecraft:overworld", ro);
    REQUIRE(ws.ok());

    MeshOptions no_cave_cull;
    no_cave_cull.cull_caves = false;
    auto m_all = mesh_world_box(*ws.value(), models, textures, biomes, BlockPos{0, 0, 0}, BlockPos{4, 5, 4}, no_cave_cull);
    REQUIRE(m_all.ok());

    MeshOptions with_cave_cull;
    with_cave_cull.cull_caves = true;
    auto m_culled = mesh_world_box(*ws.value(), models, textures, biomes, BlockPos{0, 0, 0}, BlockPos{4, 5, 4}, with_cave_cull);
    REQUIRE(m_culled.ok());

    // Without cave culling, the 6 inner faces of the sealed pocket are emitted; with cave culling they disappear!
    REQUIRE(m_culled.value().stats.faces_emitted < m_all.value().stats.faces_emitted);
}

TEST_CASE("WorldMesher culls missing-model solid cubes and supports block visibility filters", "[mesher][fallback][filter]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;

    // Empty AssetVfs (no client.jar loaded)
    AssetVfs empty_vfs;
    ModelResolver models(empty_vfs);
    TextureRegistry textures(empty_vfs);
    BiomeColorRegistry biomes(empty_vfs);

    TempMeshWorld tmp("fallback_cull");
    BlockStateInterner b_int;
    BiomeInterner bm_int;
    ChunkData c;
    c.pos = ChunkPos{0, 0};
    c.data_version = 4189;
    const auto stone = b_int.intern_simple("minecraft:stone");
    const auto flower = b_int.intern_simple("minecraft:poppy");
    for (int y = 0; y < 2; ++y) {
        for (int z = 0; z < 2; ++z) {
            for (int x = 0; x < 2; ++x) {
                c.set_block(x, y, z, stone);
            }
        }
    }
    c.set_block(0, 2, 0, flower);
    write_single_chunk_world(tmp.dir, c, b_int, bm_int);

    WorldSessionOptions ro;
    ro.read_only = true;
    auto ws = WorldSession::open(tmp.dir, "minecraft:overworld", ro);
    REQUIRE(ws.ok());

    MeshOptions opts;
    opts.face_culling = true;
    opts.colorize_missing_blocks = true;
    auto m_res = mesh_world_box(*ws.value(), models, textures, biomes, BlockPos{0, 0, 0}, BlockPos{1, 2, 1}, opts);
    REQUIRE(m_res.ok());

    // 2x2x2 solid stone cube MUST cull all 24 internal faces even without client.jar!
    REQUIRE(m_res.value().stats.faces_culled >= 24);
    REQUIRE(m_res.value().texture_ids.size() == 1);
    REQUIRE(m_res.value().texture_ids[0] == "mmep:solid_fallback");

    // Block filter: hiding stone leaves only the poppy
    opts.hide_stone_and_deepslate = true;
    auto m_filtered = mesh_world_box(*ws.value(), models, textures, biomes, BlockPos{0, 0, 0}, BlockPos{1, 2, 1}, opts);
    REQUIRE(m_filtered.ok());
    REQUIRE(m_filtered.value().stats.non_air_blocks == 1);
}

TEST_CASE("WorldMesher surface_only mode skips deep underground caves while preserving top terrain", "[mesher][surface]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;

    AssetVfs empty_vfs;
    ModelResolver models(empty_vfs);
    TextureRegistry textures(empty_vfs);
    BiomeColorRegistry biomes(empty_vfs);

    TempMeshWorld tmp("surface_only");
    BlockStateInterner b_int;
    BiomeInterner bm_int;
    ChunkData c;
    c.pos = ChunkPos{0, 0};
    c.data_version = 4189;
    const auto stone = b_int.intern_simple("minecraft:stone");
    const auto grass = b_int.intern_simple("minecraft:grass_block");

    // Solid ground at Y=0..63 with a large underground cavern at Y=10..20 and grass surface at Y=64
    for (int y = 0; y <= 63; ++y) {
        for (int z = 0; z < 8; ++z) {
            for (int x = 0; x < 8; ++x) {
                if (y >= 10 && y <= 20 && x >= 1 && x <= 6 && z >= 1 && z <= 6) {
                    continue; // deep underground cave
                }
                c.set_block(x, y, z, stone);
            }
        }
    }
    for (int z = 0; z < 8; ++z) {
        for (int x = 0; x < 8; ++x) {
            c.set_block(x, 64, z, grass);
        }
    }
    write_single_chunk_world(tmp.dir, c, b_int, bm_int);

    WorldSessionOptions ro;
    ro.read_only = true;
    auto ws = WorldSession::open(tmp.dir, "minecraft:overworld", ro);
    REQUIRE(ws.ok());

    MeshOptions full_opts;
    full_opts.surface_only = false;
    auto m_full = mesh_world_box(*ws.value(), models, textures, biomes, BlockPos{0, 0, 0}, BlockPos{7, 64, 7}, full_opts);
    REQUIRE(m_full.ok());

    MeshOptions surf_opts;
    surf_opts.surface_only = true;
    surf_opts.surface_margin_below = 4;
    auto m_surf = mesh_world_box(*ws.value(), models, textures, biomes, BlockPos{0, 0, 0}, BlockPos{7, 64, 7}, surf_opts);
    REQUIRE(m_surf.ok());

    // Surface mode visits drastically fewer blocks and strips deep underground cave faces!
    REQUIRE(m_surf.value().stats.blocks_visited < m_full.value().stats.blocks_visited / 5);
    REQUIRE(m_surf.value().stats.faces_emitted > 64); // All 64 top grass faces + sides preserved
    REQUIRE(m_surf.value().stats.faces_emitted < m_full.value().stats.faces_emitted);
}

TEST_CASE("WorldMesher Nether surface_only skips bedrock ceiling and meshes interior floor and walls", "[mesher][nether]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;

    AssetVfs empty_vfs;
    ModelResolver models(empty_vfs);
    TextureRegistry textures(empty_vfs);
    BiomeColorRegistry biomes(empty_vfs);

    TempMeshWorld tmp("nether_surface");
    BlockStateInterner b_int;
    BiomeInterner bm_int;
    ChunkData c;
    c.pos = ChunkPos{0, 0};
    c.data_version = 4189;
    const auto bedrock = b_int.intern_simple("minecraft:bedrock");
    const auto netherrack = b_int.intern_simple("minecraft:netherrack");
    const auto quartz = b_int.intern_simple("minecraft:nether_quartz_ore");

    // Solid Nether ceiling Y=120..127, open cavern Y=41..119, floor Y=32..40, and solid wall at x=0 Y=32..127
    for (int z = 0; z < 8; ++z) {
        for (int x = 0; x < 8; ++x) {
            for (int y = 120; y <= 127; ++y) {
                c.set_block(x, y, z, (y == 127) ? bedrock : netherrack);
            }
            for (int y = 32; y <= 40; ++y) {
                c.set_block(x, y, z, (y == 40) ? quartz : netherrack);
            }
            if (x == 0) {
                for (int y = 41; y <= 119; ++y) {
                    c.set_block(x, y, z, netherrack);
                }
            }
        }
    }
    write_single_chunk_world(tmp.dir, c, b_int, bm_int);

    WorldSessionOptions ro;
    ro.read_only = true;
    auto ws = WorldSession::open(tmp.dir, "minecraft:overworld", ro);
    REQUIRE(ws.ok());

    // Without Nether ceiling skip, surface_only gets stuck on Y=127 ceiling and misses the Y=40 cavern floor
    MeshOptions vanilla_surf;
    vanilla_surf.surface_only = true;
    vanilla_surf.surface_skip_nether_ceiling = false;
    vanilla_surf.surface_margin_below = 6;
    auto m_ceiling = mesh_world_box(*ws.value(), models, textures, biomes, BlockPos{0, 32, 0}, BlockPos{7, 127, 7}, vanilla_surf);
    REQUIRE(m_ceiling.ok());

    // With Nether ceiling skip, mesher drops past ceiling down to floor Y=40 and keeps adjacent cavern wall
    MeshOptions nether_surf;
    nether_surf.surface_only = true;
    nether_surf.surface_skip_nether_ceiling = true;
    nether_surf.surface_margin_below = 6;
    auto m_nether = mesh_world_box(*ws.value(), models, textures, biomes, BlockPos{0, 32, 0}, BlockPos{7, 127, 7}, nether_surf);
    REQUIRE(m_nether.ok());

    float min_y_ceiling = 9999.0f;
    for (const auto& b : m_ceiling.value().batches) {
        for (const auto& v : b.vertices) {
            const float wy = static_cast<float>(m_ceiling.value().origin.y) + v.pos[1];
            if (wy < min_y_ceiling) min_y_ceiling = wy;
        }
    }
    float min_y_nether = 9999.0f;
    float max_y_nether = -9999.0f;
    for (const auto& b : m_nether.value().batches) {
        for (const auto& v : b.vertices) {
            const float wy = static_cast<float>(m_nether.value().origin.y) + v.pos[1];
            if (wy < min_y_nether) min_y_nether = wy;
            if (wy > max_y_nether) max_y_nether = wy;
        }
    }
    // Ceiling-stuck mode never reaches Y=40 floor; Nether mode exposes floor around Y=34..41 AND cavern wall up to ~122!
    REQUIRE(min_y_ceiling > 110.0f);
    REQUIRE(min_y_nether <= 41.0f);
    REQUIRE(max_y_nether >= 100.0f);
    REQUIRE(m_nether.value().stats.faces_emitted > m_ceiling.value().stats.faces_emitted);
}

TEST_CASE("WorldMesher fixes bare texture key (heavy_core), redstone tint, untinted stonecutter/cherry_leaves, waterlogged inset, and builtin chest", "[mesher][visual]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;

    auto pack_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/heavy_core.png", make_solid_png(90, 95, 105, 255)},
        {"assets/minecraft/textures/block/redstone_dust_dot.png", make_solid_png(255, 255, 255, 255)},
        {"assets/minecraft/textures/block/stonecutter_saw.png", make_solid_png(210, 210, 210, 255)},
        {"assets/minecraft/textures/block/cherry_leaves.png", make_solid_png(240, 175, 200, 255)},
        {"assets/minecraft/textures/block/copper_grate.png", make_solid_png(190, 110, 80, 255)},
        {"assets/minecraft/textures/block/water_still.png", make_solid_png(180, 200, 255, 160)},
        {"assets/minecraft/textures/block/oak_planks.png", make_solid_png(160, 130, 80, 255)},

        // 1. heavy_core uses bare "texture": "all" without leading '#' (real vanilla Mojang quirk)
        {"assets/minecraft/blockstates/heavy_core.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/heavy_core"}}})")},
        {"assets/minecraft/models/block/heavy_core.json", to_bytes(R"({
            "textures": {"all": "block/heavy_core"},
            "elements": [{"from":[4,0,4],"to":[12,8,12],"faces":{"up":{"texture":"all"}}}]
        })")},

        // 2. redstone_wire has tintindex 0 -> MUST tint red by power, NEVER grass green!
        {"assets/minecraft/blockstates/redstone_wire.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/redstone_dust_dot"}}})")},
        {"assets/minecraft/models/block/redstone_dust_dot.json", to_bytes(R"({
            "textures": {"line": "block/redstone_dust_dot"},
            "elements": [{"from":[0,0.25,0],"to":[16,0.25,16],"faces":{"up":{"texture":"#line","tintindex":0}}}]
        })")},

        // 3. stonecutter & cherry_leaves carry tintindex 0 in vanilla JSON -> MUST remain untinted white!
        {"assets/minecraft/blockstates/stonecutter.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/stonecutter"}}})")},
        {"assets/minecraft/models/block/stonecutter.json", to_bytes(R"({
            "textures": {"saw": "block/stonecutter_saw"},
            "elements": [{"from":[1,9,8],"to":[15,16,8],"faces":{"north":{"texture":"#saw","tintindex":0}}}]
        })")},
        {"assets/minecraft/blockstates/cherry_leaves.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/cherry_leaves"}}})")},
        {"assets/minecraft/models/block/cherry_leaves.json", to_bytes(R"({
            "textures": {"all": "block/cherry_leaves"},
            "elements": [{"from":[0,0,0],"to":[16,16,16],"faces":{"up":{"texture":"#all","tintindex":0}}}]
        })")},

        // 4. copper_grate for waterlogged inset check
        {"assets/minecraft/blockstates/copper_grate.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/copper_grate"}}})")},
        {"assets/minecraft/models/block/copper_grate.json", to_bytes(R"({
            "textures": {"all": "block/copper_grate"},
            "elements": [{"from":[0,0,0],"to":[16,16,16],"faces":{"north":{"texture":"#all"}}}]
        })")},

        // 5. chest builtin model with empty elements & only particle texture
        {"assets/minecraft/blockstates/chest.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/chest"}}})")},
        {"assets/minecraft/models/block/chest.json", to_bytes(R"({"textures":{"particle":"minecraft:block/oak_planks"}})")},
    });
    REQUIRE(pack_zip.ok());

    TempMeshWorld tmp("visual_fixes");
    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"vanilla", "Vanilla", SourceLayer::VanillaBase, {}, true, 0},
                                      pack_zip.value()).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    BlockStateInterner b_int;
    BiomeInterner bm_int;
    ChunkData c;
    c.pos = ChunkPos{0, 0};
    c.data_version = 4903;
    c.set_block(0, 64, 0, b_int.intern_simple("minecraft:heavy_core"));
    c.set_block(2, 64, 0, b_int.intern(BlockState{"minecraft:redstone_wire", {{"power", "15"}}, {}, false}));
    c.set_block(4, 64, 0, b_int.intern_simple("minecraft:stonecutter"));
    c.set_block(6, 64, 0, b_int.intern_simple("minecraft:cherry_leaves"));
    c.set_block(8, 64, 0, b_int.intern(BlockState{"minecraft:copper_grate", {{"waterlogged", "true"}}, {}, false}));
    c.set_block(10, 64, 0, b_int.intern_simple("minecraft:chest"));
    write_single_chunk_world(tmp.dir, c, b_int, bm_int);

    WorldSessionOptions ro;
    ro.read_only = true;
    auto ws = WorldSession::open(tmp.dir, "minecraft:overworld", ro);
    REQUIRE(ws.ok());

    MeshOptions mopts;
    mopts.center_xz_origin = false;
    auto mesh_res = mesh_world_box(*ws.value(), models, textures, biomes, BlockPos{0, 64, 0}, BlockPos{11, 64, 1}, mopts);
    REQUIRE(mesh_res.ok());
    const auto& mr = mesh_res.value();

    auto find_batch_by_tex = [&](std::string_view tex_id) -> const MeshBatch* {
        for (const auto& b : mr.batches) {
            if (b.texture_index < mr.texture_ids.size() && mr.texture_ids[b.texture_index] == tex_id) {
                return &b;
            }
        }
        return nullptr;
    };

    // 1. heavy_core resolved to minecraft:block/heavy_core (NOT missing / NOT minecraft:all)
    REQUIRE(find_batch_by_tex("minecraft:block/heavy_core") != nullptr);
    REQUIRE(find_batch_by_tex("minecraft:all") == nullptr);

    // 2. redstone_wire[power=15] is bright RED, not green!
    const auto* rs = find_batch_by_tex("minecraft:block/redstone_dust_dot");
    REQUIRE(rs != nullptr);
    REQUIRE_FALSE(rs->vertices.empty());
    REQUIRE(rs->vertices[0].color[0] >= 240);
    REQUIRE(rs->vertices[0].color[1] <= 60);
    REQUIRE(rs->vertices[0].color[2] == 0);

    // 3. stonecutter saw & cherry_leaves stay untinted WHITE (255, 255, 255)
    const auto* sc = find_batch_by_tex("minecraft:block/stonecutter_saw");
    REQUIRE(sc != nullptr);
    REQUIRE(sc->vertices[0].color == std::array<std::uint8_t, 4>{255, 255, 255, 255});
    const auto* cl = find_batch_by_tex("minecraft:block/cherry_leaves");
    REQUIRE(cl != nullptr);
    REQUIRE(cl->vertices[0].color == std::array<std::uint8_t, 4>{255, 255, 255, 255});

    // 4. waterlogged copper_grate water vertices have micro-inset to eliminate Z-fighting
    const auto* wt = find_batch_by_tex("minecraft:block/water_still");
    REQUIRE(wt != nullptr);
    float min_wx = 999.0f;
    float max_wx = -999.0f;
    for (const auto& v : wt->vertices) {
        min_wx = std::min(min_wx, v.pos[0]);
        max_wx = std::max(max_wx, v.pos[0]);
    }
    REQUIRE(min_wx > 8.001f);
    REQUIRE(max_wx < 8.999f);

    // 5. builtin chest emitted synthetic geometry using particle texture (oak_planks)
    const auto* ch = find_batch_by_tex("minecraft:block/oak_planks");
    REQUIRE(ch != nullptr);
    REQUIRE(ch->indices.size() >= 36); // At least 1 full 6-face cuboid!
}
