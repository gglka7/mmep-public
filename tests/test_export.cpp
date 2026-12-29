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
#include "mmep/export/schem_importer.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_metadata.hpp"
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
    // 4 diffuse PNGs + 2 dedicated grayscale _alpha.png masks for Cutout & Translucent buckets
    REQUIRE(obj_stats.value().textures_exported == 6);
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

    // 6. Round-trip import of the exported Sponge .schem v2 into VoxelClipboard
    auto imp_v2 = import_schem_file(schem_path);
    REQUIRE(imp_v2.ok());
    REQUIRE(imp_v2.value().schem_version == 2);
    REQUIRE(imp_v2.value().clipboard.width == 4);
    REQUIRE(imp_v2.value().clipboard.height == 1);
    REQUIRE(imp_v2.value().clipboard.length == 1);
    REQUIRE(imp_v2.value().clipboard.data_version == 3465);
    REQUIRE(imp_v2.value().clipboard.block_at(0, 0, 0).id == "minecraft:stone");
    REQUIRE(imp_v2.value().clipboard.block_at(1, 0, 0).id == "minecraft:oak_leaves");
    REQUIRE(imp_v2.value().clipboard.block_at(2, 0, 0).id == "minecraft:glass");
    REQUIRE(imp_v2.value().clipboard.block_at(3, 0, 0).is_air()); // vanilla_only skipped modded wall
    REQUIRE(imp_v2.value().clipboard.block_entities.size() == 1);
    REQUIRE(imp_v2.value().clipboard.block_entities[0].id == "minecraft:chest");
    REQUIRE(*imp_v2.value().clipboard.block_entities[0].data.get_string("CustomName") == "ExportedChest");
}

TEST_CASE("Sponge .schem v3 importer decodes nested Blocks, Biomes, BlockEntities, and rejects corrupt varints", "[export][schem]") {
    using namespace mmep::nbt;
    using namespace mmep::exporter;

    // Construct a spec-compliant Sponge Schematic v3 payload wrapped under outer "" -> "Schematic"
    NbtCompound bpal;
    bpal.set("minecraft:air", NbtTag(static_cast<std::int32_t>(0)));
    bpal.set("minecraft:oak_stairs[facing=south,half=top]", NbtTag(static_cast<std::int32_t>(1)));

    NbtCompound be_data;
    be_data.set("CustomName", NbtTag(std::string("V3Barrel")));
    NbtCompound be_entry;
    be_entry.set("Id", NbtTag(std::string("minecraft:barrel")));
    be_entry.set("Pos", NbtTag(IntArray{1, 0, 0}));
    be_entry.set("Data", NbtTag(std::move(be_data)));
    NbtList be_list;
    be_list.element_type = TagType::Compound;
    be_list.items.push_back(NbtTag(std::move(be_entry)));

    NbtCompound blocks;
    blocks.set("Palette", NbtTag(std::move(bpal)));
    blocks.set("Data", NbtTag(ByteArray{0, 1})); // 2x1x1: air at (0,0,0), stairs at (1,0,0)
    blocks.set("BlockEntities", NbtTag(std::move(be_list)));

    NbtCompound biome_pal;
    biome_pal.set("minecraft:cherry_grove", NbtTag(static_cast<std::int32_t>(0)));
    NbtCompound biomes;
    biomes.set("Palette", NbtTag(std::move(biome_pal)));
    biomes.set("Data", NbtTag(ByteArray{0, 0}));

    NbtCompound meta;
    meta.set("Name", NbtTag(std::string("SpongeV3Sample")));
    meta.set("Author", NbtTag(std::string("Tester")));

    NbtCompound schem;
    schem.set("Version", NbtTag(static_cast<std::int32_t>(3)));
    schem.set("DataVersion", NbtTag(static_cast<std::int32_t>(4189)));
    schem.set("Width", NbtTag(static_cast<std::int16_t>(2)));
    schem.set("Height", NbtTag(static_cast<std::int16_t>(1)));
    schem.set("Length", NbtTag(static_cast<std::int16_t>(1)));
    schem.set("Metadata", NbtTag(std::move(meta)));
    schem.set("Blocks", NbtTag(std::move(blocks)));
    schem.set("Biomes", NbtTag(std::move(biomes)));

    NbtCompound outer;
    outer.set("Schematic", NbtTag(std::move(schem)));

    WriteOptions wopt;
    wopt.compression = CompressionKind::Gzip;
    auto wire = serialize_nbt(NamedTag{"", NbtTag(std::move(outer))}, wopt);
    REQUIRE(wire.ok());

    auto imp = import_schem_bytes(wire.value());
    REQUIRE(imp.ok());
    REQUIRE(imp.value().schem_version == 3);
    REQUIRE(imp.value().author == "Tester");
    const auto& clip = imp.value().clipboard;
    REQUIRE(clip.name == "SpongeV3Sample");
    REQUIRE(clip.width == 2);
    REQUIRE(clip.height == 1);
    REQUIRE(clip.length == 1);
    REQUIRE(clip.block_at(0, 0, 0).is_air());
    REQUIRE(clip.block_at(1, 0, 0).id == "minecraft:oak_stairs");
    REQUIRE(clip.block_at(1, 0, 0).properties.at("facing") == "south");
    REQUIRE(clip.block_at(1, 0, 0).properties.at("half") == "top");
    REQUIRE(clip.block_entities.size() == 1);
    REQUIRE(clip.block_entities[0].id == "minecraft:barrel");
    REQUIRE(*clip.block_entities[0].data.get_string("CustomName") == "V3Barrel");
    REQUIRE(clip.biomes.size() == 2);
    REQUIRE(clip.biome_palette[clip.biomes[1]] == "minecraft:cherry_grove");

    // Corrupt truncated varint stream must return an error cleanly
    NbtCompound bad_pal;
    bad_pal.set("minecraft:stone", NbtTag(static_cast<std::int32_t>(0)));
    NbtCompound bad_root;
    bad_root.set("Version", NbtTag(static_cast<std::int32_t>(2)));
    bad_root.set("Width", NbtTag(static_cast<std::int16_t>(2)));
    bad_root.set("Height", NbtTag(static_cast<std::int16_t>(1)));
    bad_root.set("Length", NbtTag(static_cast<std::int16_t>(1)));
    bad_root.set("Palette", NbtTag(std::move(bad_pal)));
    bad_root.set("BlockData", NbtTag(ByteArray{static_cast<std::int8_t>(0x80)})); // Unterminated varint!
    auto bad_wire = serialize_nbt(NamedTag{"Schematic", NbtTag(std::move(bad_root))});
    REQUIRE(bad_wire.ok());
    REQUIRE_FALSE(import_schem_bytes(bad_wire.value()).ok());
}

TEST_CASE("GLB exporter encodes COLOR_0 biome tint in linear RGB per glTF 2.0 specification", "[export][glb]") {
    using namespace mmep::assets;
    using namespace mmep::mesher;
    using namespace mmep::exporter;

    AssetVfs vfs;
    TextureRegistry textures(vfs);

    MeshResult mesh;
    mesh.origin = {0, 0, 0};
    mesh.texture_ids = {"mmep:missing"};

    MeshBatch batch;
    batch.texture_index = 0;
    batch.bucket = AlphaClass::Opaque;
    // Standard Plains grass sRGB tint: (145, 189, 89, 255) -> linear u16 ~(18556, 33349, 6585, 65535)
    const std::array<std::uint8_t, 4> srgb_grass = {145, 189, 89, 255};
    batch.vertices = {
        {{0.0f, 0.0f, 0.0f}, {0, 1, 0}, {0, 0}, srgb_grass, 0},
        {{1.0f, 0.0f, 0.0f}, {0, 1, 0}, {1, 0}, srgb_grass, 0},
        {{1.0f, 0.0f, 1.0f}, {0, 1, 0}, {1, 1}, srgb_grass, 0},
    };
    batch.indices = {0, 1, 2};
    mesh.batches.push_back(std::move(batch));

    const auto tmp_glb = std::filesystem::temp_directory_path() / "mmep_test_glb_linear_color.glb";
    std::error_code ec;
    std::filesystem::remove(tmp_glb, ec);

    const std::uint64_t ssd_before = mmep::io::session_bytes_written();
    auto res = export_mesh_to_glb(mesh, textures, tmp_glb);
    REQUIRE(res.ok());
    CHECK(mmep::io::session_bytes_written() >= ssd_before + res.value().glb_bytes);

    auto bytes_res = mmep::io::read_file_bytes(tmp_glb);
    std::filesystem::remove(tmp_glb, ec);
    REQUIRE(bytes_res.ok());
    const auto& glb = bytes_res.value();
    REQUIRE(glb.size() > 28);

    auto read_le32 = [&](std::size_t off) -> std::uint32_t {
        return static_cast<std::uint32_t>(glb[off]) |
               (static_cast<std::uint32_t>(glb[off + 1]) << 8U) |
               (static_cast<std::uint32_t>(glb[off + 2]) << 16U) |
               (static_cast<std::uint32_t>(glb[off + 3]) << 24U);
    };
    auto read_le16 = [&](std::size_t off) -> std::uint16_t {
        return static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(glb[off]) |
            (static_cast<std::uint16_t>(glb[off + 1]) << 8U));
    };
    const std::uint32_t json_len = read_le32(12);
    const std::string json_str(reinterpret_cast<const char*>(glb.data() + 20), json_len);
    const auto gltf = nlohmann::json::parse(json_str);
    const std::size_t bin_start = 20 + json_len + 8;

    const auto col_acc_idx = gltf["meshes"][0]["primitives"][0]["attributes"]["COLOR_0"].get<std::size_t>();
    const auto& col_acc = gltf["accessors"][col_acc_idx];
    REQUIRE(col_acc["componentType"] == 5123); // GL_UNSIGNED_SHORT (16-bit normalized linear RGB!)
    REQUIRE(col_acc["type"] == "VEC4");
    REQUIRE(col_acc["normalized"] == true);
    const auto col_bv_idx = col_acc["bufferView"].get<std::size_t>();
    const auto col_off = gltf["bufferViews"][col_bv_idx]["byteOffset"].get<std::size_t>();

    const std::uint16_t r_lin = read_le16(bin_start + col_off + 0);
    const std::uint16_t g_lin = read_le16(bin_start + col_off + 2);
    const std::uint16_t b_lin = read_le16(bin_start + col_off + 4);
    const std::uint16_t a_lin = read_le16(bin_start + col_off + 6);

    // Exact IEC 61966-2-1 sRGB->Linear 16-bit: 145->18556, 189->33349, 89->6585, 255->65535
    CHECK(r_lin >= 18500);
    CHECK(r_lin <= 18610);
    CHECK(g_lin >= 33290);
    CHECK(g_lin <= 33410);
    CHECK(b_lin >= 6540);
    CHECK(b_lin <= 6630);
    CHECK(a_lin == 65535);
}

TEST_CASE("Batch 10: Clean-room separated animatable blocks with hinge pivots and spatial mask export to GLB & OBJ", "[export][batch10]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;
    using namespace mmep::exporter;

    BlockStateInterner bi;
    BiomeInterner bmi;
    auto chunk = std::make_shared<ChunkData>();
    chunk->pos = {0, 0};
    // Static stone floor + 2-block oak_door at (2,10,2..3) + lever at (4,10,2) + trapdoor at (6,10,2)
    chunk->set_block(1, 10, 2, bi.intern_simple("minecraft:stone"));
    chunk->set_block(2, 10, 2, bi.intern(BlockState{"minecraft:oak_door", {{"facing", "north"}, {"half", "lower"}, {"hinge", "left"}, {"open", "false"}}, std::nullopt, false}));
    chunk->set_block(2, 11, 2, bi.intern(BlockState{"minecraft:oak_door", {{"facing", "north"}, {"half", "upper"}, {"hinge", "left"}, {"open", "false"}}, std::nullopt, false}));
    chunk->set_block(4, 10, 2, bi.intern(BlockState{"minecraft:lever", {{"facing", "north"}, {"face", "floor"}, {"powered", "false"}}, std::nullopt, false}));
    chunk->set_block(6, 10, 2, bi.intern(BlockState{"minecraft:oak_trapdoor", {{"facing", "north"}, {"half", "bottom"}, {"open", "false"}}, std::nullopt, false}));

    ChunkGridSnapshot snap;
    snap.block_interner = &bi;
    snap.biome_interner = &bmi;
    snap.chunks.emplace(ChunkPos{0, 0}, chunk);

    AssetVfs vfs;
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    // 1. Split doors + levers, keep trapdoors in static mesh
    MeshOptions opts{};
    opts.animatable_split.enabled = true;
    opts.animatable_split.doors = true;
    opts.animatable_split.levers = true;
    opts.animatable_split.trapdoors = false;

    auto res = mesh_snapshot_box(snap, models, textures, biomes, {0, 10, 0}, {7, 12, 5}, opts);
    REQUIRE(res.ok());
    const auto& mesh = res.value();
    // 2-block door merges into 1 separated object + 1 lever = 2 separated objects total!
    REQUIRE(mesh.separated_objects.size() == 2);
    CHECK(mesh.separated_objects[0].category == "Door");
    CHECK(mesh.separated_objects[0].block_pos == BlockPos{2, 10, 2});
    CHECK(mesh.separated_objects[0].name == "MMEP_Anim_Door_oak_door_2_10_2");
    CHECK(std::fabs(mesh.separated_objects[0].pivot_local[0] - (2.0f + 1.5f / 16.0f)) < 1e-4f);
    CHECK(std::fabs(mesh.separated_objects[0].pivot_local[1] - 0.0f) < 1e-4f);
    CHECK(std::fabs(mesh.separated_objects[0].pivot_local[2] - (2.0f + 14.5f / 16.0f)) < 1e-4f);
    CHECK(mesh.separated_objects[1].category == "Lever");

    // 2. Spatial mask (inside [0..3, 10..12, 0..5] splits ONLY the door, leaving lever static!)
    MeshOptions masked_opts = opts;
    masked_opts.animatable_split.spatial_mask_mode = 1;
    masked_opts.animatable_split.mask_min = {0, 10, 0};
    masked_opts.animatable_split.mask_max = {3, 12, 5};
    auto masked_res = mesh_snapshot_box(snap, models, textures, biomes, {0, 10, 0}, {7, 12, 5}, masked_opts);
    REQUIRE(masked_res.ok());
    REQUIRE(masked_res.value().separated_objects.size() == 1);
    CHECK(masked_res.value().separated_objects[0].category == "Door");

    // 3. Export GLB & verify MMEP_Animatable hierarchy + node translations + extras
    const auto tmp_dir = std::filesystem::temp_directory_path() / "mmep_test_anim_export";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    const auto tmp_glb = tmp_dir / "anim.glb";
    const auto tmp_obj = tmp_dir / "anim.obj";

    auto glb_r = export_mesh_to_glb(mesh, textures, tmp_glb);
    REQUIRE(glb_r.ok());
    auto glb_bytes = mmep::io::read_file_bytes(tmp_glb);
    REQUIRE(glb_bytes.ok());
    auto read_le32 = [&](std::size_t off) -> std::uint32_t {
        const auto& b = glb_bytes.value();
        return static_cast<std::uint32_t>(b[off]) |
               (static_cast<std::uint32_t>(b[off + 1]) << 8U) |
               (static_cast<std::uint32_t>(b[off + 2]) << 16U) |
               (static_cast<std::uint32_t>(b[off + 3]) << 24U);
    };
    const std::uint32_t jlen = read_le32(12);
    const auto gltf = nlohmann::json::parse(
        std::string(reinterpret_cast<const char*>(glb_bytes.value().data() + 20), jlen));

    bool found_anim_root = false;
    bool found_door_node = false;
    for (const auto& n : gltf["nodes"]) {
        if (n.value("name", "") == "MMEP_Animatable") {
            found_anim_root = true;
            CHECK(n["children"].size() == 2);
        }
        if (n.value("name", "") == "MMEP_Anim_Door_oak_door_2_10_2") {
            found_door_node = true;
            REQUIRE(n.contains("translation"));
            CHECK(std::fabs(n["translation"][0].get<float>() - (2.0f + 1.5f / 16.0f)) < 1e-4f);
            CHECK(n["extras"]["mmep_animatable"].get<bool>() == true);
            CHECK(n["extras"]["mmep_category"].get<std::string>() == "Door");
        }
    }
    CHECK(found_anim_root);
    CHECK(found_door_node);

    // 4. Export OBJ & verify individual o MMEP_World + o MMEP_Anim_Door_* objects
    auto obj_r = export_mesh_to_obj(mesh, textures, tmp_obj);
    REQUIRE(obj_r.ok());
    auto obj_bytes = mmep::io::read_file_bytes(tmp_obj);
    REQUIRE(obj_bytes.ok());
    const std::string obj_txt(obj_bytes.value().begin(), obj_bytes.value().end());
    CHECK(obj_txt.find("o MMEP_World\n") != std::string::npos);
    CHECK(obj_txt.find("o MMEP_Anim_Door_oak_door_2_10_2\n") != std::string::npos);
    CHECK(obj_txt.find("o MMEP_Anim_Lever_lever_4_10_2\n") != std::string::npos);

    std::filesystem::remove_all(tmp_dir, ec);
}

TEST_CASE("Mineways-style export options: Split modes, Texture modes, Y-up/Z-up, and 0/90/180/270 Y rotation (GLB + OBJ)", "[export][mineways]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;
    using namespace mmep::exporter;

    TempExportGuard tmp("mineways_matrix");

    // Seed a mini-world with multi-textured grass_block (tinted top + untinted dirt/side), stone, oak_leaves (cutout), glass (translucent)
    BlockStateInterner bi;
    BiomeInterner bmi;
    auto chunk = std::make_shared<ChunkData>();
    chunk->pos = {0, 0};
    chunk->data_version = 3465;
    chunk->set_block(1, 64, 1, bi.intern_simple("minecraft:stone"));
    chunk->set_block(2, 64, 1, bi.intern_simple("minecraft:grass_block"));
    chunk->set_block(3, 64, 1, bi.intern_simple("minecraft:oak_leaves"));
    chunk->set_block(4, 64, 1, bi.intern_simple("minecraft:glass"));
    chunk->set_block(1, 65, 1, bi.intern_simple("minecraft:stone")); // Asymmetric height along Y at X=1, Z=1 to verify rotation & Z-up!

    ChunkGridSnapshot snap;
    snap.block_interner = &bi;
    snap.biome_interner = &bmi;
    snap.chunks.emplace(ChunkPos{0, 0}, chunk);

    auto pack_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", make_png_2x2(128, 128, 128, 255)},
        {"assets/minecraft/textures/block/dirt.png", make_png_2x2(134, 96, 67, 255)},
        {"assets/minecraft/textures/block/grass_block_top.png", make_png_2x2(180, 180, 180, 255)},
        {"assets/minecraft/textures/block/grass_block_side.png", make_png_2x2(120, 140, 80, 255)},
        {"assets/minecraft/textures/block/oak_leaves.png", make_cutout_png_2x2()},
        {"assets/minecraft/textures/block/glass.png", make_png_2x2(180, 220, 255, 128)},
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
        {"assets/minecraft/models/block/grass_block.json", to_bytes(R"({
            "textures": {
                "top": "minecraft:block/grass_block_top",
                "bottom": "minecraft:block/dirt",
                "side": "minecraft:block/grass_block_side"
            },
            "elements": [{
                "from": [0, 0, 0], "to": [16, 16, 16],
                "faces": {
                    "down":  { "texture": "#bottom", "cullface": "down" },
                    "up":    { "texture": "#top",    "cullface": "up", "tintindex": 0 },
                    "north": { "texture": "#side",   "cullface": "north" },
                    "south": { "texture": "#side",   "cullface": "south" },
                    "west":  { "texture": "#side",   "cullface": "west" },
                    "east":  { "texture": "#side",   "cullface": "east" }
                }
            }]
        })")},
        {"assets/minecraft/blockstates/stone.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        {"assets/minecraft/blockstates/grass_block.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/grass_block"}}})")},
        {"assets/minecraft/blockstates/oak_leaves.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/oak_leaves"}}})")},
        {"assets/minecraft/blockstates/glass.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/glass"}}})")}
    });
    REQUIRE(pack_zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"pack", "Pack", SourceLayer::VanillaBase, {}, true, 0}, pack_zip.value()).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    MeshOptions mopt{};
    mopt.split_by_block_type = true;
    mopt.treat_outside_bounds_as_air = true;
    auto mesh_res = mesh_snapshot_box(snap, models, textures, biomes, {1, 64, 1}, {4, 65, 1}, mopt);
    REQUIRE(mesh_res.ok());
    const auto& mesh = mesh_res.value();
    REQUIRE(mesh.block_type_ids.size() == 4);

    auto parse_glb_json = [](const std::filesystem::path& p) -> nlohmann::json {
        auto bytes = mmep::io::read_file_bytes(p);
        REQUIRE(bytes.ok());
        const auto& b = bytes.value();
        REQUIRE(b.size() >= 28);
        REQUIRE(read_le32(b.data() + 0) == 0x46546C67U);
        const std::uint32_t jlen = read_le32(b.data() + 12);
        return nlohmann::json::parse(std::string(reinterpret_cast<const char*>(b.data() + 20), jlen));
    };

    auto read_text_file = [](const std::filesystem::path& p) -> std::string {
        auto bytes = mmep::io::read_file_bytes(p);
        REQUIRE(bytes.ok());
        return std::string(bytes.value().begin(), bytes.value().end());
    };

    // --- 1. GLB Split Modes (Monolithic / SplitByMaterial / SplitByBlockType) ---
    {
        GlbExportOptions opt{};
        opt.split_mode = GeometrySplitMode::Monolithic;
        opt.texture_mode = TextureExportMode::Atlas;
        const auto p = tmp.dir / "out" / "glb_mono_atlas.glb";
        auto st = export_mesh_to_glb(mesh, textures, p, opt);
        REQUIRE(st.ok());
        const auto gltf = parse_glb_json(p);
        CHECK(gltf["asset"]["extras"]["split_mode"] == "monolithic");
        CHECK(gltf["asset"]["extras"]["texture_mode"] == "atlas");
        CHECK(gltf["asset"]["extras"]["up_axis"] == "Y");
        CHECK(gltf["asset"]["extras"]["rotate_y_deg"] == 0);
        // 4 layer buckets: Opaque, Opaque_Tinted (grass top), Cutout (leaves), Translucent (glass)
        CHECK(gltf["meshes"].size() == 4);
        CHECK(gltf["images"].size() == 1);
    }

    {
        GlbExportOptions opt{};
        opt.split_mode = GeometrySplitMode::SplitByMaterial;
        opt.texture_mode = TextureExportMode::Atlas;
        const auto p = tmp.dir / "out" / "glb_mat_atlas.glb";
        auto st = export_mesh_to_glb(mesh, textures, p, opt);
        REQUIRE(st.ok());
        const auto gltf = parse_glb_json(p);
        CHECK(gltf["asset"]["extras"]["split_mode"] == "material");
        // 6 unique textures: stone, dirt, grass_block_top(tinted), grass_block_side, oak_leaves, glass
        CHECK(gltf["meshes"].size() == 6);
        CHECK(gltf["materials"].size() == 6);
        CHECK(gltf["images"].size() == 1);
        bool found_stone_mat = false;
        for (const auto& n : gltf["nodes"]) {
            if (n.value("name", "").find("MMEP_Mat_minecraft_block_stone_opaque") != std::string::npos) {
                found_stone_mat = true;
            }
        }
        CHECK(found_stone_mat);
    }

    {
        GlbExportOptions opt{};
        opt.split_mode = GeometrySplitMode::SplitByBlockType;
        opt.texture_mode = TextureExportMode::IndividualPngs;
        opt.embed_textures = true;
        const auto p = tmp.dir / "out" / "glb_block_indiv_embed.glb";
        auto st = export_mesh_to_glb(mesh, textures, p, opt);
        REQUIRE(st.ok());
        CHECK(st.value().atlas_width == 0);
        CHECK(st.value().textures_packed == 6);
        const auto gltf = parse_glb_json(p);
        CHECK(gltf["asset"]["extras"]["split_mode"] == "block_type");
        CHECK(gltf["asset"]["extras"]["texture_mode"] == "individual");
        CHECK(gltf["meshes"].size() == 4); // stone, grass_block, oak_leaves, glass
        CHECK(gltf["images"].size() == 6);
        CHECK(gltf["textures"].size() == 6);
        bool found_grass = false;
        for (const auto& m : gltf["meshes"]) {
            if (m.value("name", "") == "MMEP_Block_minecraft_grass_block") {
                found_grass = true;
                // grass_block has 3 materials (bottom dirt, side, tinted top) inside 1 block mesh!
                CHECK(m["primitives"].size() == 3);
            }
        }
        CHECK(found_grass);
    }

    {
        // GLB IndividualPngs external (embed_textures = false -> textures/*.png)
        GlbExportOptions opt{};
        opt.split_mode = GeometrySplitMode::SplitByBlockType;
        opt.texture_mode = TextureExportMode::IndividualPngs;
        opt.embed_textures = false;
        const auto ext_dir = tmp.dir / "out" / "glb_ext_indiv";
        const auto p = ext_dir / "scene.glb";
        auto st = export_mesh_to_glb(mesh, textures, p, opt);
        REQUIRE(st.ok());
        CHECK(std::filesystem::exists(ext_dir / "textures" / "minecraft_block_stone.png"));
        const auto gltf = parse_glb_json(p);
        REQUIRE(gltf["images"].size() == 6);
        CHECK(gltf["images"][0]["uri"].get<std::string>().starts_with("textures/"));
    }

    {
        // GLB SolidColors (zero images, zero textures, zero samplers, baseColorFactor present!)
        GlbExportOptions opt{};
        opt.split_mode = GeometrySplitMode::SplitByBlockType;
        opt.texture_mode = TextureExportMode::SolidColors;
        const auto p = tmp.dir / "out" / "glb_block_solid.glb";
        auto st = export_mesh_to_glb(mesh, textures, p, opt);
        REQUIRE(st.ok());
        CHECK(st.value().textures_packed == 0);
        CHECK(st.value().atlas_width == 0);
        const auto gltf = parse_glb_json(p);
        CHECK(gltf["asset"]["extras"]["texture_mode"] == "solid");
        CHECK_FALSE(gltf.contains("images"));
        CHECK_FALSE(gltf.contains("textures"));
        CHECK_FALSE(gltf.contains("samplers"));
        CHECK(gltf["meshes"].size() == 4);
        CHECK_FALSE(gltf["meshes"][0]["primitives"][0]["attributes"].contains("TEXCOORD_0"));
        bool found_translucent_blend = false;
        for (const auto& mat : gltf["materials"]) {
            REQUIRE(mat["pbrMetallicRoughness"].contains("baseColorFactor"));
            if (mat.value("alphaMode", "") == "BLEND") {
                found_translucent_blend = true;
                CHECK(mat["pbrMetallicRoughness"]["baseColorFactor"][3].get<float>() < 0.95f);
            }
        }
        CHECK(found_translucent_blend);
    }

    // --- 2. GLB Orientation & Rotation Math (Y-up vs Z-up and 0 / 90 / 180 / 270 deg) ---
    // Bounding box in Minecraft local coords: X in [0..4], Y in [0..2], Z in [0..1]
    {
        auto glb_bbox = [&](bool z_up, int turns) -> std::pair<std::array<float, 3>, std::array<float, 3>> {
            GlbExportOptions opt{};
            opt.up_axis_z = z_up;
            opt.rotate_y_turns = turns;
            opt.split_mode = GeometrySplitMode::Monolithic;
            opt.texture_mode = TextureExportMode::SolidColors;
            const auto p = tmp.dir / "out" / ("rot_" + std::to_string(z_up ? 1 : 0) + "_" + std::to_string(turns) + ".glb");
            auto st = export_mesh_to_glb(mesh, textures, p, opt);
            REQUIRE(st.ok());
            const auto gltf = parse_glb_json(p);
            CHECK(gltf["asset"]["extras"]["up_axis"] == (z_up ? "Z" : "Y"));
            CHECK(gltf["asset"]["extras"]["rotate_y_deg"] == turns * 90);
            std::array<float, 3> lo = {1e9f, 1e9f, 1e9f};
            std::array<float, 3> hi = {-1e9f, -1e9f, -1e9f};
            for (const auto& acc : gltf["accessors"]) {
                if (acc.contains("min") && acc.contains("max")) {
                    for (int k = 0; k < 3; ++k) {
                        lo[k] = std::min(lo[k], acc["min"][k].get<float>());
                        hi[k] = std::max(hi[k], acc["max"][k].get<float>());
                    }
                }
            }
            return {lo, hi};
        };

        // Y-up, 0 deg: X=[0,4], Y=[0,2], Z=[0,1]
        auto [lo0, hi0] = glb_bbox(false, 0);
        CHECK(std::fabs(lo0[0] - 0.0f) < 1e-4f); CHECK(std::fabs(hi0[0] - 4.0f) < 1e-4f);
        CHECK(std::fabs(lo0[1] - 0.0f) < 1e-4f); CHECK(std::fabs(hi0[1] - 2.0f) < 1e-4f);
        CHECK(std::fabs(lo0[2] - 0.0f) < 1e-4f); CHECK(std::fabs(hi0[2] - 1.0f) < 1e-4f);

        // Y-up, 90 deg CW: (x,y,z)->(-z,y,x) => X=[-1,0], Y=[0,2], Z=[0,4]
        auto [lo1, hi1] = glb_bbox(false, 1);
        CHECK(std::fabs(lo1[0] - (-1.0f)) < 1e-4f); CHECK(std::fabs(hi1[0] - 0.0f) < 1e-4f);
        CHECK(std::fabs(lo1[1] - 0.0f) < 1e-4f);    CHECK(std::fabs(hi1[1] - 2.0f) < 1e-4f);
        CHECK(std::fabs(lo1[2] - 0.0f) < 1e-4f);    CHECK(std::fabs(hi1[2] - 4.0f) < 1e-4f);

        // Y-up, 180 deg: (-x,y,-z) => X=[-4,0], Y=[0,2], Z=[-1,0]
        auto [lo2, hi2] = glb_bbox(false, 2);
        CHECK(std::fabs(lo2[0] - (-4.0f)) < 1e-4f); CHECK(std::fabs(hi2[0] - 0.0f) < 1e-4f);
        CHECK(std::fabs(lo2[2] - (-1.0f)) < 1e-4f); CHECK(std::fabs(hi2[2] - 0.0f) < 1e-4f);

        // Y-up, 270 deg: (z,y,-x) => X=[0,1], Y=[0,2], Z=[-4,0]
        auto [lo3, hi3] = glb_bbox(false, 3);
        CHECK(std::fabs(lo3[0] - 0.0f) < 1e-4f);    CHECK(std::fabs(hi3[0] - 1.0f) < 1e-4f);
        CHECK(std::fabs(lo3[2] - (-4.0f)) < 1e-4f); CHECK(std::fabs(hi3[2] - 0.0f) < 1e-4f);

        // Z-up, 0 deg: (x,-z,y) => X=[0,4], Y=[-1,0], Z=[0,2] (height is now along +Z!)
        auto [lz0, hz0] = glb_bbox(true, 0);
        CHECK(std::fabs(lz0[0] - 0.0f) < 1e-4f);    CHECK(std::fabs(hz0[0] - 4.0f) < 1e-4f);
        CHECK(std::fabs(lz0[1] - (-1.0f)) < 1e-4f); CHECK(std::fabs(hz0[1] - 0.0f) < 1e-4f);
        CHECK(std::fabs(lz0[2] - 0.0f) < 1e-4f);    CHECK(std::fabs(hz0[2] - 2.0f) < 1e-4f);

        // Z-up, 90 deg: (rx,-rz,ry) where rx=-z, rz=x, ry=y => X=[-1,0], Y=[-4,0], Z=[0,2]
        auto [lz1, hz1] = glb_bbox(true, 1);
        CHECK(std::fabs(lz1[0] - (-1.0f)) < 1e-4f); CHECK(std::fabs(hz1[0] - 0.0f) < 1e-4f);
        CHECK(std::fabs(lz1[1] - (-4.0f)) < 1e-4f); CHECK(std::fabs(hz1[1] - 0.0f) < 1e-4f);
        CHECK(std::fabs(lz1[2] - 0.0f) < 1e-4f);    CHECK(std::fabs(hz1[2] - 2.0f) < 1e-4f);
    }

    // --- 3. OBJ Split Modes + Texture Modes (Atlas / IndividualPngs / SolidColors) + Z-up + Rotation ---
    {
        // OBJ Monolithic + Atlas
        ObjExportOptions opt{};
        opt.split_mode = GeometrySplitMode::Monolithic;
        opt.split_groups_by_material = false;
        opt.texture_mode = TextureExportMode::Atlas;
        opt.up_axis_z = true;
        opt.rotate_y_turns = 1;
        const auto p = tmp.dir / "out" / "obj_mono_atlas.obj";
        auto st = export_mesh_to_obj(mesh, textures, p, opt);
        REQUIRE(st.ok());
        CHECK(st.value().objects_written == 1);
        CHECK(st.value().atlas_width > 0);
        CHECK(st.value().atlas_height > 0);
        CHECK(st.value().materials_written == 3); // MMEP_Atlas_Opaque / Cutout / Translucent
        CHECK(std::filesystem::exists(tmp.dir / "out" / "obj_mono_atlas_atlas.png"));
        CHECK(std::filesystem::exists(tmp.dir / "out" / "obj_mono_atlas_atlas_cutout_alpha.png"));
        CHECK(std::filesystem::exists(tmp.dir / "out" / "obj_mono_atlas_atlas_blend_alpha.png"));
        const std::string obj = read_text_file(p);
        CHECK(obj.find("# Up-Axis: Z-up\n") != std::string::npos);
        CHECK(obj.find("# Rotation-Y: 90 deg\n") != std::string::npos);
        CHECK(obj.find("# Split-Mode: monolithic\n") != std::string::npos);
        CHECK(obj.find("# Texture-Mode: atlas\n") != std::string::npos);
        CHECK(obj.find("o MMEP_World\n") != std::string::npos);
        CHECK(obj.find("\ng ") == std::string::npos);
    }

    {
        // OBJ SplitByMaterial + IndividualPngs
        ObjExportOptions opt{};
        opt.split_mode = GeometrySplitMode::SplitByMaterial;
        opt.texture_mode = TextureExportMode::IndividualPngs;
        const auto p = tmp.dir / "out" / "obj_mat_indiv.obj";
        auto st = export_mesh_to_obj(mesh, textures, p, opt);
        REQUIRE(st.ok());
        CHECK(st.value().objects_written == 6);
        CHECK(st.value().materials_written == 6);
        const std::string obj = read_text_file(p);
        CHECK(obj.find("o MMEP_Mat_minecraft_block_stone_opaque\n") != std::string::npos);
        CHECK(obj.find("o MMEP_Mat_minecraft_block_glass_blend\n") != std::string::npos);
    }

    {
        // OBJ SplitByBlockType + SolidColors (zero PNGs, zero vt lines, 4 block objects, stone gray Kd!)
        ObjExportOptions opt{};
        opt.split_mode = GeometrySplitMode::SplitByBlockType;
        opt.texture_mode = TextureExportMode::SolidColors;
        const auto p = tmp.dir / "out" / "obj_block_solid.obj";
        auto st = export_mesh_to_obj(mesh, textures, p, opt);
        REQUIRE(st.ok());
        CHECK(st.value().objects_written == 4);
        CHECK(st.value().textures_exported == 0);
        const std::string obj = read_text_file(p);
        CHECK(obj.find("o MMEP_Block_minecraft_stone\n") != std::string::npos);
        CHECK(obj.find("o MMEP_Block_minecraft_grass_block\n") != std::string::npos);
        CHECK(obj.find("o MMEP_Block_minecraft_oak_leaves\n") != std::string::npos);
        CHECK(obj.find("o MMEP_Block_minecraft_glass\n") != std::string::npos);
        CHECK(obj.find("\nvt ") == std::string::npos);
        CHECK(obj.find("//") != std::string::npos);
        const std::string mtl = read_text_file(tmp.dir / "out" / "obj_block_solid.mtl");
        CHECK(mtl.find("map_Kd") == std::string::npos);
        // Stone 128/255 in linear RGB (~0.2159) -> verify real average linear color is written instead of 1.0000!
        CHECK(mtl.find("Kd 0.2159 0.2159 0.2159") != std::string::npos);
    }

    {
        // OBJ SplitByMaterial + Atlas (separate material objects sharing one packed atlas PNG!)
        ObjExportOptions opt{};
        opt.split_mode = GeometrySplitMode::SplitByMaterial;
        opt.texture_mode = TextureExportMode::Atlas;
        const auto p = tmp.dir / "out" / "obj_mat_atlas.obj";
        auto st = export_mesh_to_obj(mesh, textures, p, opt);
        REQUIRE(st.ok());
        CHECK(st.value().objects_written == 6);
        CHECK(st.value().materials_written == 6);
        CHECK(st.value().atlas_width > 0);
        const std::string mtl = read_text_file(tmp.dir / "out" / "obj_mat_atlas.mtl");
        CHECK(mtl.find("map_Kd obj_mat_atlas_atlas.png") != std::string::npos);
    }

    {
        // GLB Monolithic + IndividualPngs (4 alpha/tint layer nodes with multi-material primitives)
        GlbExportOptions opt{};
        opt.split_mode = GeometrySplitMode::Monolithic;
        opt.texture_mode = TextureExportMode::IndividualPngs;
        opt.embed_textures = true;
        const auto p = tmp.dir / "out" / "glb_mono_indiv.glb";
        auto st = export_mesh_to_glb(mesh, textures, p, opt);
        REQUIRE(st.ok());
        CHECK(st.value().textures_packed == 6);
        const auto gltf = parse_glb_json(p);
        CHECK(gltf["meshes"].size() == 4);
        CHECK(gltf["images"].size() == 6);
        CHECK(gltf["materials"].size() == 6);
    }

    // --- 4. .mmep session_export JSON round-trip for new Mineways fields ---
    {
        MmepProjectMetadata meta{};
        meta.has_session_state = true;
        meta.session_export.glb_split_mode = 2;
        meta.session_export.glb_texture_mode = 1;
        meta.session_export.glb_rotate_y_turns = 3;
        meta.session_export.glb_up_axis_z = true;
        meta.session_export.obj_split_mode = 1;
        meta.session_export.obj_texture_mode = 0;
        meta.session_export.obj_atlas_gutter_px = 6;
        meta.session_export.obj_rotate_y_turns = 2;
        meta.session_export.obj_up_axis_z = true;
        auto s = serialize_mmep_metadata(meta);
        REQUIRE(s.ok());
        auto parsed = parse_mmep_metadata(s.value());
        REQUIRE(parsed.ok());
        const auto& se = parsed.value().session_export;
        CHECK(se.glb_split_mode == 2);
        CHECK(se.glb_texture_mode == 1);
        CHECK(se.glb_rotate_y_turns == 3);
        CHECK(se.glb_up_axis_z == true);
        CHECK(se.obj_split_mode == 1);
        CHECK(se.obj_texture_mode == 0);
        CHECK(se.obj_atlas_gutter_px == 6);
        CHECK(se.obj_rotate_y_turns == 2);
        CHECK(se.obj_up_axis_z == true);
    }
}
