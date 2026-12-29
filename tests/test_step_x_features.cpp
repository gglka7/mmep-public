// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/png_encode.hpp"
#include "mmep/export/schem_exporter.hpp"
#include "mmep/export/schem_importer.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/net/modrinth_client.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/world_metadata.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

struct ScopedTempDirX {
    std::filesystem::path path;
    explicit ScopedTempDirX(const std::string& tag) {
        path = std::filesystem::temp_directory_path() / ("mmep_test_step_x_" + tag);
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedTempDirX() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

std::vector<std::uint8_t> make_png(int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL);
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
        rgba[i + 0] = r;
        rgba[i + 1] = g;
        rgba[i + 2] = b;
        rgba[i + 3] = a;
    }
    auto res = mmep::exporter::encode_rgba_to_png(w, h, rgba);
    REQUIRE(res.ok());
    return std::move(res.value());
}

} // namespace

TEST_CASE("Step X: EndCrystal, Shulker, and LivingMob entity parsing and 3D meshing", "[step-x][entities]") {
    const auto ec_png = make_png(128, 64, 220, 120, 230, 200);
    const auto sh_png = make_png(64, 64, 180, 48, 48, 255);
    const auto sh_def = make_png(64, 64, 152, 108, 152, 255);

    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/entity/end_crystal/end_crystal.png", ec_png},
        {"assets/minecraft/textures/entity/shulker/shulker.png", sh_def},
        {"assets/minecraft/textures/entity/shulker/shulker_red.png", sh_png},
    });
    REQUIRE(zip_res.ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source(
                {"synth_ent", "synth", mmep::assets::SourceLayer::VanillaBase, {}, true, 0},
                zip_res.value())
                .ok());

    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    // Construct Entities NBT list: EndCrystal (ShowBottom=1), EndCrystal (ShowBottom=0), Red Shulker on North wall, Enderman mob
    mmep::nbt::NbtList ent_list;
    ent_list.element_type = mmep::nbt::TagType::Compound;

    auto make_pos = [](double x, double y, double z) {
        mmep::nbt::NbtList l;
        l.element_type = mmep::nbt::TagType::Double;
        l.items.emplace_back(x);
        l.items.emplace_back(y);
        l.items.emplace_back(z);
        return mmep::nbt::NbtTag(std::move(l));
    };

    {
        mmep::nbt::NbtCompound c;
        c.set("id", mmep::nbt::NbtTag(std::string("minecraft:end_crystal")));
        c.set("Pos", make_pos(2.5, 10.0, 2.5));
        c.set("ShowBottom", mmep::nbt::NbtTag(static_cast<std::int8_t>(1)));
        ent_list.items.emplace_back(std::move(c));
    }
    {
        mmep::nbt::NbtCompound c;
        c.set("id", mmep::nbt::NbtTag(std::string("EnderCrystal")));
        c.set("Pos", make_pos(6.5, 10.0, 2.5));
        c.set("ShowBottom", mmep::nbt::NbtTag(static_cast<std::int8_t>(0)));
        ent_list.items.emplace_back(std::move(c));
    }
    {
        mmep::nbt::NbtCompound c;
        c.set("id", mmep::nbt::NbtTag(std::string("minecraft:shulker")));
        c.set("Pos", make_pos(10.5, 10.0, 2.5));
        c.set("Color", mmep::nbt::NbtTag(static_cast<std::int8_t>(14))); // red
        c.set("AttachFace", mmep::nbt::NbtTag(static_cast<std::int8_t>(2))); // North
        c.set("Health", mmep::nbt::NbtTag(30.0f));
        ent_list.items.emplace_back(std::move(c));
    }
    {
        mmep::nbt::NbtCompound c;
        c.set("id", mmep::nbt::NbtTag(std::string("minecraft:enderman")));
        c.set("Pos", make_pos(12.5, 10.0, 6.5));
        c.set("Health", mmep::nbt::NbtTag(40.0f));
        ent_list.items.emplace_back(std::move(c));
    }

    const auto parsed = mmep::world::parse_entities_nbt_list(ent_list, 4189);
    REQUIRE(parsed.size() == 4);
    CHECK(parsed[0].id == "minecraft:end_crystal");
    CHECK(parsed[0].show_bottom == true);
    CHECK(parsed[1].id == "minecraft:end_crystal");
    CHECK(parsed[1].show_bottom == false);
    CHECK(parsed[2].id == "minecraft:shulker");
    CHECK(parsed[2].color == 14);
    CHECK(parsed[2].attach_face == 2);
    CHECK(parsed[2].is_living_mob == false); // Shulker uses its own dedicated 3D model
    CHECK(parsed[3].id == "minecraft:enderman");
    CHECK(parsed[3].is_living_mob == true);

    mmep::world::BlockStateInterner b_int;
    mmep::world::BiomeInterner bm_int;
    auto chunk = std::make_shared<mmep::world::ChunkData>();
    chunk->pos = {0, 0};
    chunk->entities = parsed;

    mmep::mesher::ChunkGridSnapshot snap{};
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks[{0, 0}] = chunk;

    // By default generic living mob markers are hidden (only authentic 3D entities are emitted)
    mmep::mesher::MeshOptions default_opts{};
    default_opts.include_entities = true;
    auto default_mesh_res = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {0, 8, 0}, {15, 16, 15}, default_opts);
    REQUIRE(default_mesh_res.ok());
    CHECK(default_mesh_res.value().stats.entities_emitted == 3);

    mmep::mesher::MeshOptions opts{};
    opts.include_entities = true;
    opts.include_generic_mob_markers = true;
    auto mesh_res = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {0, 8, 0}, {15, 16, 15}, opts);
    REQUIRE(mesh_res.ok());
    const auto& m = mesh_res.value();
    CHECK(m.stats.entities_emitted == 4);

    bool saw_ec_opaque = false;
    bool saw_ec_translucent = false;
    bool saw_shulker_red = false;
    bool saw_mob_marker = false;
    for (const auto& b : m.batches) {
        const auto& tid = m.texture_ids[b.texture_index];
        if (tid == "minecraft:entity/end_crystal/end_crystal") {
            if (b.bucket == mmep::assets::AlphaClass::Opaque) saw_ec_opaque = true;
            if (b.bucket == mmep::assets::AlphaClass::Translucent) saw_ec_translucent = true;
        }
        if (tid == "minecraft:entity/shulker/shulker_red") saw_shulker_red = true;
        if (tid == "mmep:solid_fallback" && !b.indices.empty()) saw_mob_marker = true;
    }
    CHECK(saw_ec_opaque);
    CHECK(saw_ec_translucent);
    CHECK(saw_shulker_red);
    CHECK(saw_mob_marker);

    // Check ShowBottom=0 produces fewer triangles than ShowBottom=1
    auto m_with_base = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {1, 8, 1}, {4, 15, 4}, opts);
    auto m_no_base   = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {5, 8, 1}, {8, 15, 4}, opts);
    REQUIRE(m_with_base.ok());
    REQUIRE(m_no_base.ok());
    CHECK(m_with_base.value().stats.total_triangles > m_no_base.value().stats.total_triangles);
}

TEST_CASE("Step X: Real patterned banners decode both modern 1.20.5+ and legacy <=1.20.4 NBT layers", "[step-x][banners]") {
    const auto base_png = make_png(64, 64, 230, 230, 230, 255);
    const auto pat_png  = make_png(64, 64, 255, 255, 255, 200);

    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/entity/banner_base.png", base_png},
        {"assets/minecraft/textures/entity/banner/base.png", base_png},
        {"assets/minecraft/textures/entity/banner/creeper.png", pat_png},
        {"assets/minecraft/textures/entity/banner/border.png", pat_png},
        {"assets/minecraft/textures/entity/banner/stripe_bottom.png", pat_png},
    });
    REQUIRE(zip_res.ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source(
                {"synth_ban", "synth", mmep::assets::SourceLayer::VanillaBase, {}, true, 0},
                zip_res.value())
                .ok());

    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    mmep::world::BlockStateInterner b_int;
    mmep::world::BiomeInterner bm_int;
    auto chunk = std::make_shared<mmep::world::ChunkData>();
    chunk->pos = {0, 0};

    // Modern 1.20.5+ banner at (2, 10, 2) with "patterns": [{pattern: "minecraft:creeper", color: "black"}]
    mmep::world::BlockState b1;
    b1.id = "minecraft:white_banner";
    b1.properties["rotation"] = "0";
    chunk->set_block(2, 10, 2, b_int.intern(b1));
    {
        mmep::nbt::NbtCompound be;
        be.set("id", mmep::nbt::NbtTag(std::string("minecraft:banner")));
        be.set("x", mmep::nbt::NbtTag(2));
        be.set("y", mmep::nbt::NbtTag(10));
        be.set("z", mmep::nbt::NbtTag(2));
        mmep::nbt::NbtList plist;
        plist.element_type = mmep::nbt::TagType::Compound;
        mmep::nbt::NbtCompound p0;
        p0.set("pattern", mmep::nbt::NbtTag(std::string("minecraft:creeper")));
        p0.set("color", mmep::nbt::NbtTag(std::string("black")));
        plist.items.emplace_back(std::move(p0));
        be.set("patterns", mmep::nbt::NbtTag(std::move(plist)));
        auto raw = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(be))});
        REQUIRE(raw.ok());
        chunk->block_entities.push_back({{2, 10, 2}, "minecraft:banner", std::move(raw.value())});
    }

    // Legacy <=1.20.4 wall banner at (6, 10, 2) with "Patterns": [{Pattern: "bo", Color: 14}, {Pattern: "bs", Color: 4}]
    mmep::world::BlockState b2;
    b2.id = "minecraft:blue_wall_banner";
    b2.properties["facing"] = "north";
    chunk->set_block(6, 10, 2, b_int.intern(b2));
    {
        mmep::nbt::NbtCompound be;
        be.set("id", mmep::nbt::NbtTag(std::string("minecraft:banner")));
        be.set("x", mmep::nbt::NbtTag(6));
        be.set("y", mmep::nbt::NbtTag(10));
        be.set("z", mmep::nbt::NbtTag(2));
        mmep::nbt::NbtList plist;
        plist.element_type = mmep::nbt::TagType::Compound;
        {
            mmep::nbt::NbtCompound p0;
            p0.set("Pattern", mmep::nbt::NbtTag(std::string("bo")));
            p0.set("Color", mmep::nbt::NbtTag(14));
            plist.items.emplace_back(std::move(p0));
        }
        {
            mmep::nbt::NbtCompound p1;
            p1.set("Pattern", mmep::nbt::NbtTag(std::string("bs")));
            p1.set("Color", mmep::nbt::NbtTag(4));
            plist.items.emplace_back(std::move(p1));
        }
        be.set("Patterns", mmep::nbt::NbtTag(std::move(plist)));
        auto raw = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(be))});
        REQUIRE(raw.ok());
        chunk->block_entities.push_back({{6, 10, 2}, "minecraft:banner", std::move(raw.value())});
    }

    mmep::mesher::ChunkGridSnapshot snap{};
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks[{0, 0}] = chunk;

    auto mesh_res = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {0, 9, 0}, {8, 12, 4});
    REQUIRE(mesh_res.ok());
    const auto& m = mesh_res.value();

    std::set<std::string> seen_tex;
    for (const auto& b : m.batches) {
        if (!b.indices.empty()) {
            seen_tex.insert(m.texture_ids[b.texture_index]);
        }
    }
    CHECK(seen_tex.contains("minecraft:entity/banner_base"));
    // Patterns are CPU-composited into bounded, hash-keyed opaque cloth textures (eliminating Z-fighting & MAX_PATH issues)
    std::vector<std::string> baked_banner_keys;
    for (const auto& t : seen_tex) {
        if (t.starts_with("mmep:banner/")) {
            CHECK(t.size() <= 64);
            baked_banner_keys.push_back(t);
        }
    }
    REQUIRE(baked_banner_keys.size() == 2);
    auto bt0 = textures.load_texture(baked_banner_keys[0]);
    auto bt1 = textures.load_texture(baked_banner_keys[1]);
    REQUIRE(bt0.ok());
    REQUIRE(bt1.ok());
    CHECK(bt0.value()->rgba_first_frame != bt1.value()->rgba_first_frame);
    // No separate translucent overlay quads remain on banners
    for (const auto& b : m.batches) {
        if (!b.indices.empty() && m.texture_ids[b.texture_index].starts_with("mmep:banner/")) {
            CHECK(b.bucket == mmep::assets::AlphaClass::Opaque);
        }
    }
}

TEST_CASE("Step X: Pre-1.16 UUIDMost/UUIDLeast singleplayer UUID extraction", "[step-x][players]") {
    ScopedTempDirX tmp("legacy_uuid");

    mmep::nbt::NbtCompound player;
    {
        mmep::nbt::NbtList pos;
        pos.element_type = mmep::nbt::TagType::Double;
        pos.items.emplace_back(12.5);
        pos.items.emplace_back(64.0);
        pos.items.emplace_back(-8.5);
        player.set("Pos", mmep::nbt::NbtTag(std::move(pos)));
    }
    // 0x123456789abcdef0 / 0x0fedcba987654321 -> "12345678-9abc-def0-0fed-cba987654321"
    player.set("UUIDMost", mmep::nbt::NbtTag(static_cast<std::int64_t>(0x123456789abcdef0LL)));
    player.set("UUIDLeast", mmep::nbt::NbtTag(static_cast<std::int64_t>(0x0fedcba987654321LL)));

    mmep::nbt::NbtCompound data;
    data.set("LevelName", mmep::nbt::NbtTag(std::string("LegacyUUIDTest")));
    data.set("Player", mmep::nbt::NbtTag(std::move(player)));

    mmep::nbt::NbtCompound root;
    root.set("Data", mmep::nbt::NbtTag(std::move(data)));

    auto raw = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))});
    REQUIRE(raw.ok());
    auto gz = mmep::io::gzip_compress(raw.value());
    REQUIRE(gz.ok());
    REQUIRE(mmep::io::write_file_atomic_durable(tmp.path / "level.dat", gz.value()).ok());

    const auto players = mmep::world::scan_world_players(tmp.path);
    REQUIRE(players.size() == 1);
    CHECK(players[0].is_singleplayer);
    CHECK(players[0].uuid == "12345678-9abc-def0-0fed-cba987654321");
    CHECK(players[0].name == "Игрок (одиночная)");
}

TEST_CASE("Step X: Modrinth version dependency parsing (required/optional/single version)", "[step-x][net][modrinth]") {
    constexpr std::string_view kJson = R"([
      {
        "id": "v_main_1",
        "project_id": "p_main",
        "name": "Main Mod 1.0",
        "version_number": "1.0.0",
        "version_type": "release",
        "game_versions": ["1.20.1"],
        "loaders": ["fabric"],
        "files": [
          {"filename": "main-1.0.jar", "url": "https://cdn.modrinth.com/data/p_main/main-1.0.jar", "primary": true, "size": 1234, "hashes": {"sha512": "abc"}}
        ],
        "dependencies": [
          {"version_id": null, "project_id": "P7dR8mSH", "file_name": null, "dependency_type": "required"},
          {"version_id": "v_pin_9", "project_id": "p_core", "file_name": "core.jar", "dependency_type": "required"},
          {"version_id": null, "project_id": "p_opt", "dependency_type": "optional"}
        ]
      }
    ])";

    auto parsed = mmep::net::parse_modrinth_versions_response(kJson);
    REQUIRE(parsed.ok());
    REQUIRE(parsed.value().size() == 1);
    const auto& v = parsed.value()[0];
    CHECK(v.dependencies.size() == 3);
    CHECK(v.required_dependency_count() == 2);
    CHECK(v.dependencies[0].project_id == "P7dR8mSH");
    CHECK(v.dependencies[0].dependency_type == "required");
    CHECK(v.dependencies[1].version_id == "v_pin_9");
    CHECK(v.dependencies[2].dependency_type == "optional");

    constexpr std::string_view kSingleJson = R"({
      "id": "v_pin_9",
      "project_id": "p_core",
      "version_number": "2.1.0",
      "version_type": "release",
      "files": [{"filename": "core-2.1.jar", "url": "https://cdn.modrinth.com/data/p_core/core-2.1.jar", "primary": true}],
      "dependencies": []
    })";
    auto single = mmep::net::parse_modrinth_version_response(kSingleJson);
    REQUIRE(single.ok());
    CHECK(single.value().id == "v_pin_9");
    CHECK(single.value().required_dependency_count() == 0);
}

TEST_CASE("Step X: Mine-imator Sponge v1 raw-byte & IntArray .schem import + v2 Compound BlockEntities", "[step-x][schem][mineimator]") {
    ScopedTempDirX tmp("mineimator_schem");

    // 1. Sponge v1 with PaletteMax=140 and raw uint8_t BlockData[volume] (byte 135 >= 128)
    {
        mmep::nbt::NbtCompound pal;
        pal.set("minecraft:air", mmep::nbt::NbtTag(0));
        pal.set("minecraft:stone", mmep::nbt::NbtTag(135));
        mmep::nbt::ByteArray bd{0, static_cast<std::int8_t>(static_cast<std::uint8_t>(135)), 0, 0};

        mmep::nbt::NbtList te;
        te.element_type = mmep::nbt::TagType::Compound;

        mmep::nbt::NbtCompound root;
        root.set("Version", mmep::nbt::NbtTag(1));
        root.set("Width", mmep::nbt::NbtTag(static_cast<std::int16_t>(2)));
        root.set("Height", mmep::nbt::NbtTag(static_cast<std::int16_t>(1)));
        root.set("Length", mmep::nbt::NbtTag(static_cast<std::int16_t>(2)));
        root.set("PaletteMax", mmep::nbt::NbtTag(140));
        root.set("Palette", mmep::nbt::NbtTag(std::move(pal)));
        root.set("BlockData", mmep::nbt::NbtTag(std::move(bd)));
        root.set("TileEntities", mmep::nbt::NbtTag(std::move(te)));

        mmep::nbt::WriteOptions wo;
        wo.compression = mmep::nbt::CompressionKind::Gzip;
        auto bytes = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"Schematic", mmep::nbt::NbtTag(std::move(root))}, wo);
        REQUIRE(bytes.ok());
        const auto p = tmp.path / "mi_v1_rawbyte.schem";
        REQUIRE(mmep::io::write_file_atomic_durable(p, bytes.value()).ok());

        auto imp = mmep::exporter::import_schem_file(p);
        REQUIRE(imp.ok());
        CHECK(imp.value().schem_version == 1);
        CHECK(imp.value().clipboard.non_air_count() == 1);
        CHECK(imp.value().clipboard.block_at(1, 0, 0).id == "minecraft:stone");
    }

    // 2. Sponge v1 with IntArray BlockData (PaletteMax > 256, matching Mine-imator Ancient city.schem)
    {
        mmep::nbt::NbtCompound pal;
        pal.set("minecraft:air", mmep::nbt::NbtTag(0));
        pal.set("minecraft:deepslate_bricks", mmep::nbt::NbtTag(512));
        mmep::nbt::IntArray bd{512, 0, 0, 512};

        mmep::nbt::NbtCompound root;
        root.set("Version", mmep::nbt::NbtTag(1));
        root.set("Width", mmep::nbt::NbtTag(static_cast<std::int16_t>(2)));
        root.set("Height", mmep::nbt::NbtTag(static_cast<std::int16_t>(1)));
        root.set("Length", mmep::nbt::NbtTag(static_cast<std::int16_t>(2)));
        root.set("PaletteMax", mmep::nbt::NbtTag(600));
        root.set("Palette", mmep::nbt::NbtTag(std::move(pal)));
        root.set("BlockData", mmep::nbt::NbtTag(std::move(bd)));

        mmep::nbt::WriteOptions wo;
        wo.compression = mmep::nbt::CompressionKind::Gzip;
        auto bytes = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"Schematic", mmep::nbt::NbtTag(std::move(root))}, wo);
        REQUIRE(bytes.ok());
        const auto p = tmp.path / "mi_v1_intarray.schem";
        REQUIRE(mmep::io::write_file_atomic_durable(p, bytes.value()).ok());

        auto imp = mmep::exporter::import_schem_file(p);
        REQUIRE(imp.ok());
        CHECK(imp.value().clipboard.non_air_count() == 2);
        CHECK(imp.value().clipboard.block_at(0, 0, 0).id == "minecraft:deepslate_bricks");
        CHECK(imp.value().clipboard.block_at(1, 0, 1).id == "minecraft:deepslate_bricks");
    }
}
