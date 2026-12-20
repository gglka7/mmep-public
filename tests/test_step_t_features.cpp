// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/export/obj_exporter.hpp"
#include "mmep/export/png_encode.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/render/world_map_2d.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/clipboard.hpp"
#include "mmep/world/world_generator.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

struct ScopedTempDir {
    std::filesystem::path path;
    explicit ScopedTempDir(const std::string& tag) {
        path = std::filesystem::temp_directory_path() / ("mmep_test_step_t_" + tag);
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

std::vector<std::uint8_t> make_solid_png_bytes(int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255) {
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

std::vector<std::uint8_t> str_bytes(std::string_view s) {
    return std::vector<std::uint8_t>(s.begin(), s.end());
}

} // namespace

TEST_CASE("Step T: Single and double chest UVs map outer lid top (box2) and correct left/right seam textures", "[step-t][chests]") {
    const auto png64 = make_solid_png_bytes(64, 64, 180, 120, 48, 255);
    const auto png16 = make_solid_png_bytes(16, 16, 160, 110, 40, 255);

    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/entity/chest/normal.png", png64},
        {"assets/minecraft/textures/entity/chest/normal_left.png", png64},
        {"assets/minecraft/textures/entity/chest/normal_right.png", png64},
        {"assets/minecraft/textures/block/oak_planks.png", png16},
    });
    REQUIRE(zip_res.ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source(
                {"synth_jar", "synth", mmep::assets::SourceLayer::VanillaBase, {}, true, 0},
                zip_res.value())
                .ok());

    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    mmep::world::BlockStateInterner b_int;
    mmep::world::BiomeInterner bm_int;
    auto chunk = std::make_shared<mmep::world::ChunkData>();
    chunk->pos = {0, 0};

    // Single chest facing north at (2, 10, 2)
    auto single_bs = mmep::world::parse_blockstate_string("minecraft:chest[facing=north,type=single]");
    REQUIRE(single_bs.ok());
    chunk->set_block(2, 10, 2, b_int.intern(single_bs.value()));

    // Double chest facing north: left at (5, 10, 2), right at (6, 10, 2)
    auto left_bs = mmep::world::parse_blockstate_string("minecraft:chest[facing=north,type=left]");
    auto right_bs = mmep::world::parse_blockstate_string("minecraft:chest[facing=north,type=right]");
    REQUIRE(left_bs.ok());
    REQUIRE(right_bs.ok());
    chunk->set_block(5, 10, 2, b_int.intern(left_bs.value()));
    chunk->set_block(6, 10, 2, b_int.intern(right_bs.value()));

    mmep::mesher::ChunkGridSnapshot snap{};
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks[{0, 0}] = chunk;

    // 1. Check single chest lid top (+Y at y == 14/16 == 0.875) maps to box2: u in [28/64..42/64], v in [0..14/64]
    {
        auto mesh_res = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {2, 10, 2}, {2, 10, 2});
        REQUIRE(mesh_res.ok());
        const auto& m = mesh_res.value();
        bool found_lid_top = false;
        for (const auto& batch : m.batches) {
            if (m.texture_ids[batch.texture_index] != "minecraft:entity/chest/normal") continue;
            for (const auto& v : batch.vertices) {
                if (v.normal[1] > 0.9f && std::fabs(v.pos[1] - 14.0f / 16.0f) < 1e-3f) {
                    found_lid_top = true;
                    // Must be inside box2 [28/64 .. 42/64], NEVER inside dark underside box1 [14/64 .. 28/64]!
                    CHECK(v.uv[0] >= (28.0f / 64.0f) - 1e-4f);
                    CHECK(v.uv[0] <= (42.0f / 64.0f) + 1e-4f);
                    CHECK(v.uv[1] >= -1e-4f);
                    CHECK(v.uv[1] <= (14.0f / 64.0f) + 1e-4f);
                }
            }
        }
        CHECK(found_lid_top);
    }

    // 2. Check double chest type=left uses normal_right, type=right uses normal_left
    {
        auto left_mesh = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {5, 10, 2}, {5, 10, 2});
        auto right_mesh = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {6, 10, 2}, {6, 10, 2});
        REQUIRE(left_mesh.ok());
        REQUIRE(right_mesh.ok());

        bool left_has_right_tex = false;
        for (const auto& t : left_mesh.value().texture_ids) {
            if (t == "minecraft:entity/chest/normal_right") left_has_right_tex = true;
        }
        bool right_has_left_tex = false;
        for (const auto& t : right_mesh.value().texture_ids) {
            if (t == "minecraft:entity/chest/normal_left") right_has_left_tex = true;
        }
        CHECK(left_has_right_tex);
        CHECK(right_has_left_tex);
    }
}

TEST_CASE("Step T: Barrier block renders clean 6-face inset Cutout cube without intersecting slices", "[step-t][barrier]") {
    mmep::assets::AssetVfs vfs;
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    mmep::world::BlockStateInterner b_int;
    mmep::world::BiomeInterner bm_int;
    auto chunk = std::make_shared<mmep::world::ChunkData>();
    chunk->pos = {0, 0};
    chunk->set_block(3, 10, 3, b_int.intern_simple("minecraft:barrier"));

    mmep::mesher::ChunkGridSnapshot snap{};
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks[{0, 0}] = chunk;

    mmep::mesher::MeshOptions opts{};
    opts.show_barrier_blocks = true;
    auto res = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {3, 10, 3}, {3, 10, 3}, opts);
    REQUIRE(res.ok());
    CHECK(res.value().stats.faces_emitted == 6);
    CHECK(res.value().stats.total_triangles == 12);
    REQUIRE(res.value().batches.size() == 1);
    CHECK(res.value().batches[0].bucket == mmep::assets::AlphaClass::Cutout);
    for (const auto& v : res.value().batches[0].vertices) {
        CHECK(v.pos[0] >= 0.05f);
        CHECK(v.pos[0] <= 0.95f);
        CHECK(v.pos[1] >= 0.05f);
        CHECK(v.pos[1] <= 0.95f);
        CHECK(v.pos[2] >= 0.05f);
        CHECK(v.pos[2] <= 0.95f);
    }
}

TEST_CASE("Step T: Multipart default property synthesis resolves pink_petals & leaf_litter without breaking empty walls", "[step-t][models]") {
    const std::string petals_bs = R"({
        "multipart": [
            {"when": {"facing": "north"}, "apply": {"model": "minecraft:block/pink_petals_1"}},
            {"when": {"facing": "north", "flower_amount": "2|3|4"}, "apply": {"model": "minecraft:block/pink_petals_2"}}
        ]
    })";
    const std::string litter_bs = R"({
        "multipart": [
            {"when": {"facing": "north", "segment_amount": "1"}, "apply": {"model": "minecraft:block/leaf_litter_1"}},
            {"when": {"facing": "north", "segment_amount": "2|3"}, "apply": {"model": "minecraft:block/leaf_litter_2"}}
        ]
    })";
    const std::string wall_bs = R"({
        "multipart": [
            {"when": {"up": "true"}, "apply": {"model": "minecraft:block/pink_petals_1"}}
        ]
    })";
    const std::string unit_mdl = R"({
        "textures": {"all": "minecraft:block/stone"},
        "elements": [{
            "from": [0, 0, 0], "to": [16, 3, 16],
            "faces": {"up": {"texture": "#all"}}
        }]
    })";

    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/blockstates/pink_petals.json", str_bytes(petals_bs)},
        {"assets/minecraft/blockstates/leaf_litter.json", str_bytes(litter_bs)},
        {"assets/minecraft/blockstates/test_wall.json", str_bytes(wall_bs)},
        {"assets/minecraft/models/block/pink_petals_1.json", str_bytes(unit_mdl)},
        {"assets/minecraft/models/block/pink_petals_2.json", str_bytes(unit_mdl)},
        {"assets/minecraft/models/block/leaf_litter_1.json", str_bytes(unit_mdl)},
        {"assets/minecraft/models/block/leaf_litter_2.json", str_bytes(unit_mdl)},
    });
    REQUIRE(zip_res.ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source(
                {"mp_jar", "mp", mmep::assets::SourceLayer::VanillaBase, {}, true, 0},
                zip_res.value())
                .ok());

    mmep::assets::ModelResolver models(vfs);
    const auto r_petals = models.resolve("minecraft:pink_petals", {}, 0);
    const auto r_litter = models.resolve("minecraft:leaf_litter", {}, 0);
    CHECK_FALSE(r_petals.is_missing_fallback);
    CHECK(r_petals.parts.size() == 1);
    CHECK_FALSE(r_litter.is_missing_fallback);
    CHECK(r_litter.parts.size() == 1);

    // Explicit up=false on wall must remain empty (0 parts, not fallback)
    const auto r_wall_empty = models.resolve("minecraft:test_wall", {{"up", "false"}}, 0);
    CHECK_FALSE(r_wall_empty.is_missing_fallback);
    CHECK(r_wall_empty.parts.empty());
}

TEST_CASE("Step T: Bench worlds have no fake players, exact-UUID player resolution, and alias preserves original name", "[step-t][players]") {
    ScopedTempDir tmp("players_safety");
    mmep::world::BenchWorldOptions opts{};
    opts.output_dir = tmp.path / "bench_std";
    opts.preset = "standard";
    opts.chunks = 16;
    auto rep = mmep::world::generate_bench_world(opts);
    REQUIRE(rep.ok());

    // Generated bench world must NEVER invent a fake Data/Player
    const auto bench_players = mmep::world::scan_world_players(opts.output_dir);
    CHECK(bench_players.empty());

    // Check version stamp file exists
    std::ifstream vin(opts.output_dir / ".mmep_bench_version");
    REQUIRE(vin.good());
    std::string ver;
    std::getline(vin, ver);
    CHECK(ver == mmep::world::kBenchWorldGeneratorVersion);

    // Now test a world with an unmatched Data/Player UUID: MUST NOT leak any launcher username!
    const auto custom_world = tmp.path / "unmatched_player";
    std::filesystem::create_directories(custom_world / "region");
    {
        mmep::nbt::NbtCompound player;
        mmep::nbt::NbtList pos;
        pos.element_type = mmep::nbt::TagType::Double;
        pos.items.push_back(mmep::nbt::NbtTag(10.5));
        pos.items.push_back(mmep::nbt::NbtTag(70.0));
        pos.items.push_back(mmep::nbt::NbtTag(-4.5));
        player.set("Pos", mmep::nbt::NbtTag(std::move(pos)));
        player.set("Dimension", mmep::nbt::NbtTag(std::string("minecraft:overworld")));
        player.set("UUID", mmep::nbt::NbtTag(mmep::nbt::IntArray{1, 2, 3, 4}));

        mmep::nbt::NbtCompound data;
        data.set("DataVersion", mmep::nbt::NbtTag(static_cast<std::int32_t>(4189)));
        data.set("Player", mmep::nbt::NbtTag(std::move(player)));
        mmep::nbt::NbtCompound root;
        root.set("Data", mmep::nbt::NbtTag(std::move(data)));
        auto raw = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(root))});
        REQUIRE(raw.ok());
        auto gz = mmep::io::gzip_compress(raw.value());
        REQUIRE(gz.ok());
        REQUIRE(mmep::io::write_file_atomic_durable(custom_world / "level.dat", gz.value()).ok());
    }

    auto scanned = mmep::world::scan_world_players(custom_world);
    REQUIRE(scanned.size() == 1);
    CHECK(scanned[0].name == "Игрок (одиночная)");
    CHECK(scanned[0].original_name == "Игрок (одиночная)");
    CHECK(scanned[0].display_name() == "Игрок (одиночная)");

    // Setting custom_alias changes display_name() while keeping original_name untouched
    scanned[0].custom_alias = "Base Builder";
    CHECK(scanned[0].display_name() == "Base Builder");
    CHECK(scanned[0].original_name == "Игрок (одиночная)");
}

TEST_CASE("Step T: Entities (entities/r.0.0.mca) parse and mesh paintings, item frames, boats, armor stands, minecarts", "[step-t][entities]") {
    ScopedTempDir tmp("entities_gallery");
    mmep::world::BenchWorldOptions opts{};
    opts.output_dir = tmp.path / "debug_grid";
    opts.preset = "debug-grid";
    auto rep = mmep::world::generate_bench_world(opts);
    REQUIRE(rep.ok());
    CHECK(std::filesystem::is_regular_file(opts.output_dir / "entities" / "r.0.0.mca"));

    mmep::world::WorldSessionOptions sopts{};
    sopts.read_only = true;
    auto sess_res = mmep::world::WorldSession::open(opts.output_dir, "minecraft:overworld", sopts);
    REQUIRE(sess_res.ok());
    auto& session = *sess_res.value();

    mmep::assets::AssetVfs vfs;
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    mmep::mesher::MeshOptions m_with{};
    m_with.include_entities = true;
    auto with_res = mmep::mesher::mesh_world_box(session, models, textures, biomes, {0, 68, 0}, {32, 76, 48}, m_with);
    REQUIRE(with_res.ok());
    CHECK(with_res.value().stats.entities_emitted >= 10);

    mmep::mesher::MeshOptions m_without{};
    m_without.include_entities = false;
    auto without_res = mmep::mesher::mesh_world_box(session, models, textures, biomes, {0, 68, 0}, {32, 76, 48}, m_without);
    REQUIRE(without_res.ok());
    CHECK(without_res.value().stats.entities_emitted == 0);
    CHECK(with_res.value().stats.total_triangles > without_res.value().stats.total_triangles);
}

TEST_CASE("Step T: Continuous megaworld, modern-26, april-fools, 2D radius mode, and Z-up/rotated export", "[step-t][worlds][export]") {
    ScopedTempDir tmp("worlds_and_export");

    // 1. April Fools world with custom dimension dimensions/minecraft/potato
    {
        mmep::world::BenchWorldOptions opts{};
        opts.output_dir = tmp.path / "april";
        opts.preset = "april-fools";
        opts.chunks = 4;
        auto rep = mmep::world::generate_bench_world(opts);
        REQUIRE(rep.ok());
        const auto dims = mmep::world::discover_dimensions(opts.output_dir);
        bool has_potato = false;
        for (const auto& d : dims) {
            if (d.id == "minecraft:potato") has_potato = true;
        }
        CHECK(has_potato);
        auto pot_sess = mmep::world::WorldSession::open(opts.output_dir, "minecraft:potato", {.read_only = true});
        REQUIRE(pot_sess.ok());
    }

    // 2. Modern 26.4 world with per-block biomes & modern palette
    {
        mmep::world::BenchWorldOptions opts{};
        opts.output_dir = tmp.path / "mc26";
        opts.preset = "modern-26";
        opts.chunks = 4;
        auto rep = mmep::world::generate_bench_world(opts);
        REQUIRE(rep.ok());
        CHECK(rep.value().data_version >= mmep::world::kMinPerBlockBiomeDataVersion);
        auto sess = mmep::world::WorldSession::open(opts.output_dir, "minecraft:overworld", {.read_only = true});
        REQUIRE(sess.ok());
        auto ch = sess.value()->get_chunk({0, 0});
        REQUIRE(ch.ok());
        REQUIRE(ch.value() != nullptr);
        CHECK(ch.value()->palette_schema == mmep::world::PaletteSchema::ModernIdProperties);
    }

    // 3. Megaworld continuous central continent + WorldMap2D radius-around-camera mode
    {
        mmep::world::BenchWorldOptions opts{};
        opts.output_dir = tmp.path / "mega";
        opts.preset = "megaworld";
        opts.regions_side = 3; // continuous 12x12 center + 4 outposts
        auto rep = mmep::world::generate_bench_world(opts);
        REQUIRE(rep.ok());
        auto sess_res = mmep::world::WorldSession::open(opts.output_dir, "minecraft:overworld", {.read_only = true});
        REQUIRE(sess_res.ok());
        auto& sess = *sess_res.value();

        // Central chunks (0,0) and (-1,-1) must exist continuously (no void gaps at center!)
        auto c00 = sess.get_chunk({0, 0});
        auto cm1 = sess.get_chunk({-1, -1});
        REQUIRE(c00.ok());
        REQUIRE(cm1.ok());
        CHECK(c00.value() != nullptr);
        CHECK(cm1.value() != nullptr);

        // Test 2D map radius-around-camera mode (R=2 around (0,0) -> 5x5 chunks at 1:1 bpp==1!)
        std::vector<mmep::world::ChunkPos> all_chunks;
        for (int cz = -6; cz < 6; ++cz) {
            for (int cx = -6; cx < 6; ++cx) {
                all_chunks.push_back({cx, cz});
            }
        }
        all_chunks.push_back({36, 36}); // Far outpost
        mmep::assets::AssetVfs vfs;
        mmep::assets::ModelResolver models(vfs);
        mmep::assets::TextureRegistry textures(vfs);
        mmep::assets::BiomeColorRegistry biomes(vfs);

        mmep::render::Map2DBuildOptions mopt{};
        mopt.focus_chunk = mmep::world::ChunkPos{0, 0};
        mopt.max_radius_chunks = 2;
        mopt.fit_all_chunks_adaptive = false;
        auto map_res = mmep::render::build_world_map_2d(sess, all_chunks, models, textures, biomes, mopt);
        REQUIRE(map_res.ok());
        CHECK(map_res.value().blocks_per_pixel == 1);
        CHECK(map_res.value().min_chunk_x == -2);
        CHECK(map_res.value().max_chunk_x == 2);
        CHECK(map_res.value().chunks_rendered == 25);

        // 4. Z-up + 90-deg rotation GLB and OBJ export
        auto mesh_res = mmep::mesher::mesh_world_box(sess, models, textures, biomes, {0, 58, 0}, {15, 84, 15});
        REQUIRE(mesh_res.ok());
        mmep::exporter::GlbExportOptions gopt{};
        gopt.rotate_y_turns = 1;
        gopt.up_axis_z = true;
        auto glb_res = mmep::exporter::export_mesh_to_glb(mesh_res.value(), textures, tmp.path / "out_zup.glb", gopt);
        REQUIRE(glb_res.ok());
        CHECK(glb_res.value().triangles_written > 0);

        mmep::exporter::ObjExportOptions oopt{};
        oopt.rotate_y_turns = 2;
        oopt.up_axis_z = true;
        auto obj_res = mmep::exporter::export_mesh_to_obj(mesh_res.value(), textures, tmp.path / "out_zup.obj", oopt);
        REQUIRE(obj_res.ok());
        CHECK(obj_res.value().triangles_written > 0);
    }
}
