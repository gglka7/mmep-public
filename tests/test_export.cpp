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
