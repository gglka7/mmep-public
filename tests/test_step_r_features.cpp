// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/render/texture_atlas.hpp"
#include "mmep/render/voxel_raycast.hpp"
#include "mmep/world/clipboard.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/world_generator.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

std::filesystem::path make_temp_dir(const std::string& tag) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::temp_directory_path() /
                     ("mmep_test_stepr_" + tag + "_" + std::to_string(stamp));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

void write_solid_png(
    const std::filesystem::path& path,
    int w,
    int h,
    std::uint8_t r,
    std::uint8_t g,
    std::uint8_t b,
    std::uint8_t a = 255) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL);
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
        rgba[i + 0] = r;
        rgba[i + 1] = g;
        rgba[i + 2] = b;
        rgba[i + 3] = a;
    }
    const std::string utf8 = mmep::io::path_to_utf8(path);
    const int ok = stbi_write_png(utf8.c_str(), w, h, 4, rgba.data(), w * 4);
    REQUIRE(ok != 0);
}

mmep::world::ChunkData make_single_chunk(
    mmep::world::ChunkPos cp,
    mmep::world::BiomeInterner& bm_int) {
    mmep::world::ChunkData c{};
    c.pos = cp;
    c.y_pos = 0;
    c.data_version = 4189;
    c.storage_format = mmep::world::ChunkStorageFormat::Modern118Plus;
    c.status = "minecraft:full";
    c.fill_biome_local_box(0, 15, 0, 127, 0, 15, bm_int.intern("minecraft:plains"));
    return c;
}

std::size_t count_mesh_triangles(const mmep::mesher::MeshResult& m) {
    std::size_t tris = 0;
    for (const auto& b : m.batches) {
        tris += b.indices.size() / 3;
    }
    return tris;
}

bool mesh_has_texture(const mmep::mesher::MeshResult& m, std::string_view tex_id) {
    return std::find(m.texture_ids.begin(), m.texture_ids.end(), tex_id) != m.texture_ids.end();
}

} // namespace

TEST_CASE("Step R: Barrier Cutout meshing respects show_barrier_blocks flag", "[mesher][stepr]") {
    using namespace mmep::assets;
    using namespace mmep::mesher;
    using namespace mmep::world;

    AssetVfs vfs;
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    BlockStateInterner b_int;
    BiomeInterner bm_int;
    ChunkData chunk = make_single_chunk({0, 0}, bm_int);
    chunk.set_block(4, 64, 4, b_int.intern_simple("minecraft:barrier"));

    ChunkGridSnapshot snap;
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks.emplace(ChunkPos{0, 0}, std::make_shared<const ChunkData>(chunk));

    MeshOptions opt_on{};
    opt_on.show_barrier_blocks = true;
    const auto mesh_on = mesh_snapshot_box(snap, models, textures, biomes, {0, 60, 0}, {8, 68, 8}, opt_on);
    REQUIRE(mesh_on.ok());
    REQUIRE(count_mesh_triangles(mesh_on.value()) >= 12);
    REQUIRE(mesh_has_texture(mesh_on.value(), "mmep:barrier_fallback"));
    bool has_cutout = false;
    for (const auto& b : mesh_on.value().batches) {
        if (b.bucket == AlphaClass::Cutout && !b.indices.empty()) {
            has_cutout = true;
        }
    }
    REQUIRE(has_cutout);

    MeshOptions opt_off = opt_on;
    opt_off.show_barrier_blocks = false;
    const auto mesh_off = mesh_snapshot_box(snap, models, textures, biomes, {0, 60, 0}, {8, 68, 8}, opt_off);
    REQUIRE(mesh_off.ok());
    REQUIRE(count_mesh_triangles(mesh_off.value()) == 0);
}

TEST_CASE("Step R: Entity-textured chests, copper golems (4 poses), and player/mob heads", "[mesher][stepr]") {
    using namespace mmep::assets;
    using namespace mmep::mesher;
    using namespace mmep::world;

    const auto pack_dir = make_temp_dir("entity_pack");
    const auto tex_root = pack_dir / "assets" / "minecraft" / "textures" / "entity";
    write_solid_png(tex_root / "chest" / "normal.png", 64, 64, 170, 120, 50);
    write_solid_png(tex_root / "chest" / "normal_left.png", 64, 64, 172, 122, 52);
    write_solid_png(tex_root / "chest" / "normal_right.png", 64, 64, 168, 118, 48);
    write_solid_png(tex_root / "chest" / "trapped.png", 64, 64, 190, 90, 45);
    write_solid_png(tex_root / "chest" / "ender.png", 64, 64, 28, 46, 52);
    write_solid_png(tex_root / "chest" / "copper.png", 64, 64, 198, 108, 76);
    write_solid_png(tex_root / "chest" / "copper_oxidized.png", 64, 64, 82, 162, 132);
    write_solid_png(tex_root / "copper_golem" / "copper_golem.png", 64, 64, 200, 110, 74);
    write_solid_png(tex_root / "copper_golem" / "copper_golem_oxidized.png", 64, 64, 80, 164, 130);
    write_solid_png(tex_root / "player" / "wide" / "steve.png", 64, 64, 210, 170, 140);
    write_solid_png(tex_root / "creeper" / "creeper.png", 64, 32, 70, 175, 70);
    write_solid_png(tex_root / "skeleton" / "skeleton.png", 64, 32, 215, 215, 215);
    write_solid_png(tex_root / "enderdragon" / "dragon.png", 256, 256, 40, 35, 50);

    AssetVfs vfs;
    SourceDescriptor desc{};
    desc.id = "test-pack";
    desc.display_name = "test-pack";
    desc.layer = SourceLayer::ResourcePack;
    desc.path = pack_dir;
    REQUIRE(vfs.add_path_source(desc).ok());

    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    BlockStateInterner b_int;
    BiomeInterner bm_int;
    ChunkData chunk = make_single_chunk({0, 0}, bm_int);

    auto put = [&](int x, int y, int z, std::string_view spec) {
        auto parsed = parse_blockstate_string(spec);
        REQUIRE(parsed.ok());
        chunk.set_block(x, y, z, b_int.intern(parsed.value()));
    };

    put(1, 64, 1, "minecraft:chest[facing=south]");
    put(3, 64, 1, "minecraft:chest[facing=south,type=right]");
    put(4, 64, 1, "minecraft:chest[facing=south,type=left]");
    put(6, 64, 1, "minecraft:trapped_chest[facing=east]");
    put(8, 64, 1, "minecraft:ender_chest[facing=north]");
    put(10, 64, 1, "minecraft:copper_chest[facing=south]");
    put(12, 64, 1, "minecraft:oxidized_copper_chest[facing=west]");

    put(1, 64, 5, "minecraft:copper_golem_statue[facing=south,copper_golem_pose=standing]");
    put(3, 64, 5, "minecraft:copper_golem_statue[facing=south,copper_golem_pose=sitting]");
    put(5, 64, 5, "minecraft:copper_golem_statue[facing=south,copper_golem_pose=running]");
    put(7, 64, 5, "minecraft:oxidized_copper_golem_statue[facing=south,copper_golem_pose=star]");

    put(1, 64, 9, "minecraft:player_head[rotation=4]");
    put(3, 64, 9, "minecraft:creeper_head[rotation=8]");
    put(5, 64, 9, "minecraft:skeleton_skull[rotation=0]");
    put(7, 64, 9, "minecraft:dragon_head[rotation=0]");
    put(9, 64, 9, "minecraft:player_wall_head[facing=north]");

    ChunkGridSnapshot snap;
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks.emplace(ChunkPos{0, 0}, std::make_shared<const ChunkData>(chunk));

    const auto mesh = mesh_snapshot_box(snap, models, textures, biomes, {0, 63, 0}, {15, 66, 15}, MeshOptions{});
    REQUIRE(mesh.ok());
    REQUIRE(count_mesh_triangles(mesh.value()) > 200);

    // Реальные текстуры сущностей подключены, а soul_sand нигде не используется для голов!
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/chest/normal"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/chest/normal_left"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/chest/normal_right"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/chest/trapped"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/chest/ender"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/chest/copper"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/chest/copper_oxidized"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/copper_golem/copper_golem"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/copper_golem/copper_golem_oxidized"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/player/wide/steve"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/creeper/creeper"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/skeleton/skeleton"));
    REQUIRE(mesh_has_texture(mesh.value(), "minecraft:entity/enderdragon/dragon"));
    REQUIRE_FALSE(mesh_has_texture(mesh.value(), "minecraft:block/soul_sand"));

    // Разные позы медного голема дают разную геометрию
    const auto mesh_stand = mesh_snapshot_box(snap, models, textures, biomes, {1, 64, 5}, {1, 65, 5}, MeshOptions{});
    const auto mesh_star = mesh_snapshot_box(snap, models, textures, biomes, {7, 64, 5}, {7, 65, 5}, MeshOptions{});
    REQUIRE(mesh_stand.ok());
    REQUIRE(mesh_star.ok());
    REQUIRE(count_mesh_triangles(mesh_stand.value()) >= 60);
    REQUIRE(count_mesh_triangles(mesh_star.value()) >= 60);
    // Габариты (X/Y-размах) позы star заметно отличаются от позы standing (руки подняты/разведены)
    auto bbox_span = [](const MeshResult& r) {
        float lo_x = 1e9f, hi_x = -1e9f, lo_y = 1e9f, hi_y = -1e9f;
        for (const auto& b : r.batches) {
            for (const auto& v : b.vertices) {
                lo_x = std::min(lo_x, v.pos[0]);
                hi_x = std::max(hi_x, v.pos[0]);
                lo_y = std::min(lo_y, v.pos[1]);
                hi_y = std::max(hi_y, v.pos[1]);
            }
        }
        return std::array<float, 2>{hi_x - lo_x, hi_y - lo_y};
    };
    const auto span_stand = bbox_span(mesh_stand.value());
    const auto span_star = bbox_span(mesh_star.value());
    REQUIRE((std::fabs(span_star[0] - span_stand[0]) + std::fabs(span_star[1] - span_stand[1])) > 0.05f);

    std::error_code ec;
    std::filesystem::remove_all(pack_dir, ec);
}

TEST_CASE("Step R: Alpha-weighted mipmap downsampling, barrier tile, and distant chunk LOD", "[render][mesher][stepr]") {
    using namespace mmep::assets;
    using namespace mmep::mesher;
    using namespace mmep::render;
    using namespace mmep::world;

    // 1. Альфа-взвешенный даунсэмплинг: прозрачные чёрные пиксели не затемняют красный край!
    std::vector<std::uint8_t> src(4 * 4 * 4, 0);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 2; ++x) {
            const std::size_t idx = (static_cast<std::size_t>(y) * 4ULL + static_cast<std::size_t>(x)) * 4ULL;
            src[idx + 0] = 240;
            src[idx + 1] = 20;
            src[idx + 2] = 30;
            src[idx + 3] = 255;
        }
    }
    const auto dst = downsample_atlas_mip_rgba(src.data(), 4, 4);
    REQUIRE(dst.size() == 2 * 2 * 4);
    // Левый тексель (полностью красный):
    REQUIRE(dst[0] == 240);
    REQUIRE(dst[1] == 20);
    REQUIRE(dst[2] == 30);
    REQUIRE(dst[3] == 255);

    // 2. DynamicTextureAtlas с 4px gutter и процедурным тайлом mmep:barrier_fallback
    AssetVfs vfs;
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    DynamicTextureAtlas atlas(256, 256, 4);
    const auto uv_bar = atlas.ensure_texture("mmep:barrier_fallback", textures);
    REQUIRE(uv_bar.du > 0.0f);
    REQUIRE(uv_bar.dv > 0.0f);

    // 3. Дальний LOD (cell_size 2 и 4) на пересечённом рельефе даёт сильное сокращение треугольников
    const auto tmp_world = make_temp_dir("lod_world");
    BenchWorldOptions opts{};
    opts.output_dir = tmp_world;
    opts.preset = "standard";
    opts.chunks = 16;
    const auto gen = generate_bench_world(opts);
    REQUIRE(gen.ok());

    WorldSessionOptions sopt{};
    sopt.read_only = true;
    auto sess_res = WorldSession::open(tmp_world, "minecraft:overworld", sopt);
    REQUIRE(sess_res.ok());
    auto& sess = *sess_res.value();

    auto chunk_ptr = sess.get_chunk_shared({0, 0});
    REQUIRE(chunk_ptr.ok());
    REQUIRE(chunk_ptr.value() != nullptr);

    ChunkGridSnapshot snap;
    snap.block_interner = &sess.block_interner();
    snap.biome_interner = &sess.biome_interner();
    snap.chunks.emplace(ChunkPos{0, 0}, chunk_ptr.value());

    const auto full = mesh_snapshot_box(snap, models, textures, biomes, {0, -64, 0}, {15, 128, 15}, MeshOptions{});
    const auto lod2 = mesh_snapshot_chunk_lod(snap, models, textures, biomes, {0, 0}, 2, -64, 128, MeshOptions{});
    const auto lod4 = mesh_snapshot_chunk_lod(snap, models, textures, biomes, {0, 0}, 4, -64, 128, MeshOptions{});
    REQUIRE(full.ok());
    REQUIRE(lod2.ok());
    REQUIRE(lod4.ok());

    const std::size_t full_tris = count_mesh_triangles(full.value());
    const std::size_t lod2_tris = count_mesh_triangles(lod2.value());
    const std::size_t lod4_tris = count_mesh_triangles(lod4.value());
    REQUIRE(lod4_tris > 0);
    REQUIRE(lod4_tris < lod2_tris);
    REQUIRE(lod2_tris < full_tris);

    std::error_code ec;
    std::filesystem::remove_all(tmp_world, ec);
}

TEST_CASE("Step R: World Border read/write round-trip and 3 Minecraft coordinate tiers", "[world][stepr]") {
    using namespace mmep::world;

    // 1. Классификация 3 диапазонов координат Minecraft
    REQUIRE(classify_coordinate_xz(0, 0) == CoordinateTier::InsideWorldBorder);
    REQUIRE(classify_coordinate_xz(kMinecraftWorldBorderDefaultHalf, -kMinecraftWorldBorderDefaultHalf) ==
            CoordinateTier::InsideWorldBorder);
    REQUIRE(classify_coordinate_xz(kMinecraftWorldBorderDefaultHalf + 1, 0) ==
            CoordinateTier::OutsideBorderWithinBuild);
    REQUIRE(classify_coordinate_xz(kMinecraftHardBuildLimit, 0) ==
            CoordinateTier::OutsideBorderWithinBuild);
    REQUIRE(classify_coordinate_xz(kMinecraftHardBuildLimit + 1, 0) ==
            CoordinateTier::BeyondHardBuildLimit);
    REQUIRE(classify_coordinate_xz(kMinecraftPackedPosLimit - 1, 0) ==
            CoordinateTier::BeyondHardBuildLimit);
    REQUIRE(classify_coordinate_xz(-kMinecraftPackedPosLimit, 0) ==
            CoordinateTier::BeyondHardBuildLimit);
    REQUIRE(classify_coordinate_xz(kMinecraftPackedPosLimit, 0) ==
            CoordinateTier::BeyondPackedPosLimit);
    REQUIRE(classify_coordinate_xz(-kMinecraftPackedPosLimit - 1, 0) ==
            CoordinateTier::BeyondPackedPosLimit);
    REQUIRE(clamp_to_packed_pos_limit(50'000'000) == kMinecraftPackedPosLimit - 1);
    REQUIRE(clamp_to_packed_pos_limit(-50'000'000) == -kMinecraftPackedPosLimit);
    REQUIRE(clamp_to_packed_pos_limit_d(40'000'000.0) ==
            Catch::Approx(static_cast<double>(kMinecraftPackedPosLimit - 1)));

    // 2. Round-trip чтения и записи World Border (включая синхронное обновление 1.21.9+ world_border)
    const auto dir = make_temp_dir("border_rw");
    {
        mmep::nbt::NbtCompound wb;
        wb.set("center_x", mmep::nbt::NbtTag(0.0));
        wb.set("center_z", mmep::nbt::NbtTag(0.0));
        wb.set("size", mmep::nbt::NbtTag(1000.0));

        mmep::nbt::NbtCompound data;
        data.set("LevelName", mmep::nbt::NbtTag(std::string("BorderTest")));
        data.set("DataVersion", mmep::nbt::NbtTag(static_cast<std::int32_t>(4556)));
        data.set("world_border", mmep::nbt::NbtTag(std::move(wb)));

        mmep::nbt::NbtCompound root;
        root.set("Data", mmep::nbt::NbtTag(std::move(data)));
        auto raw = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))});
        REQUIRE(raw.ok());
        auto gz = mmep::io::gzip_compress(raw.value());
        REQUIRE(gz.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(dir / "level.dat", gz.value()).ok());
    }

    const auto b_init = read_world_border(dir);
    REQUIRE(b_init.present_in_level_dat);
    REQUIRE(b_init.size == Catch::Approx(1000.0));

    WorldBorderInfo updated{};
    updated.center_x = -120.5;
    updated.center_z = 450.25;
    updated.size = 2048.0;
    updated.damage_per_block = 0.5;
    updated.safe_zone = 8.0;
    updated.warning_blocks = 12.0;
    updated.warning_time = 20.0;
    REQUIRE(write_world_border(dir, updated).ok());

    const auto b_after = read_world_border(dir);
    REQUIRE(b_after.present_in_level_dat);
    REQUIRE(b_after.center_x == Catch::Approx(-120.5));
    REQUIRE(b_after.center_z == Catch::Approx(450.25));
    REQUIRE(b_after.size == Catch::Approx(2048.0));
    REQUIRE(b_after.damage_per_block == Catch::Approx(0.5));
    REQUIRE(b_after.safe_zone == Catch::Approx(8.0));
    REQUIRE(b_after.warning_blocks == Catch::Approx(12.0));
    REQUIRE(b_after.warning_time == Catch::Approx(20.0));

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("Step R: World Players scanner and Paper/Spigot sibling dimensions", "[world][stepr]") {
    using namespace mmep::world;
    using namespace mmep::nbt;

    const auto parent = make_temp_dir("server_world_root");
    const auto world_dir = parent / "survival";
    std::error_code ec;
    std::filesystem::create_directories(world_dir / "region", ec);
    std::filesystem::create_directories(world_dir / "playerdata", ec);
    std::filesystem::create_directories(parent / "survival_nether" / "DIM-1" / "region", ec);
    std::filesystem::create_directories(parent / "survival_the_end" / "DIM1" / "region", ec);

    // 1. level.dat с одиночным Data/Player
    {
        NbtCompound sp_player;
        NbtList pos;
        pos.element_type = TagType::Double;
        pos.items = {NbtTag(10.5), NbtTag(70.0), NbtTag(-20.5)};
        sp_player.set("Pos", NbtTag(std::move(pos)));
        NbtList rot;
        rot.element_type = TagType::Float;
        rot.items = {NbtTag(90.0f), NbtTag(-10.0f)};
        sp_player.set("Rotation", NbtTag(std::move(rot)));
        sp_player.set("Dimension", NbtTag(std::string("minecraft:overworld")));
        sp_player.set("playerGameType", NbtTag(static_cast<std::int32_t>(0)));

        NbtCompound data;
        data.set("LevelName", NbtTag(std::string("ServerTest")));
        data.set("Player", NbtTag(std::move(sp_player)));
        NbtCompound root;
        root.set("Data", NbtTag(std::move(data)));
        auto raw = serialize_nbt(NamedTag{"", NbtTag(std::move(root))});
        REQUIRE(raw.ok());
        auto gz = mmep::io::gzip_compress(raw.value());
        REQUIRE(gz.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(world_dir / "level.dat", gz.value()).ok());
    }

    // 1b. Пока нет серверных маркеров и playerdata — одиночный Data/Player виден
    {
        const auto sp_players = scan_world_players(world_dir);
        REQUIRE(sp_players.size() == 1);
        REQUIRE(sp_players[0].is_singleplayer);
        REQUIRE(sp_players[0].x == Catch::Approx(10.5));
        REQUIRE(sp_players[0].dimension == "minecraft:overworld");
    }

    // 2. usercache.json рядом с папкой мира (как у сервера)
    {
        std::ofstream out(parent / "usercache.json");
        out << R"([{"name":"BuilderOne","uuid":"11111111-2222-3333-4444-555555555555"}])";
    }

    // 3. Два файла playerdata/*.dat (один через usercache.json, второй через bukkit.lastKnownName)
    auto write_player_dat = [&](const std::string& uuid, double x, double y, double z, NbtTag dim_tag, const std::string& bukkit_name) {
        NbtCompound p;
        NbtList pos;
        pos.element_type = TagType::Double;
        pos.items = {NbtTag(x), NbtTag(y), NbtTag(z)};
        p.set("Pos", NbtTag(std::move(pos)));
        p.set("Dimension", std::move(dim_tag));
        if (!bukkit_name.empty()) {
            NbtCompound bk;
            bk.set("lastKnownName", NbtTag(bukkit_name));
            p.set("bukkit", NbtTag(std::move(bk)));
        }
        auto raw = serialize_nbt(NamedTag{"", NbtTag(std::move(p))});
        REQUIRE(raw.ok());
        auto gz = mmep::io::gzip_compress(raw.value());
        REQUIRE(gz.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(world_dir / "playerdata" / (uuid + ".dat"), gz.value()).ok());
    };

    write_player_dat(
        "11111111-2222-3333-4444-555555555555",
        100.0, 64.0, 200.0,
        NbtTag(std::string("minecraft:the_nether")),
        "");
    write_player_dat(
        "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee",
        -50.0, 80.0, 30.0,
        NbtTag(static_cast<std::int32_t>(1)),
        "ServerAdmin");

    // На серверном мире (usercache.json + >1 playerdata) устаревший Data/Player не подмешивается
    const auto players = scan_world_players(world_dir);
    REQUIRE(players.size() == 2);

    bool found_builder = false;
    bool found_admin = false;
    for (const auto& pl : players) {
        REQUIRE_FALSE(pl.is_singleplayer);
        if (pl.name == "BuilderOne") {
            found_builder = true;
            REQUIRE(pl.x == Catch::Approx(100.0));
            REQUIRE(pl.dimension == "minecraft:the_nether");
        } else if (pl.name == "ServerAdmin") {
            found_admin = true;
            REQUIRE(pl.x == Catch::Approx(-50.0));
            REQUIRE(pl.dimension == "minecraft:the_end");
        }
    }
    REQUIRE(found_builder);
    REQUIRE(found_admin);

    // 4. Обнаружение Paper/Spigot sibling измерений (<world>_nether / <world>_the_end)
    const auto dims = discover_dimensions(world_dir);
    bool has_ow = false;
    bool has_nether = false;
    bool has_end = false;
    for (const auto& d : dims) {
        if (d.id == "minecraft:overworld") has_ow = true;
        if (d.id == "minecraft:the_nether") has_nether = true;
        if (d.id == "minecraft:the_end") has_end = true;
    }
    REQUIRE(has_ow);
    REQUIRE(has_nether);
    REQUIRE(has_end);

    std::filesystem::remove_all(parent, ec);
}

TEST_CASE("Step R: Built-in bench world generator writes border, no fake player, and showcase blocks", "[world][stepr]") {
    using namespace mmep::world;

    REQUIRE(bench_world_presets().size() >= 8);
    REQUIRE(is_valid_bench_world_preset("debug-grid"));
    REQUIRE_FALSE(is_valid_bench_world_preset("nonexistent"));

    const auto root = make_temp_dir("gen_bench");
    const auto dbg_dir = root / "bench-debug-grid";

    BenchWorldOptions opts{};
    opts.output_dir = dbg_dir;
    opts.preset = "debug-grid";
    const auto rep = generate_bench_world(opts);
    REQUIRE(rep.ok());
    REQUIRE(rep.value().chunks_written >= 1);

    const auto border = read_world_border(dbg_dir);
    REQUIRE(border.present_in_level_dat);
    REQUIRE(border.size == Catch::Approx(256.0));

    // Step T: synthetic bench worlds intentionally omit fake Data/Player tags so no phantom launcher user appears.
    const auto players = scan_world_players(dbg_dir);
    REQUIRE(players.empty());

    WorldSessionOptions sopt{};
    sopt.read_only = true;
    auto sess = WorldSession::open(dbg_dir, "minecraft:overworld", sopt);
    REQUIRE(sess.ok());
    bool found_copper_golem = false;
    bool found_copper_chest = false;
    bool found_head = false;
    for (int cz = 0; cz <= 2; ++cz) {
        for (int cx = 0; cx <= 2; ++cx) {
            auto ch = sess.value()->get_chunk_shared({cx, cz});
            if (!ch.ok() || ch.value() == nullptr) continue;
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    const auto& bs = sess.value()->block_interner().get(ch.value()->get_block(x, 70, z));
                    if (bs.id == "minecraft:copper_golem_statue") found_copper_golem = true;
                    if (bs.id == "minecraft:copper_chest") found_copper_chest = true;
                    if (bs.id == "minecraft:player_head") found_head = true;
                }
            }
        }
    }
    REQUIRE(found_copper_golem);
    REQUIRE(found_copper_chest);
    REQUIRE(found_head);

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

TEST_CASE("Step R: Raycast passes through water and bubble_column to seabed when include_fluids=false", "[render][raycast][stepr]") {
    using namespace mmep::render;
    using namespace mmep::world;

    const auto dir = make_temp_dir("raycast_underwater");
    BenchWorldOptions opts{};
    opts.output_dir = dir;
    opts.preset = "standard";
    opts.chunks = 4;
    REQUIRE(generate_bench_world(opts).ok());

    WorldSessionOptions sopt{};
    sopt.read_only = false;
    auto sess_res = WorldSession::open(dir, "minecraft:overworld", sopt);
    REQUIRE(sess_res.ok());
    auto& sess = *sess_res.value();

    const auto air = sess.block_interner().intern_simple("minecraft:air");
    const auto gravel = sess.block_interner().intern_simple("minecraft:gravel");
    const auto water = sess.block_interner().intern_simple("minecraft:water");
    const auto bubble = sess.block_interner().intern_simple("minecraft:bubble_column");

    for (int y = 60; y <= 105; ++y) {
        REQUIRE(sess.set_block({2, y, 2}, air).ok());
    }
    REQUIRE(sess.set_block({2, 60, 2}, gravel).ok());
    REQUIRE(sess.set_block({2, 61, 2}, water).ok());
    REQUIRE(sess.set_block({2, 62, 2}, water).ok());
    REQUIRE(sess.set_block({2, 63, 2}, bubble).ok());

    const Ray64 ray{{2.5, 66.0, 2.5}, {0.0, -1.0, 0.0}};

    RaycastOptions opt_skip{};
    opt_skip.include_fluids = false;
    const auto hit_seabed = raycast_world_box(
        sess,
        ray,
        {0, 58, 0},
        {4, 70, 4},
        opt_skip);
    REQUIRE(hit_seabed.has_value());
    REQUIRE(hit_seabed->block == BlockPos{2, 60, 2});

    RaycastOptions opt_fluid{};
    opt_fluid.include_fluids = true;
    const auto hit_fluid = raycast_world_box(
        sess,
        ray,
        {0, 58, 0},
        {4, 70, 4},
        opt_fluid);
    REQUIRE(hit_fluid.has_value());
    REQUIRE(hit_fluid->block == BlockPos{2, 63, 2});

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}
