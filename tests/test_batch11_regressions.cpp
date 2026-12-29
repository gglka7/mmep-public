// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <catch2/catch_test_macros.hpp>

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/render/camera.hpp"
#include "mmep/render/texture_atlas.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/clipboard.hpp"
#include "mmep/world/legacy_flattening.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_generator.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>
#include <stb_image_write.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

struct ScopedTempDirB11 {
    std::filesystem::path dir;
    explicit ScopedTempDirB11(const std::string& tag) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        dir = std::filesystem::temp_directory_path() /
              ("mmep_test_b11_" + tag + "_" + std::to_string(stamp));
        std::filesystem::create_directories(dir);
    }
    ~ScopedTempDirB11() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

std::vector<std::uint8_t> make_solid_png_b11(int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL);
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
        rgba[i + 0] = r;
        rgba[i + 1] = g;
        rgba[i + 2] = b;
        rgba[i + 3] = a;
    }
    std::vector<std::uint8_t> out;
    auto cb = [](void* ctx, void* data, int size) {
        auto* vec = static_cast<std::vector<std::uint8_t>*>(ctx);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        vec->insert(vec->end(), bytes, bytes + size);
    };
    stbi_write_png_to_func(cb, &out, w, h, 4, rgba.data(), w * 4);
    return out;
}

std::vector<std::uint8_t> str_bytes_b11(const std::string& s) {
    return std::vector<std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(s.data()),
        reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
}

std::string make_test_uuid_hex(std::uint32_t seq, int version_nibble) {
    char buf[40];
    std::snprintf(
        buf,
        sizeof(buf),
        "%08x-1234-%x567-89ab-%012x",
        seq + 1U,
        version_nibble & 0xF,
        seq + 0x100U);
    return buf;
}

std::string make_bedrock_uuid(std::uint32_t seq) {
    char buf[40];
    std::snprintf(buf, sizeof(buf), "00000000-0000-0000-0009-%012x", seq + 1U);
    return buf;
}

mmep::nbt::NbtCompound make_player_nbt(double x, double y, double z, const std::string& bukkit_name = {}) {
    mmep::nbt::NbtCompound root;
    mmep::nbt::NbtList pos;
    pos.element_type = mmep::nbt::TagType::Double;
    pos.items.emplace_back(x);
    pos.items.emplace_back(y);
    pos.items.emplace_back(z);
    root.set("Pos", mmep::nbt::NbtTag(std::move(pos)));
    root.set("Dimension", mmep::nbt::NbtTag(std::string("minecraft:overworld")));
    root.set("playerGameType", mmep::nbt::NbtTag(static_cast<std::int32_t>(0)));
    if (!bukkit_name.empty()) {
        mmep::nbt::NbtCompound bukkit;
        bukkit.set("lastKnownName", mmep::nbt::NbtTag(bukkit_name));
        root.set("bukkit", mmep::nbt::NbtTag(std::move(bukkit)));
    }
    return root;
}

bool write_gzip_nbt_file_b11(const std::filesystem::path& path, const mmep::nbt::NbtCompound& root) {
    mmep::nbt::WriteOptions wopts{};
    wopts.compression = mmep::nbt::CompressionKind::Gzip;
    auto ser = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(root)}, wopts);
    if (!ser) return false;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(ser.value().data()), static_cast<std::streamsize>(ser.value().size()));
    return out.good();
}

} // namespace

TEST_CASE("Batch 11: Pre-1.13 door half sync does not mark unmodified chunk dirty", "[batch11][world][legacy]") {
    mmep::nbt::NbtCompound root;
    root.set("DataVersion", mmep::nbt::NbtTag(static_cast<std::int32_t>(1343))); // 1.12.2

    mmep::nbt::NbtCompound level;
    level.set("xPos", mmep::nbt::NbtTag(static_cast<std::int32_t>(0)));
    level.set("zPos", mmep::nbt::NbtTag(static_cast<std::int32_t>(0)));

    mmep::nbt::NbtCompound sec;
    sec.set("Y", mmep::nbt::NbtTag(static_cast<std::int8_t>(4))); // y=64..79
    std::vector<std::int8_t> blocks(4096, 0);
    std::vector<std::int8_t> data(2048, 0);

    // Place a two-block oak door (legacy id 64) at local (2, 0, 2) lower (facing=south/meta=1, open=true/meta|=4 -> 5)
    // and (2, 1, 2) upper (meta=8 -> upper, hinge=left)
    const std::size_t idx_lo = 0 * 256 + 2 * 16 + 2;
    const std::size_t idx_hi = 1 * 256 + 2 * 16 + 2;
    blocks[idx_lo] = static_cast<std::int8_t>(64);
    blocks[idx_hi] = static_cast<std::int8_t>(64);
    auto set_nibble = [&](std::size_t idx, std::uint8_t val) {
        const std::size_t b = idx >> 1;
        std::uint8_t cur = static_cast<std::uint8_t>(data[b]);
        if ((idx & 1U) == 0U) {
            cur = static_cast<std::uint8_t>((cur & 0xF0U) | (val & 0x0FU));
        } else {
            cur = static_cast<std::uint8_t>((cur & 0x0FU) | ((val & 0x0FU) << 4U));
        }
        data[b] = static_cast<std::int8_t>(cur);
    };
    set_nibble(idx_lo, 5); // lower half: facing=south, open=true
    set_nibble(idx_hi, 8); // upper half: hinge=left

    sec.set("Blocks", mmep::nbt::NbtTag(std::move(blocks)));
    sec.set("Data", mmep::nbt::NbtTag(std::move(data)));

    mmep::nbt::NbtList sections;
    sections.element_type = mmep::nbt::TagType::Compound;
    sections.items.emplace_back(std::move(sec));
    level.set("Sections", mmep::nbt::NbtTag(std::move(sections)));
    root.set("Level", mmep::nbt::NbtTag(std::move(level)));

    mmep::world::BlockStateInterner bi;
    mmep::world::BiomeInterner bio;
    mmep::nbt::NamedTag named_root{"", mmep::nbt::NbtTag(std::move(root))};
    auto dec = mmep::world::decode_chunk_nbt(named_root, bi, bio);
    REQUIRE(dec.ok());
    const auto& chunk = dec.value();
    // Critical Batch 11 fix: syncing legacy door halves on load must NOT leave chunk dirty!
    CHECK_FALSE(chunk.dirty);
    CHECK(chunk.edit_revision == 0);

    // Verify upper half actually inherited facing & open from lower half
    const auto hi_id = chunk.get_block(2, 65, 2);
    const auto& hi_st = bi.get(hi_id);
    CHECK(hi_st.id == "minecraft:oak_door");
    CHECK(hi_st.properties.count("half") == 1);
    CHECK(hi_st.properties.at("half") == "upper");
    CHECK(hi_st.properties.count("open") == 1);
    CHECK(hi_st.properties.at("open") == "true");

    // Verify expanded reverse flattening mappings (modern -> pre-1.13 legacy)
    for (const auto& [key, expected_id] : std::vector<std::pair<std::string, std::uint16_t>>{
             {"minecraft:smooth_stone", 43},
             {"minecraft:wall_torch[facing=east]", 50},
             {"minecraft:infested_stone", 97},
             {"minecraft:oak_wall_sign[facing=north]", 68},
             {"minecraft:redstone_wall_torch[facing=west,lit=true]", 76},
             {"minecraft:lever[face=wall,facing=north,powered=true]", 69},
         }) {
        const auto bs = mmep::world::BlockState::from_canonical_key(key);
        const auto leg = mmep::world::modern_block_to_legacy(bs);
        REQUIRE(leg.has_value());
        CHECK(leg->id == expected_id);
    }
}

TEST_CASE("Batch 11: Undo and Redo bump chunk edit_revision for incremental autosave", "[batch11][world][autosave]") {
    ScopedTempDirB11 tmp("undo_rev");
    mmep::world::BenchWorldOptions gen_opts{};
    gen_opts.output_dir = tmp.dir / "w";
    gen_opts.preset = "debug-grid";
    REQUIRE(mmep::world::generate_bench_world(gen_opts).ok());

    auto ws_res = mmep::world::WorldSession::open(tmp.dir / "w", "minecraft:overworld");
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    const mmep::world::BlockPos p{2, 70, 2};
    const auto orig_id = ws.get_block(p).value();
    const auto stone_id = ws.block_interner().intern(mmep::world::BlockState::from_canonical_key("minecraft:stone"));
    const auto gold_id = ws.block_interner().intern(mmep::world::BlockState::from_canonical_key("minecraft:gold_block"));

    // Edit 1 -> stone, Edit 2 -> gold
    ws.begin_transaction("t1");
    REQUIRE(ws.set_block(p, stone_id).ok());
    ws.commit_transaction();

    ws.begin_transaction("t2");
    REQUIRE(ws.set_block(p, gold_id).ok());
    ws.commit_transaction();

    const auto snap1 = tmp.dir / "snap1";
    REQUIRE(ws.write_autosave_snapshot(snap1).ok());

    // Undo t2 -> back to stone; edit_revision must increase so incremental snap2 does NOT hardlink stale gold!
    const auto rev_before_undo = ws.find_loaded_chunk_shared({0, 0})->edit_revision;
    REQUIRE(ws.undo().ok());
    const auto rev_after_undo = ws.find_loaded_chunk_shared({0, 0})->edit_revision;
    CHECK(rev_after_undo > rev_before_undo);
    CHECK(ws.get_block(p).value() == stone_id);

    const auto snap2 = tmp.dir / "snap2";
    REQUIRE(ws.write_autosave_snapshot(snap2, snap1).ok());

    // Release session.lock cleanly before opening a fresh session on the same world
    ws_res.value().reset();

    // Open fresh session and restore snap2 -> must be stone (NOT gold, NOT orig)!
    auto ws2_res = mmep::world::WorldSession::open(tmp.dir / "w", "minecraft:overworld");
    REQUIRE(ws2_res.ok());
    auto& ws2 = *ws2_res.value();
    REQUIRE(ws2.get_block(p).value() == orig_id);
    auto rest = ws2.restore_autosave_snapshot(snap2);
    REQUIRE(rest.ok());
    REQUIRE(rest.value() >= 1);
    const auto restored_id = ws2.get_block(p).value();
    CHECK(ws2.block_interner().get(restored_id).id == "minecraft:stone");
}

TEST_CASE("Batch 11: Multi-region clipboard >512 blocks and RegionFileReader parity", "[batch11][clipboard][region]") {
    ScopedTempDirB11 tmp("giant_clip");

    mmep::world::VoxelClipboard clip;
    clip.width = 640;
    clip.height = 8;
    clip.length = 544;
    clip.palette.push_back(mmep::world::BlockState::from_canonical_key("minecraft:air"));
    clip.palette.push_back(mmep::world::BlockState::from_canonical_key("minecraft:emerald_block"));
    clip.palette.push_back(mmep::world::BlockState::from_canonical_key("minecraft:diamond_block"));
    clip.blocks.assign(static_cast<std::size_t>(clip.width) * clip.height * clip.length, 0);
    clip.blocks[clip.index(0, 0, 0)] = 1;
    clip.blocks[clip.index(320, 4, 272)] = 2;
    clip.blocks[clip.index(639, 7, 543)] = 1;

    const mmep::world::BlockPos anchor{-128, 64, -128};
    const auto wdir = tmp.dir / "struct_world";
    auto wr = mmep::world::write_clipboard_as_temp_world(clip, wdir, anchor);
    REQUIRE(wr.ok());
    CHECK(wr.value() >= 3);

    // Verify all written .mca files via RegionFileReader == read_region_chunk byte-for-byte
    const auto reg_dir = wdir / "region";
    const auto regions = mmep::world::list_region_files(reg_dir);
    REQUIRE(regions.size() >= 2);
    for (const auto& rf : regions) {
        auto keys_res = mmep::world::list_region_chunks(rf.path);
        REQUIRE(keys_res.ok());
        const auto& keys = keys_res.value();
        CHECK_FALSE(keys.empty());
        mmep::world::RegionFileReader rdr;
        REQUIRE(rdr.open(rf.path, rf.pos).ok());
        REQUIRE(rdr.is_open());
        for (const auto& k : keys) {
            auto a = rdr.read_chunk(k.local_x, k.local_z);
            auto b = mmep::world::read_region_chunk(rf.path, rf.pos, k.local_x, k.local_z);
            REQUIRE(a.ok());
            REQUIRE(b.ok());
            REQUIRE(a.value().has_value());
            REQUIRE(b.value().has_value());
            CHECK(a.value()->uncompressed_nbt == b.value()->uncompressed_nbt);
            CHECK(a.value()->compression_id == b.value()->compression_id);
        }
    }

    // Verify corner blocks read back at exact world coordinates
    auto ws_res = mmep::world::WorldSession::open(wdir, "minecraft:overworld");
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();
    CHECK(ws.block_interner().get(ws.get_block({-128, 64, -128}).value()).id == "minecraft:emerald_block");
    CHECK(ws.block_interner().get(ws.get_block({192, 68, 144}).value()).id == "minecraft:diamond_block");
    CHECK(ws.block_interner().get(ws.get_block({511, 71, 415}).value()).id == "minecraft:emerald_block");
}

TEST_CASE("Batch 11: Cutaway outer boundary faces, missing block separation, displays, and GLB separated atlas",
          "[batch11][mesher][export]") {
    ScopedTempDirB11 tmp("mesh_exp");
    mmep::world::BenchWorldOptions gen_opts{};
    gen_opts.output_dir = tmp.dir / "w";
    gen_opts.preset = "debug-grid";
    REQUIRE(mmep::world::generate_bench_world(gen_opts).ok());

    // Build minimal VFS with stone + iron_door (only used inside separated object!) + diamond_sword item
    mmep::assets::AssetVfs vfs;
    const auto stone_png = make_solid_png_b11(16, 16, 130, 130, 130, 255);
    const auto door_png = make_solid_png_b11(16, 16, 210, 210, 220, 255);
    const auto sword_png = make_solid_png_b11(16, 16, 60, 220, 220, 255);
    const std::string cube_all_json = R"({
      "elements": [{
        "from": [0, 0, 0], "to": [16, 16, 16],
        "faces": {
          "north": {"texture": "#all"}, "south": {"texture": "#all"},
          "east":  {"texture": "#all"}, "west":  {"texture": "#all"},
          "up":    {"texture": "#all"}, "down":  {"texture": "#all"}
        }
      }]
    })";
    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/models/block/cube_all.json", str_bytes_b11(cube_all_json)},
        {"assets/minecraft/models/block/stone.json",
         str_bytes_b11(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/stone"}})")},
        {"assets/minecraft/blockstates/stone.json",
         str_bytes_b11(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        {"assets/minecraft/models/block/iron_door_sep.json",
         str_bytes_b11(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/iron_door_only"}})")},
        {"assets/minecraft/blockstates/iron_door.json",
         str_bytes_b11(R"({"variants":{"":{"model":"minecraft:block/iron_door_sep"}}})")},
        {"assets/minecraft/textures/block/stone.png", stone_png},
        {"assets/minecraft/textures/block/iron_door_only.png", door_png},
        {"assets/minecraft/textures/item/diamond_sword.png", sword_png},
    });
    REQUIRE(zip_res.ok());
    REQUIRE(vfs.add_memory_zip_source(
                {"v", "v", mmep::assets::SourceLayer::VanillaBase, {}, true, 0},
                zip_res.value()).ok());

    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    auto ws_res = mmep::world::WorldSession::open(tmp.dir / "w", "minecraft:overworld");
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    // Clear a clean isolated region at y=120..126 in chunk (0,0)
    const auto air_id = mmep::world::kAirStateId;
    const auto stone_id = ws.block_interner().intern(mmep::world::BlockState::from_canonical_key("minecraft:stone"));
    const auto unknown_id = ws.block_interner().intern(mmep::world::BlockState::from_canonical_key("custommod:keybox"));
    const auto door_lo_id = ws.block_interner().intern(
        mmep::world::BlockState::from_canonical_key("minecraft:iron_door[facing=north,half=lower,hinge=left,open=false]"));
    for (int y = 118; y <= 128; ++y) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                REQUIRE(ws.set_block({x, y, z}, air_id).ok());
            }
        }
    }

    // 1) 3x3x3 stone cube at (2..4, 120..122, 2..4): inner block (3,121,3) cutaway test
    for (int y = 120; y <= 122; ++y)
        for (int z = 2; z <= 4; ++z)
            for (int x = 2; x <= 4; ++x)
                REQUIRE(ws.set_block({x, y, z}, stone_id).ok());

    mmep::mesher::MeshOptions opt_no_cut{};
    opt_no_cut.treat_outside_bounds_as_air = false;
    auto m_hollow = mmep::mesher::mesh_world_box(ws, models, textures, biomes, {3, 121, 3}, {3, 121, 3}, opt_no_cut);
    REQUIRE(m_hollow.ok());
    CHECK(m_hollow.value().stats.total_triangles == 0);

    mmep::mesher::MeshOptions opt_cut{};
    opt_cut.treat_outside_bounds_as_air = true;
    auto m_solid = mmep::mesher::mesh_world_box(ws, models, textures, biomes, {3, 121, 3}, {3, 121, 3}, opt_cut);
    REQUIRE(m_solid.ok());
    CHECK(m_solid.value().stats.total_triangles == 12); // All 6 cutaway faces emitted!

    // 2) Missing block exclusion & separation: stone at (8,121,8), unknown at (9,121,8)
    REQUIRE(ws.set_block({8, 121, 8}, stone_id).ok());
    REQUIRE(ws.set_block({9, 121, 8}, unknown_id).ok());

    mmep::mesher::MeshOptions opt_excl{};
    opt_excl.missing_block_mode = mmep::mesher::MissingBlockMode::Exclude;
    auto m_excl = mmep::mesher::mesh_world_box(ws, models, textures, biomes, {8, 121, 8}, {9, 121, 8}, opt_excl);
    REQUIRE(m_excl.ok());
    CHECK(m_excl.value().stats.total_triangles == 12); // Stone has all 6 faces (NO hole where unknown stood!)

    mmep::mesher::MeshOptions opt_sep{};
    opt_sep.missing_block_mode = mmep::mesher::MissingBlockMode::SeparateNode;
    opt_sep.highlight_missing_blocks = true;
    auto m_sep = mmep::mesher::mesh_world_box(ws, models, textures, biomes, {8, 121, 8}, {9, 121, 8}, opt_sep);
    REQUIRE(m_sep.ok());
    CHECK(m_sep.value().separated_objects.size() == 1);
    CHECK(m_sep.value().separated_objects[0].name == "MMEP_Missing_Blocks");
    std::size_t sep_tris = 0;
    for (const auto& b : m_sep.value().separated_objects[0].batches) {
        sep_tris += b.indices.size() / 3;
    }
    CHECK(sep_tris == 12);

    // 3) Separated-only texture packing in GLB (iron_door uses iron_door_only.png not present in static mesh!)
    REQUIRE(ws.set_block({12, 121, 12}, door_lo_id).ok());
    mmep::mesher::MeshOptions opt_door{};
    opt_door.animatable_split.enabled = true;
    opt_door.animatable_split.doors = true;
    auto m_door = mmep::mesher::mesh_world_box(ws, models, textures, biomes, {12, 121, 12}, {12, 121, 12}, opt_door);
    REQUIRE(m_door.ok());
    REQUIRE(m_door.value().batches.empty());
    REQUIRE(m_door.value().separated_objects.size() == 1);
    const auto glb_path = tmp.dir / "sep_only_tex.glb";
    mmep::exporter::GlbExportOptions gopts{};
    gopts.embed_textures = true;
    auto glb_res = mmep::exporter::export_mesh_to_glb(m_door.value(), textures, glb_path, gopts);
    REQUIRE(glb_res.ok());
    CHECK(glb_res.value().atlas_width > 0);
    CHECK(glb_res.value().atlas_height > 0);
    CHECK(glb_res.value().triangles_written > 0);

    // 4) block_display + Passenger item_display parsing & separated node emission
    mmep::nbt::NbtCompound disp;
    disp.set("id", mmep::nbt::NbtTag(std::string("minecraft:block_display")));
    {
        mmep::nbt::NbtList pos;
        pos.element_type = mmep::nbt::TagType::Double;
        pos.items.emplace_back(10.0);
        pos.items.emplace_back(124.0);
        pos.items.emplace_back(10.0);
        disp.set("Pos", mmep::nbt::NbtTag(std::move(pos)));
    }
    {
        mmep::nbt::NbtCompound bs;
        bs.set("Name", mmep::nbt::NbtTag(std::string("minecraft:stone")));
        disp.set("block_state", mmep::nbt::NbtTag(std::move(bs)));
    }
    {
        mmep::nbt::NbtCompound tr;
        mmep::nbt::NbtList sc;
        sc.element_type = mmep::nbt::TagType::Float;
        sc.items.emplace_back(0.5f);
        sc.items.emplace_back(0.5f);
        sc.items.emplace_back(0.5f);
        tr.set("scale", mmep::nbt::NbtTag(std::move(sc)));
        disp.set("transformation", mmep::nbt::NbtTag(std::move(tr)));
    }
    {
        mmep::nbt::NbtCompound passenger;
        passenger.set("id", mmep::nbt::NbtTag(std::string("minecraft:item_display")));
        mmep::nbt::NbtCompound it;
        it.set("id", mmep::nbt::NbtTag(std::string("minecraft:diamond_sword")));
        passenger.set("item", mmep::nbt::NbtTag(std::move(it)));
        mmep::nbt::NbtList passengers;
        passengers.element_type = mmep::nbt::TagType::Compound;
        passengers.items.emplace_back(std::move(passenger));
        disp.set("Passengers", mmep::nbt::NbtTag(std::move(passengers)));
    }
    mmep::nbt::NbtList elist;
    elist.element_type = mmep::nbt::TagType::Compound;
    elist.items.emplace_back(std::move(disp));
    const auto parsed_ents = mmep::world::parse_entities_nbt_list(elist);
    REQUIRE(parsed_ents.size() == 2);
    CHECK(parsed_ents[0].has_display_data);
    CHECK(parsed_ents[0].display_block_state.id == "minecraft:stone");
    CHECK(parsed_ents[1].id == "minecraft:item_display");
    CHECK(parsed_ents[1].has_display_data);
    CHECK(parsed_ents[1].item_id == "minecraft:diamond_sword");
}

TEST_CASE("Batch 11: 2.5D Isometric ground-plane sync and solid_fallback atlas isolation", "[batch11][render]") {
    mmep::render::Camera cam;
    cam.set_mode(mmep::render::CameraMode::Perspective);
    cam.set_position(glm::dvec3(100.0, 1400.0, 200.0));
    cam.set_yaw_pitch_deg(-90.0, -45.0);
    cam.set_mode(mmep::render::CameraMode::IsometricOrtho);
    // Must project down to ground plane (<= 160), not stay stranded 128 blocks away at Y=1318!
    CHECK(cam.iso_target().y <= 160.5);
    CHECK(cam.iso_target().y >= -32.5);

    mmep::assets::AssetVfs vfs;
    mmep::assets::TextureRegistry textures(vfs);
    mmep::render::DynamicTextureAtlas atlas(512, 512, 8);
    const auto uv_miss = atlas.ensure_texture("mmep:missing", textures);
    const auto uv_solid = atlas.ensure_texture("mmep:solid_fallback", textures);
    // solid_fallback MUST live on a separate shelf from magenta missing_checker
    CHECK(uv_solid.v0 > uv_miss.v0 + uv_miss.dv);
}

TEST_CASE("Batch 11: Honest 2000-player mega-world stress test (1.20 + 26.1+, corrupt fallback, account kinds)",
          "[batch11][stress][players]") {
    ScopedTempDirB11 tmp("mega_players_2000");
    const auto pd_legacy = tmp.dir / "playerdata";
    const auto pd_26 = tmp.dir / "players" / "data";
    const auto sr_dir = tmp.dir / "plugins" / "SkinsRestorer" / "players";
    std::filesystem::create_directories(pd_legacy);
    std::filesystem::create_directories(pd_26);
    std::filesystem::create_directories(sr_dir);

    constexpr std::uint32_t kLegacyCount = 1500;
    constexpr std::uint32_t kModern26Count = 500;
    constexpr std::uint32_t kCorruptWithOld = 8;
    constexpr std::uint32_t kCorruptNoOld = 7;

    nlohmann::json usercache = nlohmann::json::array();

    // Write 1,500 legacy playerdata/*.dat (mix of Online v4, Offline/Pirate v3, Bedrock Floodgate, and corrupt files)
    for (std::uint32_t i = 0; i < kLegacyCount; ++i) {
        std::string uuid;
        if (i % 10 == 0) {
            uuid = make_bedrock_uuid(i);
        } else if (i % 3 == 0) {
            uuid = make_test_uuid_hex(i, 3); // Offline/Pirate v3
        } else {
            uuid = make_test_uuid_hex(i, 4); // Online/License v4
        }

        const auto dat_path = pd_legacy / (uuid + ".dat");
        if (i < kCorruptWithOld) {
            // Truncated garbage .dat + valid .dat_old fallback!
            std::ofstream bad(dat_path, std::ios::binary);
            bad << "CORRUPT_NOT_NBT";
            const auto nbt = make_player_nbt(static_cast<double>(i), 64.0, -static_cast<double>(i), "Recovered_" + std::to_string(i));
            REQUIRE(write_gzip_nbt_file_b11(pd_legacy / (uuid + ".dat_old"), nbt));
        } else if (i < kCorruptWithOld + kCorruptNoOld) {
            // Unrecoverable corrupt .dat with NO .dat_old
            std::ofstream bad(dat_path, std::ios::binary);
            bad << "CORRUPT_NO_BACKUP";
        } else {
            const std::string bukkit_nm = (i % 5 == 0) ? ("BukkitPlayer_" + std::to_string(i)) : "";
            const auto nbt = make_player_nbt(static_cast<double>(i) * 2.0, 70.0, static_cast<double>(i), bukkit_nm);
            REQUIRE(write_gzip_nbt_file_b11(dat_path, nbt));
            if (i < 400 && bukkit_nm.empty()) {
                usercache.push_back({{"name", "CachedUser_" + std::to_string(i)}, {"uuid", uuid}});
            }
        }
    }

    // Write 500 MC 26.1+ players/data/*.dat
    for (std::uint32_t i = 0; i < kModern26Count; ++i) {
        const std::string uuid = make_test_uuid_hex(10000U + i, (i % 2 == 0) ? 4 : 3);
        const auto nbt = make_player_nbt(1000.0 + static_cast<double>(i), 80.0, -500.0, "Modern26_" + std::to_string(i));
        REQUIRE(write_gzip_nbt_file_b11(pd_26 / (uuid + ".dat"), nbt));
    }

    // Write 3 non-UUID junk .dat files that MUST be ignored
    for (const char* junk : {"readme.dat", "not-a-valid-uuid.dat", "12345.dat"}) {
        std::ofstream jout(pd_legacy / junk, std::ios::binary);
        jout << "junk";
    }

    // Write usercache.json
    {
        std::ofstream uout(tmp.dir / "usercache.json", std::ios::binary);
        uout << usercache.dump();
    }

    const auto t0 = std::chrono::steady_clock::now();
    const auto players = mmep::world::scan_world_players(tmp.dir);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    // Honest assertion: ALL valid players scanned (NOT silently truncated at 512!)
    const std::size_t expected_valid = (kLegacyCount - kCorruptNoOld) + kModern26Count;
    REQUIRE(players.size() == expected_valid);

    std::size_t cnt_online = 0;
    std::size_t cnt_offline = 0;
    std::size_t cnt_bedrock = 0;
    std::size_t cnt_recovered = 0;
    std::size_t cnt_modern26 = 0;
    for (const auto& p : players) {
        if (p.is_bedrock_floodgate()) ++cnt_bedrock;
        else if (p.is_offline_pirate()) ++cnt_offline;
        else if (p.is_online_license()) ++cnt_online;
        if (p.name.starts_with("Recovered_")) ++cnt_recovered;
        if (p.name.starts_with("Modern26_")) ++cnt_modern26;
    }

    CHECK(cnt_recovered == kCorruptWithOld);
    CHECK(cnt_modern26 == kModern26Count);
    CHECK(cnt_bedrock > 100);
    CHECK(cnt_offline > 500);
    CHECK(cnt_online > 800);
    CHECK(ms < 15000); // Realistic upper bound even under Debug + ASan on 2000 gzipped files
}

TEST_CASE("Batch 12: wall_sign seats flush into opaque wall with zero micro-gap & tight sign text overlay",
          "[batch12][mesher][wall_sign]") {
    const auto solid_png = make_solid_png_b11(16, 16, 140, 140, 140, 255);
    const auto sign_png  = make_solid_png_b11(64, 32, 165, 125, 75, 255);
    const auto banner_png = make_solid_png_b11(64, 64, 200, 190, 170, 255);

    auto z = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", solid_png},
        {"assets/minecraft/textures/block/oak_planks.png", solid_png},
        {"assets/minecraft/textures/entity/signs/oak.png", sign_png},
        {"assets/minecraft/textures/entity/banner_base.png", banner_png},
        {"assets/minecraft/textures/entity/banner/base.png", banner_png},
        {"assets/minecraft/blockstates/stone.json", str_bytes_b11(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        {"assets/minecraft/models/block/stone.json", str_bytes_b11(R"({
            "elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{
                "down":{"texture":"minecraft:block/stone"},"up":{"texture":"minecraft:block/stone"},
                "north":{"texture":"minecraft:block/stone"},"south":{"texture":"minecraft:block/stone"},
                "west":{"texture":"minecraft:block/stone"},"east":{"texture":"minecraft:block/stone"}}}]
        })")},
        {"assets/minecraft/blockstates/oak_wall_sign.json", str_bytes_b11(R"({"variants":{"":{"model":"minecraft:block/oak_sign"}}})")},
        {"assets/minecraft/models/block/oak_sign.json", str_bytes_b11(R"({"textures":{"particle":"minecraft:block/oak_planks"}})")},
        {"assets/minecraft/blockstates/white_wall_banner.json", str_bytes_b11(R"({"variants":{"":{"model":"minecraft:block/oak_sign"}}})")},
    });
    REQUIRE(z.ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"v", "V", mmep::assets::SourceLayer::VanillaBase, {}, true, 0}, z.value()).ok());
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    mmep::world::BlockStateInterner b_int;
    mmep::world::BiomeInterner bm_int;
    auto chunk = std::make_shared<mmep::world::ChunkData>();
    chunk->pos = {0, 0};

    const auto stone_sid = b_int.intern(mmep::world::BlockState{"minecraft:stone", {}, {}});
    // Central opaque stone pillar at (4, 64, 4) with 4 wall signs on all 4 cardinal faces!
    chunk->set_block(4, 64, 4, stone_sid);
    chunk->set_block(4, 64, 3, b_int.intern(mmep::world::BlockState{"minecraft:oak_wall_sign", {{"facing", "north"}}, {}}));
    chunk->set_block(5, 64, 4, b_int.intern(mmep::world::BlockState{"minecraft:oak_wall_sign", {{"facing", "east"}}, {}}));
    chunk->set_block(4, 64, 5, b_int.intern(mmep::world::BlockState{"minecraft:oak_wall_sign", {{"facing", "south"}}, {}}));
    chunk->set_block(3, 64, 4, b_int.intern(mmep::world::BlockState{"minecraft:oak_wall_sign", {{"facing", "west"}}, {}}));

    // Floating wall_sign at (10, 64, 4) with air behind it (must keep all 6 faces = 12 tris, flush at z=1.0)
    chunk->set_block(10, 64, 4, b_int.intern(mmep::world::BlockState{"minecraft:oak_wall_sign", {{"facing", "north"}}, {}}));

    // Wall banner attached to stone at (12, 64, 5), facing north at (12, 64, 4)
    chunk->set_block(12, 64, 5, stone_sid);
    chunk->set_block(12, 64, 4, b_int.intern(mmep::world::BlockState{"minecraft:white_wall_banner", {{"facing", "north"}}, {}}));

    // Sign text block entity on the north-facing wall_sign at (4, 64, 3)
    mmep::nbt::NbtCompound sign_be;
    sign_be.set("id", mmep::nbt::NbtTag(std::string("minecraft:sign")));
    sign_be.set("x", mmep::nbt::NbtTag(std::int32_t{4}));
    sign_be.set("y", mmep::nbt::NbtTag(std::int32_t{64}));
    sign_be.set("z", mmep::nbt::NbtTag(std::int32_t{3}));
    sign_be.set("Text1", mmep::nbt::NbtTag(std::string(R"({"text":"HELLO"})")));
    mmep::nbt::NamedTag be_root{"", mmep::nbt::NbtTag(std::move(sign_be))};
    auto be_bytes = mmep::nbt::serialize_nbt(be_root);
    REQUIRE(be_bytes.ok());
    chunk->block_entities.push_back({{4, 64, 3}, "minecraft:sign", be_bytes.value()});

    mmep::mesher::ChunkGridSnapshot snap{};
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks[{0, 0}] = chunk;

    // 1. Check all 4 opaque-backed wall_signs: each has hidden back face culled (10 tris for board) and
    //    extends slightly past the wall plane (zero micro-gap!) with exact cardinal coordinates.
    struct Case {
        mmep::world::BlockPos pos;
        int axis;      // 0=X, 2=Z
        float expected_back;
    };
    const Case cases[4] = {
        {{4, 64, 3}, 2, 16.02f / 16.0f},         // facing=north -> back at +Z (1.00125)
        {{5, 64, 4}, 0, 1.0f - 16.02f / 16.0f},  // facing=east  -> back at -X (-0.00125)
        {{4, 64, 5}, 2, 1.0f - 16.02f / 16.0f},  // facing=south -> back at -Z (-0.00125)
        {{3, 64, 4}, 0, 16.02f / 16.0f},         // facing=west  -> back at +X (1.00125)
    };
    for (const auto& tc : cases) {
        auto res = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, tc.pos, tc.pos);
        REQUIRE(res.ok());
        std::size_t board_tris = 0;
        float ext = (tc.expected_back > 0.5f) ? -1e9f : 1e9f;
        float text_z = 1e9f;
        for (const auto& b : res.value().batches) {
            const auto& tid = res.value().texture_ids[b.texture_index];
            if (tid == "minecraft:entity/signs/oak") {
                board_tris += b.indices.size() / 3;
                for (const auto& v : b.vertices) {
                    ext = (tc.expected_back > 0.5f) ? std::max(ext, v.pos[static_cast<std::size_t>(tc.axis)])
                                                    : std::min(ext, v.pos[static_cast<std::size_t>(tc.axis)]);
                }
            } else if (tid.find("mmep:signtext/") != std::string::npos) {
                for (const auto& v : b.vertices) {
                    text_z = std::min(text_z, v.pos[2]);
                }
            }
        }
        CHECK(board_tris == 10); // 5 faces (hidden coplanar wall back face culled)
        CHECK(std::fabs(ext - tc.expected_back) < 1e-5f);
        if (tc.pos == mmep::world::BlockPos{4, 64, 3}) {
            // Text quad must sit tightly within 0.05 px of board front (14.67/16 = 0.916875)
            const float gap_px = (14.67f / 16.0f - text_z) * 16.0f;
            CHECK(gap_px > 0.01f);
            CHECK(gap_px <= 0.05f);
        }
    }

    // 2. Floating wall_sign (air behind): keeps all 6 faces (12 tris) & sits exact at z=1.0
    auto float_res = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {10, 64, 4}, {10, 64, 4});
    REQUIRE(float_res.ok());
    CHECK(float_res.value().stats.total_triangles == 12);
    float float_max_z = -1e9f;
    for (const auto& b : float_res.value().batches) {
        for (const auto& v : b.vertices) float_max_z = std::max(float_max_z, v.pos[2]);
    }
    CHECK(std::fabs(float_max_z - 1.0f) < 1e-5f);

    // 3. Wall banner crossbar must sit flush at z=1.0 (zero 0.83px gap from wall!)
    auto ban_res = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {12, 64, 4}, {12, 64, 4});
    REQUIRE(ban_res.ok());
    float ban_max_z = -1e9f;
    for (const auto& b : ban_res.value().batches) {
        for (const auto& v : b.vertices) ban_max_z = std::max(ban_max_z, v.pos[2]);
    }
    CHECK(std::fabs(ban_max_z - 1.0f) < 1e-3f);
}

TEST_CASE("Batch 12: Distant LOD seals chunk-border slope seams, world_min_y floor & empty neighbor chunks",
          "[batch12][mesher][lod]") {
    const auto stone_png = make_solid_png_b11(16, 16, 128, 128, 128, 255);
    auto z = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", stone_png},
        {"assets/minecraft/blockstates/stone.json", str_bytes_b11(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        {"assets/minecraft/models/block/stone.json", str_bytes_b11(R"({
            "elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"up":{"texture":"minecraft:block/stone"}}}]
        })")},
    });
    REQUIRE(z.ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"v", "V", mmep::assets::SourceLayer::VanillaBase, {}, true, 0}, z.value()).ok());
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    mmep::world::BlockStateInterner b_int;
    mmep::world::BiomeInterner bm_int;
    const auto stone_sid = b_int.intern(mmep::world::BlockState{"minecraft:stone", {}, {}});

    // Scenario A: Superflat at world_min_y = -64 (terrain y=-64..-56) bordering an EMPTY neighbor chunk at (1,0)
    // and a sloped neighbor chunk at (-1,0) where corner (0,0) is high (y=-54) but rest of border cell dips to y=-61!
    auto c0 = std::make_shared<mmep::world::ChunkData>();
    c0->pos = {0, 0};
    auto c_empty = std::make_shared<mmep::world::ChunkData>();
    c_empty->pos = {1, 0}; // Exists in snapshot, completely empty (air)
    auto c_slope = std::make_shared<mmep::world::ChunkData>();
    c_slope->pos = {-1, 0};

    for (int z_i = 0; z_i < 16; ++z_i) {
        for (int x_i = 0; x_i < 16; ++x_i) {
            for (int y = -64; y <= -56; ++y) {
                c0->set_block(x_i, y, z_i, stone_sid);
            }
            // In c_slope, base is y=-61, except corner (12, z=0,4,8,12) spikes up to -54 (would fool single-corner sampling!)
            for (int y = -64; y <= -61; ++y) {
                c_slope->set_block(x_i, y, z_i, stone_sid);
            }
        }
    }
    for (int z_i = 0; z_i < 16; z_i += 4) {
        for (int y = -60; y <= -54; ++y) {
            c_slope->set_block(12, y, z_i, stone_sid);
        }
    }

    mmep::mesher::ChunkGridSnapshot snap{};
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks[{0, 0}] = c0;
    snap.chunks[{1, 0}] = c_empty;
    snap.chunks[{-1, 0}] = c_slope;

    mmep::mesher::MeshOptions opts{};
    opts.world_min_y = -64;
    auto lod_res = mmep::mesher::mesh_snapshot_chunk_lod(snap, models, textures, biomes, {0, 0}, 4, -64, 319, opts);
    REQUIRE(lod_res.ok());

    float east_skirt_min_y = 1e9f;
    float west_skirt_min_y = 1e9f;
    for (const auto& b : lod_res.value().batches) {
        for (const auto& v : b.vertices) {
            // East chunk boundary (x == 16) faces empty neighbor chunk -> must drop all the way to world_min_y (-64)!
            if (v.normal[0] > 0.9f && std::fabs(v.pos[0] - 16.0f) < 1e-3f) {
                east_skirt_min_y = std::min(east_skirt_min_y, v.pos[1]);
            }
            // West chunk boundary (x == 0) faces sloped chunk (min_y = -61, despite corner spike at -54) -> must seal to -61!
            if (v.normal[0] < -0.9f && std::fabs(v.pos[0] - 0.0f) < 1e-3f) {
                west_skirt_min_y = std::min(west_skirt_min_y, v.pos[1]);
            }
        }
    }
    CHECK(std::fabs(east_skirt_min_y - (-64.0f)) < 1e-3f);
    CHECK(std::fabs(west_skirt_min_y - (-61.0f)) < 1e-3f);

    // Scenario B: Pre-1.18 world (world_min_y = 0) with single layer right at y=0 bordering empty chunk
    auto c_pre = std::make_shared<mmep::world::ChunkData>();
    c_pre->pos = {5, 0};
    for (int z_i = 0; z_i < 16; ++z_i) {
        for (int x_i = 0; x_i < 16; ++x_i) {
            c_pre->set_block(x_i, 0, z_i, stone_sid);
        }
    }
    snap.chunks[{5, 0}] = c_pre;
    mmep::mesher::MeshOptions pre_opts{};
    pre_opts.world_min_y = 0;
    auto pre_lod = mmep::mesher::mesh_snapshot_chunk_lod(snap, models, textures, biomes, {5, 0}, 4, -64, 255, pre_opts);
    REQUIRE(pre_lod.ok());
    float pre_min_y = 1e9f;
    float pre_max_y = -1e9f;
    for (const auto& b : pre_lod.value().batches) {
        for (const auto& v : b.vertices) {
            pre_min_y = std::min(pre_min_y, v.pos[1]);
            pre_max_y = std::max(pre_max_y, v.pos[1]);
        }
    }
    // Must stay strictly in [0.0 .. 1.0], never leaking skirts into negative Y below pre-1.18 world_min_y=0!
    CHECK(std::fabs(pre_min_y - 0.0f) < 1e-3f);
    CHECK(std::fabs(pre_max_y - 1.0f) < 1e-3f);
}
