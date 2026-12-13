// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/export/obj_exporter.hpp"
#include "mmep/export/png_encode.hpp"
#include "mmep/export/schem_exporter.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::vector<std::uint8_t> to_bytes(std::string_view sv) {
    return std::vector<std::uint8_t>(sv.begin(), sv.end());
}

std::uint32_t read_le32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
}

struct TempExportGuard {
    std::filesystem::path dir;

    explicit TempExportGuard(std::string suffix) {
        dir = std::filesystem::temp_directory_path() / ("mmep_exp_" + suffix);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir / "world" / "region", ec);
        std::filesystem::create_directories(dir / "out", ec);
    }

    ~TempExportGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

std::vector<std::uint8_t> make_png_2x2(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    std::vector<std::uint8_t> px = {
        r, g, b, a,   r, g, b, a,
        r, g, b, a,   r, g, b, a
    };
    auto res = mmep::exporter::encode_rgba_to_png(2, 2, px);
    REQUIRE(res.ok());
    return res.value();
}

std::vector<std::uint8_t> make_cutout_png_2x2() {
    std::vector<std::uint8_t> px = {
        40, 200, 40, 255,   0, 0, 0, 0,
        0, 0, 0, 0,         40, 200, 40, 255
    };
    auto res = mmep::exporter::encode_rgba_to_png(2, 2, px);
    REQUIRE(res.ok());
    return res.value();
}

} // namespace

TEST_CASE("Exporters generate valid OBJ/MTL, GLB (NEAREST + COLOR_0), and Sponge .schem v2", "[export]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;
    using namespace mmep::exporter;

    TempExportGuard tmp("all_three");

    // 1. Seed a mini world with vanilla stone, cutout leaves, translucent glass, a chest BE, and a modded block
    BlockStateInterner b_int;
    BiomeInterner bm_int;
    ChunkData chunk;
    chunk.pos = ChunkPos{0, 0};
    chunk.data_version = 3465; // 1.20.1
    chunk.set_block(1, 64, 1, b_int.intern_simple("minecraft:stone"));
    chunk.set_block(2, 64, 1, b_int.intern_simple("minecraft:oak_leaves"));
    chunk.set_block(3, 64, 1, b_int.intern_simple("minecraft:glass"));
    chunk.set_block(4, 64, 1, b_int.intern_simple("yuushya:custom_wall"));

    mmep::nbt::NbtCompound be;
    be.set("id", mmep::nbt::NbtTag(std::string("minecraft:chest")));
    be.set("x", mmep::nbt::NbtTag(static_cast<std::int32_t>(1)));
    be.set("y", mmep::nbt::NbtTag(static_cast<std::int32_t>(64)));
    be.set("z", mmep::nbt::NbtTag(static_cast<std::int32_t>(1)));
    be.set("CustomName", mmep::nbt::NbtTag(std::string("ExportedChest")));
    auto be_wire = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(be))});
    REQUIRE(be_wire.ok());
    chunk.block_entities.push_back(RawBlockEntity{BlockPos{1, 64, 1}, "minecraft:chest", be_wire.value()});

    auto chunk_nbt = encode_chunk_nbt(chunk, b_int, bm_int);
    REQUIRE(chunk_nbt.ok());
    auto chunk_wire = mmep::nbt::serialize_nbt(chunk_nbt.value());
    REQUIRE(chunk_wire.ok());

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> updates;
    updates[{0, 0}] = RawChunkPayload{kChunkCompZlib, 1000, std::move(chunk_wire.value())};
    REQUIRE(write_region_chunks_atomic(tmp.dir / "world" / "region" / "r.0.0.mca", RegionPos{0, 0}, updates).ok());

    // 2. Build synthetic VFS with vanilla + Yuushya-style modded assets
    auto pack_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", make_png_2x2(130, 130, 130, 255)},
        {"assets/minecraft/textures/block/oak_leaves.png", make_cutout_png_2x2()},
        {"assets/minecraft/textures/block/glass.png", make_png_2x2(180, 220, 255, 128)},
        {"assets/yuushya/textures/block/wall.png", make_png_2x2(210, 190, 170, 255)},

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
        {"assets/minecraft/models/block/stone.json", to_bytes(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/stone"}})")},
        {"assets/minecraft/models/block/oak_leaves.json", to_bytes(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/oak_leaves"}})")},
        {"assets/minecraft/models/block/glass.json", to_bytes(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/glass"}})")},
        {"assets/yuushya/models/block/custom_wall.json", to_bytes(R"({"parent":"minecraft:block/cube_all","textures":{"all":"yuushya:block/wall"}})")},

        {"assets/minecraft/blockstates/stone.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        {"assets/minecraft/blockstates/oak_leaves.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/oak_leaves"}}})")},
        {"assets/minecraft/blockstates/glass.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/glass"}}})")},
        {"assets/yuushya/blockstates/custom_wall.json", to_bytes(R"({"variants":{"":{"model":"yuushya:block/custom_wall"}}})")}
    });
    REQUIRE(pack_zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"pack", "Pack", SourceLayer::Mod, {}, true, 0}, pack_zip.value()).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    WorldSessionOptions ro;
    ro.read_only = true;
    auto ws_res = WorldSession::open(tmp.dir / "world", "minecraft:overworld", ro);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    auto mesh_res = mesh_world_box(ws, models, textures, biomes, BlockPos{1, 64, 1}, BlockPos{4, 64, 1});
    REQUIRE(mesh_res.ok());
    const auto& mesh = mesh_res.value();

    // 3. Test OBJ + MTL export
    const auto obj_path = tmp.dir / "out" / "scene.obj";
    auto obj_stats = export_mesh_to_obj(mesh, textures, obj_path);
    REQUIRE(obj_stats.ok());
    REQUIRE(obj_stats.value().quads_written > 0);
    REQUIRE(obj_stats.value().triangles_written == obj_stats.value().quads_written * 2);
    REQUIRE(obj_stats.value().materials_written == 4);
    REQUIRE(obj_stats.value().textures_exported == 4);
    REQUIRE(std::filesystem::exists(obj_path));
    REQUIRE(std::filesystem::exists(tmp.dir / "out" / "scene.mtl"));
    REQUIRE(std::filesystem::exists(tmp.dir / "out" / "textures" / "yuushya_block_wall.png"));

    // 4. Test GLB export (embedded + NEAREST + 3 alpha buckets + COLOR_0)
    const auto glb_path = tmp.dir / "out" / "scene.glb";
    auto glb_stats = export_mesh_to_glb(mesh, textures, glb_path);
    REQUIRE(glb_stats.ok());
    REQUIRE(glb_stats.value().materials_written == 3); // Opaque + Cutout + Translucent!
    REQUIRE(glb_stats.value().textures_packed == 4);

    auto glb_bytes_res = mmep::io::read_file_bytes(glb_path);
    REQUIRE(glb_bytes_res.ok());
    const auto& glb = glb_bytes_res.value();
    REQUIRE(glb.size() >= 28);
    REQUIRE(read_le32(glb.data() + 0) == 0x46546C67U); // "glTF"
    REQUIRE(read_le32(glb.data() + 4) == 2U);          // v2
    REQUIRE(read_le32(glb.data() + 8) == glb.size());

    const std::uint32_t json_len = read_le32(glb.data() + 12);
    REQUIRE(read_le32(glb.data() + 16) == 0x4E4F534AU); // "JSON"
    const std::string json_str(reinterpret_cast<const char*>(glb.data() + 20), json_len);
    const auto gltf = nlohmann::json::parse(json_str);
    REQUIRE(gltf["asset"]["generator"] == "MMEP");
    REQUIRE(gltf["samplers"][0]["magFilter"] == 9728); // GL_NEAREST -> Closest in Blender!
    REQUIRE(gltf["materials"].size() == 3);
    // Untinted geometry omits COLOR_0 for fast Blender EEVEE shading and splits into separate nodes
    REQUIRE(gltf["meshes"].size() == 3);
    REQUIRE(gltf["nodes"].size() == 4); // MMEP_World + 3 child layer meshes
    REQUIRE_FALSE(gltf["meshes"][0]["primitives"][0]["attributes"].contains("COLOR_0"));

    // 5. Test Sponge .schem v2 export (with vanilla_only filtering modded Yuushya block)
    const auto schem_path = tmp.dir / "out" / "scene.schem";
    SchemExportOptions sopt;
    sopt.vanilla_only = true;
    auto schem_stats = export_world_box_to_schem_v2(ws, BlockPos{1, 64, 1}, BlockPos{4, 64, 1}, schem_path, sopt);
    REQUIRE(schem_stats.ok());
    REQUIRE(schem_stats.value().width == 4);
    REQUIRE(schem_stats.value().height == 1);
    REQUIRE(schem_stats.value().length == 1);
    REQUIRE(schem_stats.value().skipped_modded_blocks == 1);
    REQUIRE(schem_stats.value().skipped_modded_ids.contains("yuushya:custom_wall"));
    REQUIRE(schem_stats.value().block_entities_exported == 1);

    auto schem_nbt = mmep::nbt::read_nbt_file(schem_path);
    REQUIRE(schem_nbt.ok());
    REQUIRE(schem_nbt.value().name == "Schematic");
    const auto* sroot = schem_nbt.value().tag.as_compound();
    REQUIRE(sroot != nullptr);
    REQUIRE(sroot->get_int("Version") == 2);
    REQUIRE(sroot->get_int("DataVersion") == 3465);
    const auto* bes = sroot->get_list("BlockEntities");
    REQUIRE(bes != nullptr);
    REQUIRE(bes->size() == 1);
    const auto* be0 = bes->items[0].as_compound();
    REQUIRE(be0 != nullptr);
    REQUIRE(*be0->get_string("Id") == "minecraft:chest");
    REQUIRE(*be0->get("Pos")->as_int_array() == mmep::nbt::IntArray{0, 0, 0}); // Relative to (1,64,1)!
}
