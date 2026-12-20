// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/obj_exporter.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/render/world_map_2d.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/edit_layers.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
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
    REQUIRE(stbi_write_png_to_func(cb, &out, 2, 2, 4, px.data(), 8) != 0);
    return out;
}

std::vector<std::uint8_t> make_cutout_png(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    // 2x2 PNG with strict binary alpha (0 and 255 only, like plain glass.png)
    std::vector<std::uint8_t> px = {
        r, g, b, 255,  0, 0, 0, 0,
        0, 0, 0, 0,    r, g, b, 255
    };
    std::vector<std::uint8_t> out;
    auto cb = [](void* ctx, void* data, int size) {
        auto* vec = static_cast<std::vector<std::uint8_t>*>(ctx);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        vec->insert(vec->end(), bytes, bytes + size);
    };
    REQUIRE(stbi_write_png_to_func(cb, &out, 2, 2, 4, px.data(), 8) != 0);
    return out;
}

struct TempStepSWorld {
    std::filesystem::path dir;

    explicit TempStepSWorld(std::string suffix) {
        dir = std::filesystem::temp_directory_path() / ("mmep_steps_" + suffix);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir / "region", ec);
    }

    ~TempStepSWorld() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

void write_chunks_to_region(
    const std::filesystem::path& world_dir,
    mmep::world::RegionPos rpos,
    const std::vector<mmep::world::ChunkData>& chunks,
    const mmep::world::BlockStateInterner& b_int,
    const mmep::world::BiomeInterner& bm_int) {
    std::map<mmep::world::RegionChunkKey, std::optional<mmep::world::RawChunkPayload>> updates;
    for (const auto& ch : chunks) {
        auto nbt_res = mmep::world::encode_chunk_nbt(ch, b_int, bm_int);
        REQUIRE(nbt_res.ok());
        auto wire_res = mmep::nbt::serialize_nbt(nbt_res.value());
        REQUIRE(wire_res.ok());
        const int lx = mmep::world::chunk_local_in_region(ch.pos.x);
        const int lz = mmep::world::chunk_local_in_region(ch.pos.z);
        updates[{lx, lz}] = mmep::world::RawChunkPayload{
            mmep::world::kChunkCompZlib, 1000, std::move(wire_res.value())};
    }
    const auto rpath = world_dir / "region" /
        ("r." + std::to_string(rpos.x) + "." + std::to_string(rpos.z) + ".mca");
    REQUIRE(mmep::world::write_region_chunks_atomic(rpath, rpos, updates).ok());
}

} // namespace

TEST_CASE("Cross-version blockstate aliases resolve 1.20.1 grass/chain in 26.x jar", "[assets][step_s]") {
    using namespace mmep::assets;
    using namespace mmep::world;

    auto pack_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/models/block/cross_tpl.json", to_bytes(R"({
            "elements": [{
                "from": [0.8, 0, 8], "to": [15.2, 16, 8],
                "faces": {
                    "north": { "uv": [0, 0, 16, 16], "texture": "#cross" },
                    "south": { "uv": [0, 0, 16, 16], "texture": "#cross" }
                }
            }]
        })")},
        {"assets/minecraft/models/block/short_grass.json", to_bytes(R"({
            "parent": "minecraft:block/cross_tpl",
            "textures": { "cross": "minecraft:block/short_grass" }
        })")},
        {"assets/minecraft/models/block/iron_chain.json", to_bytes(R"({
            "parent": "minecraft:block/cross_tpl",
            "textures": { "cross": "minecraft:block/iron_chain" }
        })")},
        {"assets/minecraft/blockstates/short_grass.json", to_bytes(R"({
            "variants": { "": { "model": "minecraft:block/short_grass" } }
        })")},
        {"assets/minecraft/blockstates/iron_chain.json", to_bytes(R"({
            "variants": { "": { "model": "minecraft:block/iron_chain" } }
        })")},
    });
    REQUIRE(pack_zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source(
                {"modern_jar", "ModernJar", SourceLayer::VanillaBase, {}, true, 0}, pack_zip.value())
                .ok());

    ModelResolver resolver(vfs);

    const auto rg = resolver.resolve("minecraft:grass", {});
    REQUIRE_FALSE(rg.is_missing_fallback);
    REQUIRE(!rg.parts.empty());
    REQUIRE(rg.parts[0].model->elements.size() == 1);

    const auto rc = resolver.resolve("minecraft:chain", {});
    REQUIRE_FALSE(rc.is_missing_fallback);
    REQUIRE(!rc.parts.empty());
}

TEST_CASE("Step S mesher: snow[layers=8] X-ray fix, glass_pane culling/cutout, uvlock, dedup, sloped fluids, matte MTL", "[mesher][export][step_s]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;

    auto pack_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/snow.png", make_solid_png(245, 248, 255, 255)},
        {"assets/minecraft/textures/block/spruce_planks.png", make_solid_png(118, 86, 52, 255)},
        {"assets/minecraft/textures/block/glass.png", make_cutout_png(210, 235, 245)},
        {"assets/minecraft/textures/block/glass_pane_top.png", make_cutout_png(200, 225, 235)},
        {"assets/minecraft/textures/block/light_blue_stained_glass.png", make_solid_png(110, 175, 240, 128)},
        {"assets/minecraft/textures/block/spruce_leaves.png", make_cutout_png(70, 110, 72)},
        {"assets/minecraft/textures/block/poppy.png", make_cutout_png(220, 40, 40)},
        {"assets/minecraft/textures/block/water_still.png", make_solid_png(48, 118, 230, 160)},
        {"assets/minecraft/textures/block/water_flow.png", make_solid_png(60, 130, 240, 160)},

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
        {"assets/minecraft/models/block/snow_block.json", to_bytes(R"({
            "parent": "minecraft:block/cube_all",
            "textures": { "all": "minecraft:block/snow" }
        })")},
        {"assets/minecraft/models/block/snow_height2.json", to_bytes(R"({
            "elements": [{
                "from": [0, 0, 0], "to": [16, 2, 16],
                "faces": {
                    "down":  { "texture": "minecraft:block/snow", "cullface": "down" },
                    "up":    { "texture": "minecraft:block/snow" },
                    "north": { "texture": "minecraft:block/snow", "cullface": "north" },
                    "south": { "texture": "minecraft:block/snow", "cullface": "south" },
                    "west":  { "texture": "minecraft:block/snow", "cullface": "west" },
                    "east":  { "texture": "minecraft:block/snow", "cullface": "east" }
                }
            }]
        })")},
        {"assets/minecraft/blockstates/snow.json", to_bytes(R"({
            "variants": {
                "layers=1": { "model": "minecraft:block/snow_height2" },
                "layers=8": { "model": "minecraft:block/snow_block" }
            }
        })")},
        // Plain glass_pane with MC 26.x force_translucent:true on 0/255 alpha texture
        {"assets/minecraft/models/block/pane_post.json", to_bytes(R"({
            "elements": [{
                "from": [7, 0, 7], "to": [9, 16, 9],
                "faces": {
                    "down":  { "texture": "minecraft:block/glass_pane_top", "force_translucent": true },
                    "up":    { "texture": "minecraft:block/glass_pane_top", "force_translucent": true },
                    "north": { "texture": "minecraft:block/glass", "force_translucent": true },
                    "south": { "texture": "minecraft:block/glass", "force_translucent": true },
                    "west":  { "texture": "minecraft:block/glass", "force_translucent": true },
                    "east":  { "texture": "minecraft:block/glass", "force_translucent": true }
                }
            }]
        })")},
        {"assets/minecraft/models/block/pane_side.json", to_bytes(R"({
            "elements": [{
                "from": [7, 0, 0], "to": [9, 16, 7],
                "faces": {
                    "down":  { "texture": "minecraft:block/glass_pane_top", "force_translucent": true },
                    "up":    { "texture": "minecraft:block/glass_pane_top", "force_translucent": true },
                    "north": { "texture": "minecraft:block/glass_pane_top", "cullface": "north", "force_translucent": true },
                    "west":  { "texture": "minecraft:block/glass", "force_translucent": true },
                    "east":  { "texture": "minecraft:block/glass", "force_translucent": true }
                }
            }]
        })")},
        {"assets/minecraft/blockstates/glass_pane.json", to_bytes(R"({
            "multipart": [
                { "apply": { "model": "minecraft:block/pane_post" } },
                { "when": { "north": "true" }, "apply": { "model": "minecraft:block/pane_side" } },
                { "when": { "south": "true" }, "apply": { "model": "minecraft:block/pane_side", "y": 180 } }
            ]
        })")},
        // Cross plant (double-sided zero-thickness planes)
        {"assets/minecraft/models/block/poppy.json", to_bytes(R"({
            "elements": [
                {
                    "from": [0.8, 0, 8], "to": [15.2, 16, 8],
                    "rotation": { "origin": [8, 8, 8], "axis": "y", "angle": 45 },
                    "faces": {
                        "north": { "uv": [0, 0, 16, 16], "texture": "minecraft:block/poppy" },
                        "south": { "uv": [0, 0, 16, 16], "texture": "minecraft:block/poppy" }
                    }
                },
                {
                    "from": [8, 0, 0.8], "to": [8, 16, 15.2],
                    "rotation": { "origin": [8, 8, 8], "axis": "y", "angle": 45 },
                    "faces": {
                        "west": { "uv": [0, 0, 16, 16], "texture": "minecraft:block/poppy" },
                        "east": { "uv": [0, 0, 16, 16], "texture": "minecraft:block/poppy" }
                    }
                }
            ]
        })")},
        {"assets/minecraft/blockstates/poppy.json", to_bytes(R"({
            "variants": { "": { "model": "minecraft:block/poppy" } }
        })")},
        // Leaves (for dedup test)
        {"assets/minecraft/models/block/spruce_leaves.json", to_bytes(R"({
            "parent": "minecraft:block/cube_all",
            "textures": { "all": "minecraft:block/spruce_leaves" }
        })")},
        {"assets/minecraft/blockstates/spruce_leaves.json", to_bytes(R"({
            "variants": { "": { "model": "minecraft:block/spruce_leaves" } }
        })")},
        // Asymmetric slab model for uvlock x=180 verification (uv=[0,0,16,8] on upper half)
        {"assets/minecraft/models/block/test_slab.json", to_bytes(R"({
            "elements": [{
                "from": [0, 0, 0], "to": [16, 8, 16],
                "faces": {
                    "south": { "uv": [0, 8, 16, 16], "texture": "minecraft:block/spruce_planks" }
                }
            }]
        })")},
        {"assets/minecraft/blockstates/spruce_slab.json", to_bytes(R"({
            "variants": {
                "type=bottom": { "model": "minecraft:block/test_slab" },
                "type=top":    { "model": "minecraft:block/test_slab", "x": 180, "uvlock": true }
            }
        })")},
    });
    REQUIRE(pack_zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source(
                {"test_pack", "TestPack", SourceLayer::VanillaBase, {}, true, 0}, pack_zip.value())
                .ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    TempStepSWorld tmp("mesher_all");
    BlockStateInterner b_int;
    BiomeInterner bm_int;
    const BiomeId plains = bm_int.intern("minecraft:plains");

    ChunkData ch;
    ch.pos = {0, 0};
    ch.data_version = 4800;

    // 1. snow[layers=8] at (0, 64, 0) next to snow[layers=1] at (1, 64, 0)
    BlockState snow8{};
    snow8.id = "minecraft:snow";
    snow8.properties["layers"] = "8";
    BlockState snow1{};
    snow1.id = "minecraft:snow";
    snow1.properties["layers"] = "1";
    ch.set_block(0, 64, 0, b_int.intern(snow8));
    ch.set_block(1, 64, 0, b_int.intern(snow1));

    // 2. Stacked + horizontally connected glass_pane at (4,64,0), (4,65,0), (4,64,1)
    BlockState pane_s{};
    pane_s.id = "minecraft:glass_pane";
    pane_s.properties["south"] = "true";
    BlockState pane_n{};
    pane_n.id = "minecraft:glass_pane";
    pane_n.properties["north"] = "true";
    ch.set_block(4, 64, 0, b_int.intern(pane_s));
    ch.set_block(4, 65, 0, b_int.intern(pane_s));
    ch.set_block(4, 64, 1, b_int.intern(pane_n));

    // 3. Cross plant (poppy) at (8, 64, 0) and 2 adjacent spruce_leaves at (10,64,0)-(11,64,0)
    ch.set_block(8, 64, 0, b_int.intern_simple("minecraft:poppy"));
    const RuntimeStateId leaves_id = b_int.intern_simple("minecraft:spruce_leaves");
    ch.set_block(10, 64, 0, leaves_id);
    ch.set_block(11, 64, 0, leaves_id);

    // 4. Upside-down uvlock slab at (0, 64, 6)
    BlockState slab_top{};
    slab_top.id = "minecraft:spruce_slab";
    slab_top.properties["type"] = "top";
    ch.set_block(0, 64, 6, b_int.intern(slab_top));

    // 5. Flowing water slope: level=0 at (4,64,6), level=1 at (5,64,6), level=2 at (6,64,6)
    for (int lvl = 0; lvl <= 2; ++lvl) {
        BlockState w{};
        w.id = "minecraft:water";
        w.properties["level"] = std::to_string(lvl);
        ch.set_block(4 + lvl, 64, 6, b_int.intern(w));
    }

    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            ch.set_biome(x, 64, z, plains);
        }
    }

    write_chunks_to_region(tmp.dir, {0, 0}, {ch}, b_int, bm_int);

    WorldSessionOptions ws_opts{};
    ws_opts.read_only = true;
    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", ws_opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    SECTION("snow[layers=8] retains +X face next to snow[layers=1] (no X-ray hole)") {
        MeshOptions opts{};
        auto m = mesh_world_box(ws, models, textures, biomes, {0, 64, 0}, {1, 64, 0}, opts);
        REQUIRE(m.ok());
        const auto orig = m.value().origin;
        bool found_east_face_of_snow8 = false;
        for (const auto& b : m.value().batches) {
            for (const auto& v : b.vertices) {
                const float wx = v.pos[0] + static_cast<float>(orig.x);
                const float wy = v.pos[1] + static_cast<float>(orig.y);
                if (v.normal[0] > 0.5f && std::fabs(wx - 1.0f) < 1e-3f && wy > 64.5f) {
                    found_east_face_of_snow8 = true;
                }
            }
        }
        REQUIRE(found_east_face_of_snow8);
    }

    SECTION("glass_pane culls internal Up/Down & South/North joints and stays Cutout despite force_translucent") {
        MeshOptions opts{};
        auto m = mesh_world_box(ws, models, textures, biomes, {4, 64, 0}, {4, 65, 1}, opts);
        REQUIRE(m.ok());
        const auto orig = m.value().origin;
        bool any_translucent = false;
        bool any_internal_y65_face = false;
        for (const auto& b : m.value().batches) {
            if (b.bucket == AlphaClass::Translucent && !b.indices.empty()) {
                any_translucent = true;
            }
            for (std::size_t i = 0; i + 2 < b.indices.size(); i += 3) {
                const auto& v0 = b.vertices[b.indices[i]];
                const float wy = v0.pos[1] + static_cast<float>(orig.y);
                const float wz = v0.pos[2] + static_cast<float>(orig.z);
                if (std::fabs(v0.normal[1]) > 0.5f &&
                    std::fabs(wy - 65.0f) < 1e-3f &&
                    wz < 1.0f) {
                    any_internal_y65_face = true;
                }
            }
        }
        REQUIRE_FALSE(any_translucent);
        REQUIRE_FALSE(any_internal_y65_face);
    }

    SECTION("deduplicate_double_sided_faces halves cross plant quads and culls internal leaf face") {
        MeshOptions rt_opts{};
        rt_opts.deduplicate_double_sided_faces = false;
        MeshOptions exp_opts{};
        exp_opts.deduplicate_double_sided_faces = true;

        auto poppy_rt = mesh_world_box(ws, models, textures, biomes, {8, 64, 0}, {8, 64, 0}, rt_opts);
        auto poppy_exp = mesh_world_box(ws, models, textures, biomes, {8, 64, 0}, {8, 64, 0}, exp_opts);
        REQUIRE(poppy_rt.ok());
        REQUIRE(poppy_exp.ok());
        REQUIRE(poppy_rt.value().stats.faces_emitted == 4);
        REQUIRE(poppy_exp.value().stats.faces_emitted == 2);

        auto leaves_rt = mesh_world_box(ws, models, textures, biomes, {10, 64, 0}, {11, 64, 0}, rt_opts);
        auto leaves_exp = mesh_world_box(ws, models, textures, biomes, {10, 64, 0}, {11, 64, 0}, exp_opts);
        REQUIRE(leaves_rt.ok());
        REQUIRE(leaves_exp.ok());
        // 2 leaves blocks have 12 total faces; dedup drops 1 of the 2 overlapping internal faces -> 11
        REQUIRE(leaves_rt.value().stats.faces_emitted == 12);
        REQUIRE(leaves_exp.value().stats.faces_emitted == 11);
    }

    SECTION("uvlock on x=180 top slab keeps upright vertical UV polarity") {
        MeshOptions opts{};
        auto m = mesh_world_box(ws, models, textures, biomes, {0, 64, 6}, {0, 64, 6}, opts);
        REQUIRE(m.ok());
        const auto orig = m.value().origin;
        float top_v = -1.0f;
        float bot_v = -1.0f;
        for (const auto& b : m.value().batches) {
            for (const auto& v : b.vertices) {
                const float wy = v.pos[1] + static_cast<float>(orig.y);
                if (wy > 64.9f) top_v = v.uv[1];
                if (wy < 64.6f) bot_v = v.uv[1];
            }
        }
        REQUIRE(top_v >= 0.0f);
        REQUIRE(bot_v >= 0.0f);
        // Upright Minecraft UV has smaller V at top (+Y) and larger V at bottom (-Y)
        REQUIRE(top_v < bot_v);
    }

    SECTION("Sloped water level 0..2 descends smoothly and uses water_flow") {
        MeshOptions opts{};
        opts.include_fluids = true;
        auto m = mesh_world_box(ws, models, textures, biomes, {4, 64, 6}, {6, 64, 6}, opts);
        REQUIRE(m.ok());
        const auto orig = m.value().origin;
        bool has_flow_tex = false;
        float min_top_y = 999.0f;
        float max_top_y = -999.0f;
        for (const auto& b : m.value().batches) {
            if (b.texture_index < m.value().texture_ids.size() &&
                m.value().texture_ids[b.texture_index] == "minecraft:block/water_flow") {
                has_flow_tex = true;
            }
            for (const auto& v : b.vertices) {
                if (v.normal[1] > 0.5f) {
                    const float wy = v.pos[1] + static_cast<float>(orig.y);
                    min_top_y = std::min(min_top_y, wy);
                    max_top_y = std::max(max_top_y, wy);
                }
            }
        }
        REQUIRE(has_flow_tex);
        // Water surface must be genuinely sloped (level 0 near 64.889 down to level 2 near 64.6)
        REQUIRE(max_top_y - min_top_y > 0.15f);
    }

    SECTION("OBJ MTL export writes matte PBR roughness (no mirror specular glare on snow)") {
        MeshOptions opts{};
        opts.deduplicate_double_sided_faces = true;
        auto m = mesh_world_box(ws, models, textures, biomes, {0, 64, 0}, {1, 64, 0}, opts);
        REQUIRE(m.ok());

        const auto obj_path = tmp.dir / "matte_check.obj";
        mmep::exporter::ObjExportOptions oopt{};
        oopt.export_textures = true;
        auto exp_res = mmep::exporter::export_mesh_to_obj(m.value(), textures, obj_path, oopt);
        REQUIRE(exp_res.ok());

        const auto mtl_path = tmp.dir / "matte_check.mtl";
        std::ifstream in(mtl_path);
        REQUIRE(in.good());
        std::ostringstream ss;
        ss << in.rdbuf();
        const std::string mtl = ss.str();

        REQUIRE(mtl.find("Ns 0.0000") != std::string::npos);
        REQUIRE(mtl.find("Pr 0.9500") != std::string::npos);
        REQUIRE(mtl.find("Pm 0.0000") != std::string::npos);
        REQUIRE(mtl.find("illum 1") != std::string::npos);
    }
}

TEST_CASE("WorldMap2D adaptive blocks_per_pixel fits distant multi-island chunks without clipping", "[render][step_s]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::render;

    TempStepSWorld tmp("map2d_islands");
    BlockStateInterner b_int;
    BiomeInterner bm_int;
    const RuntimeStateId stone = b_int.intern_simple("minecraft:stone");
    const BiomeId plains = bm_int.intern("minecraft:plains");

    // Two islands 400 chunks apart (exceeds single 256-chunk 1:1 window!)
    ChunkData c0;
    c0.pos = {0, 0};
    c0.data_version = 4800;
    c0.set_block(4, 64, 4, stone);
    c0.set_biome(4, 64, 4, plains);
    write_chunks_to_region(tmp.dir, {0, 0}, {c0}, b_int, bm_int);

    ChunkData c1;
    c1.pos = {400, 0}; // region r.12.0
    c1.data_version = 4800;
    c1.set_block(4, 72, 4, stone);
    c1.set_biome(4, 72, 4, plains);
    write_chunks_to_region(tmp.dir, {12, 0}, {c1}, b_int, bm_int);

    AssetVfs vfs;
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    Map2DBuildOptions opts{};
    opts.max_chunks_per_axis = 256;
    opts.max_texture_dim = 4096;
    opts.fit_all_chunks_adaptive = true;

    auto res = build_world_map_2d_from_regions(
        tmp.dir / "region", {ChunkPos{0, 0}, ChunkPos{400, 0}}, models, textures, biomes, opts);
    REQUIRE(res.ok());
    const auto& img = res.value();
    REQUIRE(img.blocks_per_pixel >= 2);
    REQUIRE(img.chunks_rendered == 2);
    REQUIRE(img.width <= 4096);
    REQUIRE(img.height <= 4096);
}

TEST_CASE("EditLayerStack rename, bounds, move_layer, clear_layer, merge_down", "[world][layers][step_s]") {
    using namespace mmep::world;

    TempStepSWorld tmp("edit_layers");
    BlockStateInterner b_int;
    BiomeInterner bm_int;
    ChunkData ch;
    ch.pos = {0, 0};
    ch.data_version = 4800;
    ch.set_block(2, 64, 2, b_int.intern_simple("minecraft:stone"));
    write_chunks_to_region(tmp.dir, {0, 0}, {ch}, b_int, bm_int);

    WorldSessionOptions opts{};
    opts.read_only = false;
    opts.safe_copy_mode = false;
    auto ws_res = WorldSession::open(tmp.dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const RuntimeStateId stone = ws.block_interner().intern_simple("minecraft:stone");
    const RuntimeStateId dirt = ws.block_interner().intern_simple("minecraft:dirt");
    const RuntimeStateId gold = ws.block_interner().intern_simple("minecraft:gold_block");

    EditLayerStack stack;
    const std::uint64_t l1 = stack.create_layer("BaseEdit");
    REQUIRE(stack.rename_layer(l1, "Road"));
    REQUIRE(stack.find_layer(l1)->name == "Road");

    REQUIRE(ws.set_block({2, 64, 2}, dirt).ok());
    stack.record_active_edit({2, 64, 2}, stone, dirt);

    const std::uint64_t l2 = stack.create_layer("GoldTop");
    REQUIRE(ws.set_block({2, 64, 2}, gold).ok());
    stack.record_active_edit({2, 64, 2}, dirt, gold);
    REQUIRE(ws.set_block({5, 66, 5}, gold).ok());
    stack.record_active_edit({5, 66, 5}, kAirStateId, gold);

    auto bnd = stack.layer_bounds(l2);
    REQUIRE(bnd.has_value());
    REQUIRE(bnd->first == BlockPos{2, 64, 2});
    REQUIRE(bnd->second == BlockPos{5, 66, 5});

    // Moving GoldTop BELOW Road should make Road's dirt win at (2,64,2)
    auto mv = stack.move_layer(ws, l2, -1);
    REQUIRE(mv.ok());
    REQUIRE(ws.get_block({2, 64, 2}).value() == dirt);

    // Move back up -> gold wins again
    REQUIRE(stack.move_layer(ws, l2, +1).ok());
    REQUIRE(ws.get_block({2, 64, 2}).value() == gold);

    // Merge down combines l2 into l1
    REQUIRE(stack.merge_down(l2));
    REQUIRE(stack.layers().size() == 1);
    REQUIRE(stack.find_layer(l1)->delta_count() == 2);

    // Clear layer reverts both blocks cleanly
    auto clr = stack.clear_layer(ws, l1);
    REQUIRE(clr.ok());
    REQUIRE(stack.find_layer(l1)->empty());
    REQUIRE(ws.get_block({2, 64, 2}).value() == stone);
    REQUIRE(ws.get_block({5, 66, 5}).value() == kAirStateId);
}

TEST_CASE(".mmep v2 full session round-trip and v1 backwards compatibility", "[world][metadata][step_s]") {
    using namespace mmep::world;

    // Canonical BlockState round-trip
    BlockState st{};
    st.id = "minecraft:spruce_stairs";
    st.properties["facing"] = "north";
    st.properties["half"] = "top";
    const std::string key = st.canonical_key();
    const BlockState parsed_st = BlockState::from_canonical_key(key);
    REQUIRE(parsed_st.id == st.id);
    REQUIRE(parsed_st.properties == st.properties);

    // v2 full session serialize -> parse
    MmepProjectMetadata meta{};
    meta.format_version = 2;
    meta.world_name = "TestSession";
    meta.world_path = "/tmp/test_world";
    meta.dimension_id = "minecraft:the_nether";
    meta.has_session_state = true;
    meta.session_camera.viewport_mode = 1;
    meta.session_camera.pos[0] = 123.5;
    meta.session_camera.pos[1] = 95.0;
    meta.session_camera.pos[2] = -44.25;
    meta.session_camera.yaw_deg = 42.0;
    meta.session_camera.pitch_deg = -18.5;
    meta.session_camera.camera_speed = 450.0f;
    meta.session_viewport.selection_min = {-10, 40, -20};
    meta.session_viewport.selection_max = {30, 120, 40};
    meta.session_viewport.active_scene_whole_world = true;
    meta.session_viewport.has_loaded_3d_scene = true;
    meta.session_viewport.hide_plants = true;
    meta.session_viewport.excluded_block_ids = {"minecraft:bedrock", "minecraft:barrier"};
    meta.session_assets.use_programmer_art = true;
    meta.session_assets.global_resource_packs.push_back({"/tmp/pack_a.zip", true});
    meta.session_export.export_format = 1;
    meta.session_export.glb_gutter_px = 4;
    meta.active_edit_layer_id = 7;

    MmepSavedEditLayer sl{};
    sl.id = 7;
    sl.name = "RoofFix";
    sl.visible = true;
    sl.locked = false;
    sl.has_clip_box = true;
    sl.clip_min = {0, 60, 0};
    sl.clip_max = {15, 80, 15};
    sl.state_palette = {"minecraft:air", key};
    sl.deltas.push_back({3, 70, 4, 0, 1});
    meta.edit_layers.push_back(sl);

    auto json_res = serialize_mmep_metadata(meta);
    REQUIRE(json_res.ok());
    auto back_res = parse_mmep_metadata(json_res.value());
    REQUIRE(back_res.ok());
    const auto& back = back_res.value();

    REQUIRE(back.format_version == 2);
    REQUIRE(back.has_session_state);
    REQUIRE(back.session_camera.pos[0] == Catch::Approx(123.5));
    REQUIRE(back.session_camera.camera_speed == Catch::Approx(450.0f));
    REQUIRE(back.session_viewport.selection_max == BlockPos{30, 120, 40});
    REQUIRE(back.session_viewport.active_scene_whole_world);
    REQUIRE(back.session_viewport.hide_plants);
    REQUIRE(back.session_viewport.excluded_block_ids.size() == 2);
    REQUIRE(back.session_assets.use_programmer_art);
    REQUIRE(back.session_assets.global_resource_packs.size() == 1);
    REQUIRE(back.active_edit_layer_id == 7);
    REQUIRE(back.edit_layers.size() == 1);
    REQUIRE(back.edit_layers[0].name == "RoofFix");
    REQUIRE(back.edit_layers[0].deltas.size() == 1);
    REQUIRE(back.edit_layers[0].deltas[0].x == 3);
    REQUIRE(back.edit_layers[0].deltas[0].layer_idx == 1);

    // v1 backwards compatibility
    const std::string v1_json = R"({
        "format": "mmep_project",
        "format_version": 1,
        "world_name": "LegacyWorld",
        "world_path": "/tmp/legacy",
        "dimension_id": "minecraft:overworld",
        "local_mods": [],
        "local_resource_packs": [],
        "history": []
    })";
    auto v1_res = parse_mmep_metadata(v1_json);
    REQUIRE(v1_res.ok());
    REQUIRE(v1_res.value().format_version == 1);
    REQUIRE_FALSE(v1_res.value().has_session_state);
    REQUIRE(v1_res.value().world_name == "LegacyWorld");
}
