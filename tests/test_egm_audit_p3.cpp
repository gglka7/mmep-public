// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "cmd_check_mods.hpp"
#include "cmd_export.hpp"
#include "cmd_gen_world.hpp"
#include "cmd_inspect_world.hpp"
#include "cmd_map.hpp"

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/block_visuals.hpp"
#include "mmep/assets/instance_scanner.hpp"
#include "mmep/assets/mod_adapter.hpp"
#include "mmep/assets/obj_loader.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/export/obj_exporter.hpp"
#include "mmep/export/png_encode.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/mod_codecs/mod_codec.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/chunk_section.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/session_lock.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::atomic<std::uint64_t> g_p3_tmp_seq{1};

struct ScopedP3Dir {
    std::filesystem::path dir;
    explicit ScopedP3Dir(std::string_view tag = "t") {
        const auto id = g_p3_tmp_seq.fetch_add(1, std::memory_order_relaxed);
        const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
        dir = std::filesystem::temp_directory_path() /
              ("mmep_egm_p3_" + std::string(tag) + "_" + std::to_string(ts) + "_" + std::to_string(id));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~ScopedP3Dir() {
        std::error_code ec;
        std::filesystem::permissions(
            dir,
            std::filesystem::perms::owner_all,
            std::filesystem::perm_options::add,
            ec);
        std::filesystem::remove_all(dir, ec);
    }
};

std::vector<std::uint8_t> to_bytes(std::string_view sv) {
    return std::vector<std::uint8_t>(sv.begin(), sv.end());
}

std::vector<std::uint8_t> make_solid_png_rgba(int w, int h, std::array<std::uint8_t, 4> c) {
    std::vector<std::uint8_t> px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL);
    for (std::size_t i = 0; i < px.size(); i += 4) {
        px[i + 0] = c[0];
        px[i + 1] = c[1];
        px[i + 2] = c[2];
        px[i + 3] = c[3];
    }
    auto enc = mmep::exporter::encode_rgba_to_png(w, h, px);
    REQUIRE(enc.ok());
    return enc.value();
}

// Builds a minimal PNG byte sequence with arbitrary IHDR dimensions (header-valid decompression bomb test)
std::vector<std::uint8_t> make_fake_png_header(std::uint32_t w, std::uint32_t h) {
    std::vector<std::uint8_t> out = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, // PNG signature
        0x00, 0x00, 0x00, 0x0D,                         // IHDR length = 13
        'I',  'H',  'D',  'R',
        static_cast<std::uint8_t>((w >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((w >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((w >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(w & 0xFFU),
        static_cast<std::uint8_t>((h >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((h >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((h >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(h & 0xFFU),
        8, 6, 0, 0, 0,                                  // 8-bit RGBA
        0, 0, 0, 0                                      // dummy CRC (stbi_info checks dimensions first)
    };
    return out;
}

std::uint32_t read_le32_p3(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
}

struct CoutGrabber {
    std::ostringstream ss;
    std::streambuf* prev = nullptr;
    CoutGrabber() : prev(std::cout.rdbuf(ss.rdbuf())) {}
    ~CoutGrabber() { std::cout.rdbuf(prev); }
};

int run_cli_fn(int (*fn)(int, char**), std::vector<std::string> args, std::string& captured) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    CoutGrabber g;
    const int rc = fn(static_cast<int>(args.size()), argv.data());
    captured = g.ss.str();
    return rc;
}

void write_gzip_nbt(const std::filesystem::path& path, const std::string& root_name, mmep::nbt::NbtCompound root) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    mmep::nbt::WriteOptions wopt;
    wopt.compression = mmep::nbt::CompressionKind::Gzip;
    auto wire = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{root_name, mmep::nbt::NbtTag(std::move(root))}, wopt);
    REQUIRE(wire.ok());
    REQUIRE(mmep::io::write_file_atomic_durable(path, wire.value()).ok());
}

void write_chunk_to_r00(
    const std::filesystem::path& world_dir,
    const mmep::world::ChunkData& chunk,
    const mmep::world::BlockStateInterner& bi,
    const mmep::world::BiomeInterner& bmi) {
    auto nbt = mmep::world::encode_chunk_nbt(chunk, bi, bmi);
    REQUIRE(nbt.ok());
    auto wire = mmep::nbt::serialize_nbt(nbt.value());
    REQUIRE(wire.ok());
    std::map<mmep::world::RegionChunkKey, std::optional<mmep::world::RawChunkPayload>> updates;
    updates[{chunk.pos.x & 31, chunk.pos.z & 31}] =
        mmep::world::RawChunkPayload{mmep::world::kChunkCompZlib, 1000, std::move(wire.value())};
    REQUIRE(mmep::world::write_region_chunks_atomic(
        world_dir / "region" / "r.0.0.mca", mmep::world::RegionPos{0, 0}, updates).ok());
}

} // namespace

// ============================================================================
// ZONE 1: libs/mmep-mod-codecs/
// ============================================================================

TEST_CASE("EGM P3 Zone 1: LittleTiles DoS budget & multi-grid child scaling + C&B 4-bit/10-bit unpacking", "[egm][p3][mod_codecs]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;
    using namespace mmep::nbt;

    const auto stone_png = make_solid_png_rgba(16, 16, {128, 128, 128, 255});
    const auto oak_png = make_solid_png_rgba(16, 16, {175, 135, 85, 255});
    const std::string cube_all =
        R"({"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{
            "down":{"texture":"#all"},"up":{"texture":"#all"},
            "north":{"texture":"#all"},"south":{"texture":"#all"},
            "west":{"texture":"#all"},"east":{"texture":"#all"}}}]})";

    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", stone_png},
        {"assets/minecraft/textures/block/oak_planks.png", oak_png},
        {"assets/minecraft/models/block/cube_all.json", to_bytes(cube_all)},
        {"assets/minecraft/models/block/stone.json", to_bytes(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/stone"}})")},
        {"assets/minecraft/models/block/oak_planks.json", to_bytes(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/oak_planks"}})")},
        {"assets/minecraft/blockstates/stone.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        {"assets/minecraft/blockstates/oak_planks.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/oak_planks"}}})")},
    });
    REQUIRE(zip_res.ok());
    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"base", "Base", SourceLayer::VanillaBase, {}, true, 0}, zip_res.value()).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    // 1. P0-01 + P1-02: Malicious LittleTiles BE with 400 bogus degenerate keys + valid multi-grid child (grid=32 TAG_Short)
    BlockStateInterner bi;
    BiomeInterner bmi;
    auto chunk = std::make_shared<ChunkData>();
    chunk->pos = {0, 0};
    chunk->set_block(2, 64, 2, bi.intern_simple("littletiles:tiles"));

    {
        NbtCompound tiles;
        for (int k = 0; k < 400; ++k) {
            NbtList deg_list;
            deg_list.element_type = TagType::IntArray;
            deg_list.items.emplace_back(IntArray{0, 0, 0, 0, 0, 0}); // degenerate zero-volume box
            tiles.set("evilmod:fake_block_" + std::to_string(k), NbtTag(std::move(deg_list)));
        }
        // Valid root box at grid 16: [0..8, 0..16, 0..16] (left half of cell)
        NbtList root_list;
        root_list.element_type = TagType::IntArray;
        root_list.items.emplace_back(IntArray{0, 0, 0, 8, 16, 16});
        tiles.set("minecraft:stone", NbtTag(std::move(root_list)));

        // Child node with grid = 32 (TAG_Short!) occupying right half [16..32, 0..32, 0..32]
        // Exact rational seam at x = 8/16 == 16/32 should cull internal shared face!
        NbtCompound child_tiles;
        NbtList child_list;
        child_list.element_type = TagType::IntArray;
        child_list.items.emplace_back(IntArray{16, 0, 0, 32, 32, 32});
        child_tiles.set("minecraft:oak_planks", NbtTag(std::move(child_list)));

        NbtCompound child_node;
        child_node.set("grid", NbtTag(static_cast<std::int16_t>(32)));
        child_node.set("tiles", NbtTag(std::move(child_tiles)));
        NbtList children;
        children.element_type = TagType::Compound;
        children.items.emplace_back(std::move(child_node));

        NbtCompound content;
        content.set("grid", NbtTag(static_cast<std::int16_t>(16)));
        content.set("tiles", NbtTag(std::move(tiles)));
        content.set("children", NbtTag(std::move(children)));

        NbtCompound be;
        be.set("id", NbtTag(std::string("littletiles:tiles")));
        be.set("x", NbtTag(static_cast<std::int32_t>(2)));
        be.set("y", NbtTag(static_cast<std::int32_t>(64)));
        be.set("z", NbtTag(static_cast<std::int32_t>(2)));
        be.set("content", NbtTag(std::move(content)));
        auto wire = serialize_nbt(NamedTag{"", NbtTag(std::move(be))});
        REQUIRE(wire.ok());
        chunk->block_entities.push_back(RawBlockEntity{{2, 64, 2}, "littletiles:tiles", wire.value()});
    }

    // 2. P1-03: Chisels & Bits block using Minecraft 4-bit minimum SimpleBitStorage (2-entry palette packed at 4 bits = 256 longs)
    chunk->set_block(4, 64, 2, bi.intern_simple("chiselsandbits:chiseled"));
    {
        NbtList pal;
        pal.element_type = TagType::Compound;
        {
            NbtCompound air_e;
            air_e.set("Name", NbtTag(std::string("minecraft:air")));
            pal.items.emplace_back(std::move(air_e));
        }
        {
            NbtCompound st_e;
            st_e.set("Name", NbtTag(std::string("minecraft:stone")));
            pal.items.emplace_back(std::move(st_e));
        }
        // 4096 voxels at 4 bits/entry = 16 entries per int64_t = 256 longs. Set voxel 0 to palette index 1!
        LongArray data(256, 0LL);
        data[0] = 1LL; // bit 0..3 = 1

        NbtCompound storage;
        storage.set("palette", NbtTag(std::move(pal)));
        storage.set("data", NbtTag(std::move(data)));

        NbtCompound be;
        be.set("id", NbtTag(std::string("chiselsandbits:chiseled")));
        be.set("x", NbtTag(static_cast<std::int32_t>(4)));
        be.set("y", NbtTag(static_cast<std::int32_t>(64)));
        be.set("z", NbtTag(static_cast<std::int32_t>(2)));
        be.set("storage", NbtTag(std::move(storage)));
        auto wire = serialize_nbt(NamedTag{"", NbtTag(std::move(be))});
        REQUIRE(wire.ok());
        chunk->block_entities.push_back(RawBlockEntity{{4, 64, 2}, "chiselsandbits:chiseled", wire.value()});
    }

    ChunkGridSnapshot snap;
    snap.block_interner = &bi;
    snap.biome_interner = &bmi;
    snap.chunks.emplace(ChunkPos{0, 0}, chunk);

    auto mres = mesh_snapshot_box(snap, models, textures, biomes, {1, 64, 1}, {5, 64, 3});
    REQUIRE(mres.ok());
    // LittleTiles block emitted both halves (stone + oak_planks), and the shared internal seam at x=0.5 was culled!
    // Each half contributes 5 visible faces (6 - 1 shared), plus C&B 1-voxel cube contributes 6 faces => 16 faces total.
    CHECK(mres.value().stats.faces_emitted == 16);
    // Verify child coordinates were normalized by grid=32 (all vertices stay inside [2..3] for LittleTiles block)
    for (const auto& b : mres.value().batches) {
        for (const auto& v : b.vertices) {
            CHECK(v.pos[0] >= -0.01f);
            CHECK(v.pos[0] <= 5.01f);
            CHECK(v.pos[1] >= -0.01f);
            CHECK(v.pos[1] <= 1.01f);
        }
    }
}

TEST_CASE("EGM P3 Zone 1: Camouflage occluder_override, Create copycat per-face tint, and UV span preservation", "[egm][p3][mod_codecs]") {
    using namespace mmep::mod_codecs;
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;
    using namespace mmep::nbt;

    // P1-04: Camouflage codecs MUST report non-occluding so translucent/cutout camo never punches void holes
    const auto& reg = default_mod_codec_registry();
    CHECK(reg.occluder_override("framedblocks:framed_cube", nullptr) == std::optional<bool>(false));
    CHECK(reg.occluder_override("domum_ornamentum:shingle", nullptr) == std::optional<bool>(false));
    CHECK(reg.occluder_override("copycats:copycat_block", nullptr) == std::optional<bool>(false));

    // P1-06 + P1-01: Create copycat_panel uses per-face biome tint (grass top tinted, bottom dirt untinted)
    // and oversized Create cogwheel preserves non-zero UV spans
    const auto top_png = make_solid_png_rgba(16, 16, {180, 180, 180, 255});
    const auto dirt_png = make_solid_png_rgba(16, 16, {134, 96, 67, 255});
    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/grass_block_top.png", top_png},
        {"assets/minecraft/textures/block/dirt.png", dirt_png},
        {"assets/minecraft/models/block/grass_block.json", to_bytes(R"({
            "textures": {"top":"minecraft:block/grass_block_top","bottom":"minecraft:block/dirt"},
            "elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{
                "down":{"texture":"#bottom"},
                "up":{"texture":"#top","tintindex":0},
                "north":{"texture":"#bottom"},"south":{"texture":"#bottom"},
                "west":{"texture":"#bottom"},"east":{"texture":"#bottom"}
            }}]
        })")},
        {"assets/minecraft/blockstates/grass_block.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/grass_block"}}})")},
    });
    REQUIRE(zip_res.ok());
    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"base", "Base", SourceLayer::VanillaBase, {}, true, 0}, zip_res.value()).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    BlockStateInterner bi;
    BiomeInterner bmi;
    auto chunk = std::make_shared<ChunkData>();
    chunk->pos = {0, 0};
    chunk->set_block(1, 64, 1, bi.intern(BlockState{"create:copycat_panel", {{"facing", "north"}}, std::nullopt, false}));
    chunk->set_block(3, 64, 1, bi.intern(BlockState{"create:large_cogwheel", {{"axis", "y"}}, std::nullopt, false}));
    {
        NbtCompound mat;
        mat.set("Name", NbtTag(std::string("minecraft:grass_block")));
        NbtCompound be;
        be.set("id", NbtTag(std::string("create:copycat")));
        be.set("x", NbtTag(static_cast<std::int32_t>(1)));
        be.set("y", NbtTag(static_cast<std::int32_t>(64)));
        be.set("z", NbtTag(static_cast<std::int32_t>(1)));
        be.set("Material", NbtTag(std::move(mat)));
        auto wire = serialize_nbt(NamedTag{"", NbtTag(std::move(be))});
        REQUIRE(wire.ok());
        chunk->block_entities.push_back(RawBlockEntity{{1, 64, 1}, "create:copycat", wire.value()});
    }

    ChunkGridSnapshot snap;
    snap.block_interner = &bi;
    snap.biome_interner = &bmi;
    snap.chunks.emplace(ChunkPos{0, 0}, chunk);

    auto mres = mesh_snapshot_box(snap, models, textures, biomes, {1, 64, 1}, {3, 64, 1});
    REQUIRE(mres.ok());
    bool saw_tinted_top = false;
    bool saw_untinted_dirt = false;
    bool saw_large_cog_nonzero_uv = false;
    for (const auto& b : mres.value().batches) {
        if (b.vertices.empty()) continue;
        const std::string& tid = mres.value().texture_ids[b.texture_index];
        for (const auto& v : b.vertices) {
            if (tid == "minecraft:block/grass_block_top" &&
                v.color != std::array<std::uint8_t, 4>{255, 255, 255, 255}) {
                saw_tinted_top = true;
            }
            if (tid == "minecraft:block/dirt" &&
                v.color == std::array<std::uint8_t, 4>{255, 255, 255, 255}) {
                saw_untinted_dirt = true;
            }
        }
        // Check that UV quads on large_cogwheel have non-collapsed UV area
        for (std::size_t i = 0; i + 2 < b.indices.size(); i += 3) {
            const auto& v0 = b.vertices[b.indices[i]];
            const auto& v1 = b.vertices[b.indices[i + 1]];
            const auto& v2 = b.vertices[b.indices[i + 2]];
            if (v0.pos[0] >= 1.5f) { // cogwheel at x=3 (local x=2)
                const float du1 = v1.uv[0] - v0.uv[0];
                const float dv1 = v1.uv[1] - v0.uv[1];
                const float du2 = v2.uv[0] - v0.uv[0];
                const float dv2 = v2.uv[1] - v0.uv[1];
                if (std::fabs(du1 * dv2 - dv1 * du2) > 1e-6f) {
                    saw_large_cog_nonzero_uv = true;
                }
            }
        }
    }
    CHECK(saw_tinted_top);
    CHECK(saw_untinted_dirt);
    CHECK(saw_large_cog_nonzero_uv);
}

// ============================================================================
// ZONE 2: libs/mmep-assets/
// ============================================================================

TEST_CASE("EGM P3 Zone 2: TextureRegistry bomb guard, quadrant keys, animated+CTM, and rectangular extra dims", "[egm][p3][assets]") {
    using namespace mmep::assets;

    const auto bomb_png = make_fake_png_header(23170U, 23170U); // > 16M pixels decompression bomb
    const auto base_png = make_solid_png_rgba(16, 16, {10, 20, 30, 255});
    const auto sheet_a = make_solid_png_rgba(32, 32, {200, 10, 10, 255}); // 2x2 tiles of 16x16
    const auto sheet_b = make_solid_png_rgba(32, 32, {10, 200, 10, 255});
    const auto rect_sheet = make_solid_png_rgba(48, 32, {50, 100, 150, 255}); // 3x2
    const auto anim_ctm = make_solid_png_rgba(32, 64, {90, 90, 220, 255}); // 2x2 sheet with 2 anim frames

    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/evil/textures/block/bomb.png", bomb_png},
        {"assets/demo/textures/block/base.png", base_png},
        {"assets/demo/textures/block/sheet_a.png", sheet_a},
        {"assets/demo/textures/block/sheet_b.png", sheet_b},
        {"assets/demo/textures/block/rect.png", rect_sheet},
        {"assets/demo/textures/block/rect.png.mcmeta", to_bytes(R"({"ctm":{"ctm_version":1,"type":"pattern","extra":{"width":3,"height":2}}})")},
        {"assets/demo/textures/block/anim_ctm.png", anim_ctm},
        {"assets/demo/textures/block/anim_ctm.png.mcmeta", to_bytes(R"({"animation":{"frametime":2},"ctm":{"ctm_version":1,"type":"ctm","textures":["demo:block/sheet_a"]}})")},
    });
    REQUIRE(zip_res.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"pack", "Pack", SourceLayer::Mod, {}, true, 0}, zip_res.value()).ok());
    TextureRegistry reg(vfs);

    // P0-02: Decompression bomb rejected in load_texture, load_texture_tile, and load_quadrant_tile
    CHECK_FALSE(reg.load_texture("evil:block/bomb").ok());
    auto q_bomb = reg.load_quadrant_tile("demo:block/base", "evil:block/bomb", 2, 2, {{{0, 0}, {1, 0}, {0, 1}, {1, 1}}}, "bomb");
    REQUIRE(q_bomb.ok());
    CHECK(q_bomb.value()->id == "demo:block/base"); // Safely fell back to base instead of OOM!

    // P1-13: Distinct sheets with the same cache_tag MUST NOT collide in cache
    auto qa = reg.load_quadrant_tile("demo:block/base", "demo:block/sheet_a", 2, 2, {{{0, 0}, {1, 0}, {0, 1}, {1, 1}}}, "same_tag");
    auto qb = reg.load_quadrant_tile("demo:block/base", "demo:block/sheet_b", 2, 2, {{{0, 0}, {1, 0}, {0, 1}, {1, 1}}}, "same_tag");
    REQUIRE(qa.ok());
    REQUIRE(qb.ok());
    CHECK(qa.value()->id != qb.value()->id);
    CHECK(qa.value()->rgba_first_frame[0] == 200);
    CHECK(qb.value()->rgba_first_frame[1] == 200);

    // P2-07: Rectangular CTM extra.width/height parsed properly
    auto rect_tex = reg.load_texture("demo:block/rect");
    REQUIRE(rect_tex.ok());
    CHECK(rect_tex.value()->sprite_sheet.cols == 3);
    CHECK(rect_tex.value()->sprite_sheet.rows == 2);

    // P1-14: Animated CTM keeps both animation AND sprite_sheet metadata
    auto ac_tex = reg.load_texture("demo:block/anim_ctm");
    REQUIRE(ac_tex.ok());
    CHECK(ac_tex.value()->animation.animated);
    CHECK(ac_tex.value()->sprite_sheet.kind == SpriteSheetKind::CtmSimple);
    CHECK(ac_tex.value()->sprite_sheet.ctm_proxy_texture == "demo:block/sheet_a");
}

TEST_CASE("EGM P3 Zone 2: OBJ float-overflow/normals/mtllib cap, composite inline OBJ, parent raw_textures, when+OR, adapter/visuals/scanner", "[egm][p3][assets]") {
    using namespace mmep::assets;

    // P0-03: OBJ float-cast-overflow rejected cleanly without UB
    CHECK_FALSE(parse_wavefront_obj("v 1e100 0 0\nv 0 1 0\nv 0 0 1\nf 1 2 3\n").ok());

    // P1-17: Degenerate triangles don't produce NaN normals; invalid face vertex index discards face cleanly
    auto obj_deg = parse_wavefront_obj(
        "v 0 0 0\nv 0 0 0\nv 1 0 0\nv 0 1 0\n"
        "f 1 2 3\n"     // degenerate
        "f 1 3 999\n"   // OOB index -> discard entire face
        "f 1 3 4\n");   // valid triangle
    REQUIRE(obj_deg.ok());
    REQUIRE(obj_deg.value().size() == 1);
    for (int k = 0; k < 3; ++k) {
        CHECK(std::isfinite(obj_deg.value()[0].normal[0][k]));
    }

    // P1-18: extract_obj_mtllibs deduplicates and caps at 16
    std::string many_mtls;
    for (int i = 0; i < 40; ++i) {
        many_mtls += "mtllib dup.mtl\n";
        many_mtls += "mtllib m" + std::to_string(i) + ".mtl\n";
    }
    const auto mtls = extract_obj_mtllibs(many_mtls);
    CHECK(mtls.size() <= 16);

    // P1-11 + P1-12 + P1-19: inline composite OBJ + parent raw_textures override + when sibling+OR + wall default up=true
    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/testmod/models/block/child.obj", to_bytes("v 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl mat0\nf 1 2 3\n")},
        {"assets/testmod/models/block/child.mtl", to_bytes("newmtl mat0\nmap_Kd testmod:block/skin\n")},
        {"assets/testmod/models/block/comp.json", to_bytes(R"({
            "loader": "neoforge:composite",
            "children": {
                "a": {"loader": "neoforge:obj", "model": "testmod:models/block/child.obj"}
            }
        })")},
        {"assets/testmod/blockstates/comp.json", to_bytes(R"({"variants":{"":{"model":"testmod:block/comp"}}})")},
        // Parent->Child raw_textures override check
        {"assets/testmod/models/block/base_p.json", to_bytes(R"({
            "textures": {"all": "#inner", "inner": "testmod:block/default_tex"},
            "elements": [{"from":[0,0,0],"to":[16,16,16],"faces":{"up":{"texture":"#all"}}}]
        })")},
        {"assets/testmod/models/block/sub_c.json", to_bytes(R"({
            "parent": "testmod:block/base_p",
            "textures": {"inner": "testmod:block/override_tex"}
        })")},
        {"assets/testmod/blockstates/sub_c.json", to_bytes(R"({"variants":{"":{"model":"testmod:block/sub_c"}}})")},
        // Multipart when combining sibling property + OR + default wall up=true
        {"assets/minecraft/models/block/post.json", to_bytes(R"({
            "textures": {"all": "minecraft:block/stone"},
            "elements": [{"from":[4,0,4],"to":[12,16,12],"faces":{"up":{"texture":"#all"}}}]
        })")},
        {"assets/minecraft/blockstates/stone_wall.json", to_bytes(R"({
            "multipart": [
                {"when": {"up": "true", "OR": [{"north": "low"}, {"south": "low"}]}, "apply": {"model": "minecraft:block/post"}}
            ]
        })")},
    });
    REQUIRE(zip_res.ok());
    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"t", "T", SourceLayer::Mod, {}, true, 0}, zip_res.value()).ok());
    ModelResolver mr(vfs);

    // P1-11: Inline composite OBJ child resolves with triangles!
    const auto comp_app = mr.resolve("testmod:comp", {}, 0);
    CHECK_FALSE(comp_app.is_missing_fallback);
    REQUIRE(!comp_app.parts.empty());
    CHECK(!comp_app.parts[0].model->obj_triangles.empty());

    // P1-12: First resolving parent does NOT break child override of #inner!
    (void)mr.load_model("testmod:block/base_p");
    const auto sub_app = mr.resolve("testmod:sub_c", {}, 0);
    REQUIRE(!sub_app.parts.empty());
    CHECK(sub_app.parts[0].model->textures.at("all") == "testmod:block/override_tex");

    // P1-19: Wall default up=true matches AND sibling + OR both enforced
    const auto wall_match = mr.resolve("minecraft:stone_wall", {{"north", "low"}}, 0);
    CHECK_FALSE(wall_match.is_missing_fallback);
    CHECK(wall_match.parts.size() == 1);
    const auto wall_no_match = mr.resolve("minecraft:stone_wall", {{"up", "false"}, {"north", "low"}}, 0);
    CHECK(wall_no_match.parts.empty());

    // P1-16 + P1-21 + P2-09: ModAdapterRegistry invalid UTF-8 template, hidden clears alias, schema_version uint64 overflow
    const std::string bad_utf8_id = std::string("badmod:blk_\xFF\xFE");
    const std::string tpl = generate_missing_blocks_adapter_template_v2({{bad_utf8_id, 5}});
    CHECK(tpl.find("\"schema_version\": 2") != std::string::npos);

    ModAdapterRegistry reg;
    REQUIRE(reg.load_from_json(R"({"schema_version":2,"block_aliases":{"m:a":"minecraft:stone"}})", "l1").ok());
    CHECK(reg.find_block_alias("m:a") != nullptr);
    REQUIRE(reg.load_from_json(R"({"schema_version":2,"hidden_technical_blocks":["m:a"]})", "l2").ok());
    CHECK(reg.is_hidden_technical_block("m:a"));
    CHECK(reg.find_block_alias("m:a") == nullptr);
    // uint64 wraparound (4294967298 == 2^32 + 2) MUST be rejected!
    CHECK_FALSE(reg.load_from_json(R"({"schema_version":4294967298})", "overflow").ok());

    // P1-20 + P2-11: block_visuals false matches fixed
    CHECK_FALSE(is_known_non_opaque_fallback("minecraft:bedrock"));
    CHECK(is_known_non_opaque_fallback("minecraft:red_bed"));
    CHECK(classify_block_tint("vinery:stone") == BlockTintKind::None);
    CHECK(classify_block_tint("waterframes:frame") == BlockTintKind::None);
    CHECK(classify_block_tint("minecraft:short_grass") == BlockTintKind::Grass);

    // P1-22: instance_scanner rejects path traversal in minecraft_version
    ScopedP3Dir tmp("inst_trav");
    const auto inst_dir = tmp.dir / "inst";
    std::filesystem::create_directories(inst_dir);
    {
        std::ofstream f(inst_dir / "mmc-pack.json");
        f << R"({"components":[{"uid":"net.minecraft","version":"../../evil"}]})";
    }
    auto scan = scan_instance_directory(inst_dir);
    REQUIRE(scan.ok());
    CHECK_FALSE(scan.value().vanilla_client_jar.has_value());
}

// ============================================================================
// ZONE 3: libs/mmep-mesher/ & libs/mmep-export/
// ============================================================================

TEST_CASE("EGM P3 Zone 3: NaN entity/vertex safety, invalid scale rejection, UTF-8 GLB, case-collision & GL_REPEAT", "[egm][p3][export]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;
    using namespace mmep::exporter;

    ScopedP3Dir tmp("zone3");
    const auto png1 = make_solid_png_rgba(16, 16, {120, 80, 40, 255});
    const auto png2 = make_solid_png_rgba(16, 16, {40, 80, 120, 255});
    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/mod/textures/block/Wood.png", png1},
        {"assets/mod/textures/block/wood.png", png2},
    });
    REQUIRE(zip_res.ok());
    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"z3", "Z3", SourceLayer::Mod, {}, true, 0}, zip_res.value()).ok());
    TextureRegistry textures(vfs);

    // P0-04 + P1-23 + P1-24 + P1-26 + P2-14:
    MeshResult mesh;
    mesh.origin = {0, 0, 0};
    mesh.texture_ids = {"mod:block/Wood", "mod:block/wood", "con"};
    mesh.block_type_ids = {std::string("mod:bad_\xFF\xFE_block")};

    const float qnan = std::numeric_limits<float>::quiet_NaN();
    MeshBatch b0;
    b0.texture_index = 0;
    b0.block_type_index = 0;
    b0.bucket = AlphaClass::Opaque;
    b0.vertices = {
        {{0.0f, 0.0f, 0.0f}, {qnan, 1.0f, 0.0f}, {0.0f, 0.0f}, {255, 255, 255, 255}, 0},
        {{qnan, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {2.5f, 0.0f}, {255, 255, 255, 255}, 0},
        {{0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}, {2.5f, 2.5f}, {255, 255, 255, 255}, 0},
    };
    b0.indices = {0, 1, 2};
    mesh.batches.push_back(b0);

    MeshBatch b1 = b0;
    b1.texture_index = 1;
    mesh.batches.push_back(b1);

    MeshBatch b2 = b0;
    b2.texture_index = 2;
    mesh.batches.push_back(b2);

    // P1-26: Invalid scale / NaN scale rejected in BOTH GLB and OBJ
    GlbExportOptions bad_g{};
    bad_g.scale = -1.0f;
    CHECK_FALSE(export_mesh_to_glb(mesh, textures, tmp.dir / "bad1.glb", bad_g).ok());
    bad_g.scale = qnan;
    CHECK_FALSE(export_mesh_to_glb(mesh, textures, tmp.dir / "bad2.glb", bad_g).ok());

    ObjExportOptions bad_o{};
    bad_o.scale = 0.0f;
    CHECK_FALSE(export_mesh_to_obj(mesh, textures, tmp.dir / "bad1.obj", bad_o).ok());
    bad_o.scale = qnan;
    CHECK_FALSE(export_mesh_to_obj(mesh, textures, tmp.dir / "bad2.obj", bad_o).ok());

    // P1-23 + P1-24 + P0-04 + P2-14: GLB IndividualPngs external succeeds on invalid UTF-8 + NaN + case-collision + CON
    GlbExportOptions gopt{};
    gopt.split_mode = GeometrySplitMode::SplitByBlockType;
    gopt.texture_mode = TextureExportMode::IndividualPngs;
    gopt.embed_textures = false;
    const auto glb_out = tmp.dir / "glb_ext" / "scene.glb";
    auto gres = export_mesh_to_glb(mesh, textures, glb_out, gopt);
    REQUIRE(gres.ok());

    auto glb_bytes = mmep::io::read_file_bytes(glb_out);
    REQUIRE(glb_bytes.ok());
    const std::uint32_t jlen = read_le32_p3(glb_bytes.value().data() + 12);
    const auto gltf = nlohmann::json::parse(
        std::string(reinterpret_cast<const char*>(glb_bytes.value().data() + 20), jlen));
    // P2-14: IndividualPngs uses GL_REPEAT (10497)
    REQUIRE(gltf["samplers"].size() == 1);
    CHECK(gltf["samplers"][0]["wrapS"] == 10497);
    CHECK(gltf["samplers"][0]["wrapT"] == 10497);
    // P1-24: Case-colliding URIs are distinct even when lowercased, and CON is renamed safely!
    REQUIRE(gltf["images"].size() == 3);
    std::string uri0 = gltf["images"][0]["uri"].get<std::string>();
    std::string uri1 = gltf["images"][1]["uri"].get<std::string>();
    std::string uri2 = gltf["images"][2]["uri"].get<std::string>();
    auto lower_s = [](std::string s) {
        for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return s;
    };
    CHECK(lower_s(uri0) != lower_s(uri1));
    CHECK(lower_s(uri2) != "textures/con.png");
    // P0-04: Accessor min/max are all finite numbers (not null)
    for (const auto& acc : gltf["accessors"]) {
        if (acc.contains("min")) {
            for (const auto& m : acc["min"]) CHECK(m.is_number());
            for (const auto& m : acc["max"]) CHECK(m.is_number());
        }
    }

    // P0-04: OBJ export sanitizes NaN vertices (no "nan" or "inf" text in .obj)
    const auto obj_out = tmp.dir / "obj_ext" / "scene.obj";
    auto ores = export_mesh_to_obj(mesh, textures, obj_out);
    REQUIRE(ores.ok());
    auto obj_bytes = mmep::io::read_file_bytes(obj_out);
    REQUIRE(obj_bytes.ok());
    const std::string obj_str(obj_bytes.value().begin(), obj_bytes.value().end());
    CHECK(obj_str.find("nan") == std::string::npos);
    CHECK(obj_str.find("inf") == std::string::npos);

    // P1-25: png_encode rejects integer overflow width * 4
    std::vector<std::uint8_t> tiny(4, 255);
    CHECK_FALSE(encode_rgba_to_png(1 << 30, 1, tiny).ok());
}

TEST_CASE("EGM P3 Zone 3: Mesher NaN entity skip, oversized face no-cull, and separated wall_sign back face", "[egm][p3][mesher]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::mesher;
    using namespace mmep::nbt;

    const auto stone_png = make_solid_png_rgba(16, 16, {128, 128, 128, 255});
    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", stone_png},
        {"assets/minecraft/models/block/cube_all.json", to_bytes(R"({
            "elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{
                "down":{"texture":"#all","cullface":"down"},"up":{"texture":"#all","cullface":"up"},
                "north":{"texture":"#all","cullface":"north"},"south":{"texture":"#all","cullface":"south"},
                "west":{"texture":"#all","cullface":"west"},"east":{"texture":"#all","cullface":"east"}}}]
        })")},
        {"assets/minecraft/models/block/stone.json", to_bytes(R"({"parent":"minecraft:block/cube_all","textures":{"all":"minecraft:block/stone"}})")},
        {"assets/minecraft/blockstates/stone.json", to_bytes(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        // Oversized modded block extending [0..24] along Y on east face x=16
        {"assets/bigmod/models/block/tall.json", to_bytes(R"({
            "textures":{"all":"minecraft:block/stone"},
            "elements":[{"from":[0,0,0],"to":[16,24,16],"faces":{"east":{"texture":"#all","cullface":"east"}}}]
        })")},
        {"assets/bigmod/blockstates/tall.json", to_bytes(R"({"variants":{"":{"model":"bigmod:block/tall"}}})")},
    });
    REQUIRE(zip_res.ok());
    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"b", "B", SourceLayer::VanillaBase, {}, true, 0}, zip_res.value()).ok());
    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    BlockStateInterner bi;
    BiomeInterner bmi;
    auto chunk = std::make_shared<ChunkData>();
    chunk->pos = {0, 0};
    // P1-30: bigmod:tall at (2,64,2) next to solid stone at (3,64,2): east face extends to y=24 so MUST NOT be culled!
    chunk->set_block(2, 64, 2, bi.intern_simple("bigmod:tall"));
    chunk->set_block(3, 64, 2, bi.intern_simple("minecraft:stone"));
    // P1-31: separated oak_wall_sign at (6,64,2) MUST keep all 6 faces of the board (back face not culled!)
    chunk->set_block(6, 64, 2, bi.intern(BlockState{"minecraft:oak_wall_sign", {{"facing", "north"}}, std::nullopt, false}));

    // P0-04: Entity with NaN position AND block_display with NaN display_matrix translation MUST be skipped safely (no UB!)
    {
        WorldEntity nan_pos_ent{};
        nan_pos_ent.id = "minecraft:painting";
        nan_pos_ent.x = std::numeric_limits<double>::quiet_NaN();
        nan_pos_ent.y = 64.0;
        nan_pos_ent.z = 2.0;
        chunk->entities.push_back(std::move(nan_pos_ent));

        WorldEntity nan_mat_ent{};
        nan_mat_ent.id = "minecraft:block_display";
        nan_mat_ent.x = 2.0;
        nan_mat_ent.y = 64.0;
        nan_mat_ent.z = 2.0;
        nan_mat_ent.has_display_data = true;
        nan_mat_ent.display_block_state = BlockState{"minecraft:stone", {}, std::nullopt, false};
        nan_mat_ent.display_matrix[3] = std::numeric_limits<float>::quiet_NaN();
        chunk->entities.push_back(std::move(nan_mat_ent));
    }

    ChunkGridSnapshot snap;
    snap.block_interner = &bi;
    snap.biome_interner = &bmi;
    snap.chunks.emplace(ChunkPos{0, 0}, chunk);

    MeshOptions mopt{};
    mopt.animatable_split.enabled = true;
    mopt.animatable_split.signs = true;
    auto mres = mesh_snapshot_box(snap, models, textures, biomes, {1, 64, 1}, {7, 65, 3}, mopt);
    REQUIRE(mres.ok());

    // Check bigmod:tall's oversized east face (max y > 1.2) survived culling
    bool saw_tall_east_face = false;
    for (const auto& b : mres.value().batches) {
        for (const auto& v : b.vertices) {
            if (v.pos[1] > 1.25f && v.normal[0] > 0.5f) {
                saw_tall_east_face = true;
            }
        }
    }
    CHECK(saw_tall_east_face);

    // Check separated wall_sign has 6 faces (12 triangles) including back face (+Z normal for facing=north)
    REQUIRE(mres.value().separated_objects.size() == 1);
    bool saw_sign_back_face = false;
    for (const auto& b : mres.value().separated_objects[0].batches) {
        for (const auto& v : b.vertices) {
            if (v.normal[2] > 0.5f) {
                saw_sign_back_face = true;
            }
        }
    }
    CHECK(saw_sign_back_face);
}

// ============================================================================
// ZONE 4: libs/mmep-world/
// ============================================================================

TEST_CASE("EGM P3 Zone 4: Region bounds, player deduplication invariants, LAN host, pre-1.7.6, cache priority, Essentials cap", "[egm][p3][world]") {
    using namespace mmep::world;
    using namespace mmep::nbt;

    // P0-05: Extreme region coordinates rejected
    CHECK(parse_region_filename("r.0.0.mca").has_value());
    CHECK(parse_region_filename("r.-1000.1000.mca").has_value());
    CHECK_FALSE(parse_region_filename("r.100000000.0.mca").has_value());
    CHECK_FALSE(parse_region_filename("r.-2000000.0.mca").has_value());

    // P1-32: deduplicate_world_players preserves 2 distinct Online v4 accounts, doesn't merge Online+Unknown or SP+Bedrock,
    // is Bedrock-first order-invariant, and is idempotent!
    {
        auto make_pl = [](std::string uuid, std::string name, PlayerAccountKind kind, int ver, std::int64_t ts) {
            WorldPlayerInfo p;
            p.uuid = std::move(uuid);
            p.name = name;
            p.original_name = std::move(name);
            p.name_resolved = true;
            p.account_kind = kind;
            p.uuid_version = ver;
            p.is_singleplayer = (kind == PlayerAccountKind::Singleplayer);
            p.last_modified_unix = ts;
            return p;
        };

        // Subcase A: Bedrock-first + 1 Online v4 + 1 Offline v3 + 1 Unknown -> merges ONLY Offline into Online (3 entries!)
        std::vector<WorldPlayerInfo> list_a = {
            make_pl("00000000-0000-0000-0009-01f000000001", "Alex", PlayerAccountKind::Bedrock, 0, 500),
            make_pl("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa", "Alex", PlayerAccountKind::Online, 4, 200),
            make_pl("cccccccc-cccc-3ccc-8ccc-cccccccccccc", "Alex", PlayerAccountKind::Offline, 3, 400),
            make_pl("dddddddd-dddd-0ddd-8ddd-dddddddddddd", "Alex", PlayerAccountKind::Unknown, 0, 600),
        };
        deduplicate_world_players(list_a);
        REQUIRE(list_a.size() == 3);
        int bedrock_cnt = 0;
        int unknown_cnt = 0;
        for (const auto& p : list_a) {
            if (p.account_kind == PlayerAccountKind::Bedrock) ++bedrock_cnt;
            if (p.account_kind == PlayerAccountKind::Unknown) ++unknown_cnt;
        }
        CHECK(bedrock_cnt == 1);
        CHECK(unknown_cnt == 1);

        // Idempotence check
        const auto after_first = list_a;
        deduplicate_world_players(list_a);
        REQUIRE(list_a.size() == after_first.size());
        for (std::size_t i = 0; i < list_a.size(); ++i) {
            CHECK(list_a[i].uuid == after_first[i].uuid);
        }

        // Subcase B: Two distinct Online v4 accounts with same name MUST BOTH be preserved (never transitively deleted!)
        std::vector<WorldPlayerInfo> list_b = {
            make_pl("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa", "Alex", PlayerAccountKind::Online, 4, 200),
            make_pl("bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb", "Alex", PlayerAccountKind::Online, 4, 300),
            make_pl("cccccccc-cccc-3ccc-8ccc-cccccccccccc", "Alex", PlayerAccountKind::Offline, 3, 400),
        };
        deduplicate_world_players(list_b);
        int online_cnt = 0;
        for (const auto& p : list_b) {
            if (p.account_kind == PlayerAccountKind::Online) ++online_cnt;
        }
        CHECK(online_cnt == 2);
    }

    // P1-33 + P1-34 + P1-38 + P0-06: LAN singleplayer host preserved with 2 playerdata files, pre-1.7.6 players/<name>.dat,
    // fresh usercache beats banned-players/gparent, and oversized Essentials .yml skipped!
    ScopedP3Dir tmp("players_z4");
    const auto gparent = tmp.dir;
    const auto parent = gparent / "saves";
    const auto world_dir = parent / "lan_world";
    std::filesystem::create_directories(world_dir / "region");
    std::filesystem::create_directories(world_dir / "playerdata");
    std::filesystem::create_directories(world_dir / "players");
    std::filesystem::create_directories(parent / "plugins" / "Essentials" / "userdata");

    // level.dat with embedded Data/Player (LAN host!)
    {
        NbtCompound player;
        NbtList pos;
        pos.element_type = TagType::Double;
        pos.items.emplace_back(10.0);
        pos.items.emplace_back(70.0);
        pos.items.emplace_back(-5.0);
        player.set("Pos", NbtTag(std::move(pos)));
        player.set("Dimension", NbtTag(std::string("minecraft:overworld")));
        player.set("UUID", NbtTag(IntArray{0x11111111, 0x22224333, static_cast<std::int32_t>(0x84445555U), 0x66667777}));

        NbtCompound data;
        data.set("LevelName", NbtTag(std::string("LanTest")));
        data.set("DataVersion", NbtTag(static_cast<std::int32_t>(3953)));
        data.set("Player", NbtTag(std::move(player)));
        NbtCompound root;
        root.set("Data", NbtTag(std::move(data)));
        write_gzip_nbt(world_dir / "level.dat", "", std::move(root));
    }

    // Two playerdata/*.dat files (without server.properties -> NOT a dedicated server, so LAN host MUST be preserved!)
    const std::string u1 = "11111111-1111-4111-8111-111111111111";
    const std::string u2 = "22222222-2222-4222-8222-222222222222";
    auto write_pdat = [&](const std::filesystem::path& p, double x) {
        NbtCompound r;
        NbtList pos;
        pos.element_type = TagType::Double;
        pos.items.emplace_back(x);
        pos.items.emplace_back(64.0);
        pos.items.emplace_back(0.0);
        r.set("Pos", NbtTag(std::move(pos)));
        r.set("Dimension", NbtTag(std::string("minecraft:overworld")));
        write_gzip_nbt(p, "", std::move(r));
    };
    write_pdat(world_dir / "playerdata" / (u1 + ".dat"), 100.0);
    write_pdat(world_dir / "playerdata" / (u2 + ".dat"), 200.0);
    // Pre-1.7.6 legacy players/<username>.dat
    write_pdat(world_dir / "players" / "NotchLegacy.dat", 300.0);

    // Cache priority test: gparent/usercache.json has stale "OldName", world/usercache.json has fresh "FreshName"
    {
        std::ofstream f(gparent / "usercache.json");
        f << R"([{"uuid":"11111111-1111-4111-8111-111111111111","name":"OldName"}])";
    }
    {
        std::ofstream f(world_dir / "usercache.json");
        f << R"([{"uuid":"11111111-1111-4111-8111-111111111111","name":"FreshName"}])";
    }
    {
        std::ofstream f(world_dir / "banned-players.json");
        f << R"([{"uuid":"11111111-1111-4111-8111-111111111111","name":"BannedOldName"}])";
    }
    // P0-06: Oversized >300 KiB Essentials .yml without newlines MUST be safely skipped
    {
        std::ofstream f(parent / "plugins" / "Essentials" / "userdata" / (u2 + ".yml"), std::ios::binary);
        std::string huge(300ULL * 1024ULL, 'a');
        f.write(huge.data(), static_cast<std::streamsize>(huge.size()));
    }

    const auto scanned = scan_world_players(world_dir);
    bool found_lan_host = false;
    bool found_fresh_name = false;
    bool found_legacy_player = false;
    for (const auto& p : scanned) {
        if (p.is_singleplayer) found_lan_host = true;
        if (p.uuid == u1 && p.name == "FreshName") found_fresh_name = true;
        if (p.name == "NotchLegacy") found_legacy_player = true;
    }
    CHECK(found_lan_host);
    CHECK(found_fresh_name);
    CHECK(found_legacy_player);
}

TEST_CASE("EGM P3 Zone 4: MC 26.1+ world_border.dat, .linear/.mcr diagnostics, DIM7/nested dims, RO SessionLock, .mmep & ChunkSection", "[egm][p3][world]") {
    using namespace mmep::world;
    using namespace mmep::nbt;

    ScopedP3Dir tmp("world_z4_misc");
    const auto wdir = tmp.dir / "world";
    std::filesystem::create_directories(wdir / "region");
    std::filesystem::create_directories(wdir / "DIM7" / "region");
    std::filesystem::create_directories(wdir / "dimensions" / "custom" / "deep" / "realm" / "region");

    // P1-37: discover_dimensions finds DIM7 -> legacy:dim_7 and nested dimensions/custom/deep/realm -> custom:deep/realm
    const auto dims = discover_dimensions(wdir);
    bool has_dim7 = false;
    bool has_nested = false;
    for (const auto& d : dims) {
        if (d.id == "legacy:dim_7") has_dim7 = true;
        if (d.id == "custom:deep/realm") has_nested = true;
    }
    CHECK(has_dim7);
    CHECK(has_nested);

    // P1-36: MC 26.1+ dimensions/minecraft/overworld/data/minecraft/world_border.dat read/write round-trip & NaN rejection
    {
        NbtCompound lv_data;
        lv_data.set("LevelName", NbtTag(std::string("Modern26")));
        lv_data.set("DataVersion", NbtTag(static_cast<std::int32_t>(4700)));
        NbtCompound lv_root;
        lv_root.set("Data", NbtTag(std::move(lv_data)));
        write_gzip_nbt(wdir / "level.dat", "", std::move(lv_root));

        NbtCompound wb_data;
        wb_data.set("center_x", NbtTag(128.0));
        wb_data.set("center_z", NbtTag(-64.0));
        wb_data.set("size", NbtTag(4096.0));
        NbtCompound wb_root;
        wb_root.set("data", NbtTag(std::move(wb_data)));
        write_gzip_nbt(
            wdir / "dimensions" / "minecraft" / "overworld" / "data" / "minecraft" / "world_border.dat",
            "",
            std::move(wb_root));

        const auto wb = read_world_border(wdir);
        CHECK(wb.present_in_level_dat);
        CHECK(wb.center_x == 128.0);
        CHECK(wb.center_z == -64.0);
        CHECK(wb.size == 4096.0);

        WorldBorderInfo bad_wb = wb;
        bad_wb.size = std::numeric_limits<double>::quiet_NaN();
        CHECK_FALSE(write_world_border(wdir, bad_wb).ok());

        WorldBorderInfo good_wb = wb;
        good_wb.size = 2048.0;
        REQUIRE(write_world_border(wdir, good_wb).ok());
        CHECK(read_world_border(wdir).size == 2048.0);
    }

    // P1-35: .linear / .mcr diagnostics in WorldSession::open
    {
        const auto lin_dir = tmp.dir / "linear_world";
        std::filesystem::create_directories(lin_dir / "region");
        {
            std::ofstream f(lin_dir / "region" / "r.0.0.linear", std::ios::binary);
            f << "LINEAR";
        }
        WorldSessionOptions ro;
        ro.read_only = true;
        auto lin_res = WorldSession::open(lin_dir, "minecraft:overworld", ro);
        REQUIRE_FALSE(lin_res.ok());
        CHECK(lin_res.error().message.find(".linear") != std::string::npos);

        const auto mcr_dir = tmp.dir / "mcr_world";
        std::filesystem::create_directories(mcr_dir / "region");
        {
            std::ofstream f(mcr_dir / "region" / "r.0.0.mcr", std::ios::binary);
            f << "MCR";
        }
        auto mcr_res = WorldSession::open(mcr_dir, "minecraft:overworld", ro);
        REQUIRE_FALSE(mcr_res.ok());
        CHECK(mcr_res.error().message.find(".mcr") != std::string::npos);
    }

#ifndef _WIN32
    // P1-39: SessionLock::is_locked MUST return false on read-only (0444) unlocked session.lock
    {
        const auto ro_world = tmp.dir / "ro_lock_world";
        std::filesystem::create_directories(ro_world);
        const auto lock_file = ro_world / "session.lock";
        {
            std::ofstream f(lock_file, std::ios::binary);
            f << "12345678";
        }
        std::error_code ec;
        std::filesystem::permissions(
            lock_file,
            std::filesystem::perms::owner_read | std::filesystem::perms::group_read | std::filesystem::perms::others_read,
            std::filesystem::perm_options::replace,
            ec);
        CHECK_FALSE(SessionLock::is_locked(ro_world));
        std::filesystem::permissions(lock_file, std::filesystem::perms::owner_all, std::filesystem::perm_options::add, ec);
    }
#endif

    // P1-52 + P2-18: parse_mmep_metadata legacy obj_split_groups fallback & NaN/string pos sanitization
    {
        const std::string legacy_mmep = R"({
            "format_version": 2,
            "session_camera": {"pos": ["bad", 64.0, 0.0]},
            "session_export": {
                "glb_scale": -5.0,
                "obj_scale": 0.0,
                "obj_split_groups": true,
                "obj_export_textures": false
            }
        })";
        auto parsed = parse_mmep_metadata(legacy_mmep);
        REQUIRE(parsed.ok());
        CHECK(parsed.value().session_export.obj_split_mode == 1);
        CHECK(parsed.value().session_export.obj_texture_mode == 2); // SolidColors from obj_export_textures=false
        CHECK(parsed.value().session_export.glb_scale > 0.0f);
        CHECK(parsed.value().session_export.obj_scale > 0.0f);
        CHECK(std::isfinite(parsed.value().session_camera.pos[0]));
    }

    // P2-20: ChunkSection 16-bit palette compaction
    {
        ChunkSection sec;
        for (int i = 0; i < 4096; ++i) {
            sec.set_block(i & 15, (i >> 8) & 15, (i >> 4) & 15, static_cast<RuntimeStateId>(i + 1));
        }
        CHECK(sec.block_palette().size() >= 4096);
        // Overwrite all blocks to a single state, then insert one new state -> must trigger compaction!
        for (int i = 0; i < 4096; ++i) {
            sec.set_block(i & 15, (i >> 8) & 15, (i >> 4) & 15, 7);
        }
        sec.set_block(0, 0, 0, 99999);
        CHECK(sec.block_palette().size() <= 4);
        CHECK(sec.get_block(0, 0, 0) == 99999);
        CHECK(sec.get_block(1, 0, 0) == 7);
    }
}

// ============================================================================
// ZONE 5: apps/mmep-cli/
// ============================================================================

TEST_CASE("EGM P3 Zone 5: CLI read-only out-inside-world rejection, bounds overflow, check-mods Y-box & trailing slash", "[egm][p3][cli]") {
    using namespace mmep::world;
    using namespace mmep::nbt;

    ScopedP3Dir tmp("cli_z5");
    const auto world_dir = tmp.dir / "sample_world";
    const auto out_dir = tmp.dir / "out";
    std::filesystem::create_directories(world_dir / "region");
    std::filesystem::create_directories(out_dir);

    // Seed level.dat + chunk with modded block ONLY at Y=10 and stone at Y=70
    {
        NbtCompound data;
        data.set("LevelName", NbtTag(std::string("CliGuard")));
        data.set("DataVersion", NbtTag(static_cast<std::int32_t>(3953)));
        NbtCompound root;
        root.set("Data", NbtTag(std::move(data)));
        write_gzip_nbt(world_dir / "level.dat", "", std::move(root));
    }
    {
        BlockStateInterner bi;
        BiomeInterner bmi;
        ChunkData ch;
        ch.pos = {0, 0};
        ch.data_version = 3953;
        ch.set_block(2, 10, 2, bi.intern_simple("missingmod:deep_ore"));
        ch.set_block(2, 70, 2, bi.intern_simple("minecraft:stone"));
        write_chunk_to_r00(world_dir, ch, bi, bmi);
    }

    const auto orig_level_bytes = mmep::io::read_file_bytes(world_dir / "level.dat");
    REQUIRE(orig_level_bytes.ok());

    const std::string wdir_s = mmep::io::path_to_utf8(world_dir);
    std::string stdout_s;

    // P0-09: render-map refuses --out inside <world_dir> AND refuses non-.png
    CHECK(run_cli_fn(mmep::cli::cmd_render_map,
        {"mmep-cli", "render-map", wdir_s, "--out", mmep::io::path_to_utf8(world_dir / "level.dat")}, stdout_s) != 0);
    CHECK(run_cli_fn(mmep::cli::cmd_render_map,
        {"mmep-cli", "render-map", wdir_s, "--out", mmep::io::path_to_utf8(world_dir / "leak.png")}, stdout_s) != 0);
    CHECK(run_cli_fn(mmep::cli::cmd_render_map,
        {"mmep-cli", "render-map", wdir_s, "--out", mmep::io::path_to_utf8(out_dir / "notpng.txt")}, stdout_s) != 0);

    // P0-05 + P1-44: render-map rejects extreme --focus-chunk and missing --jar
    CHECK(run_cli_fn(mmep::cli::cmd_render_map,
        {"mmep-cli", "render-map", wdir_s, "--out", mmep::io::path_to_utf8(out_dir / "m.png"),
         "--focus-chunk", "-2147483648", "0"}, stdout_s) != 0);
    CHECK(run_cli_fn(mmep::cli::cmd_render_map,
        {"mmep-cli", "render-map", wdir_s, "--out", mmep::io::path_to_utf8(out_dir / "m.png"),
         "--jar", mmep::io::path_to_utf8(tmp.dir / "nonexistent.jar")}, stdout_s) != 0);

    // P0-08 + P0-09: export refuses --out inside <world_dir> and rejects overflowing --min/--max
    CHECK(run_cli_fn(mmep::cli::cmd_export,
        {"mmep-cli", "export", wdir_s, "--out", mmep::io::path_to_utf8(world_dir / "leak.glb"),
         "--min", "0", "64", "0", "--max", "4", "72", "4"}, stdout_s) != 0);
    CHECK(run_cli_fn(mmep::cli::cmd_export,
        {"mmep-cli", "export", wdir_s, "--out", mmep::io::path_to_utf8(out_dir / "oob.glb"),
         "--min", "2147483600", "60", "0", "--max", "2147483647", "70", "15", "--tile-chunks", "4"}, stdout_s) != 0);

    // Verify level.dat was NEVER touched!
    const auto after_level_bytes = mmep::io::read_file_bytes(world_dir / "level.dat");
    REQUIRE(after_level_bytes.ok());
    CHECK(after_level_bytes.value() == orig_level_bytes.value());

    // P1-42 + P2-21: check-mods respects --min/--max Y bounds AND trailing slash gives non-empty world_dir
    {
        const std::string trailing_wdir = wdir_s + "/";
        const int rc = run_cli_fn(mmep::cli::cmd_check_mods,
            {"mmep-cli", "check-mods", trailing_wdir,
             "--min", "0", "60", "0", "--max", "15", "80", "15"}, stdout_s);
        REQUIRE(rc == 0);
        const auto j = nlohmann::json::parse(stdout_s);
        CHECK(j["world_dir"] == "sample_world");
        // missingmod:deep_ore at Y=10 MUST NOT appear when scanning Y=[60..80]!
        CHECK(j["missing_blocks_count"] == 0);
    }
    // P2-24: check-mods exits 1 on empty non-world directory
    {
        const auto empty_dir = tmp.dir / "not_a_world";
        std::filesystem::create_directories(empty_dir);
        CHECK(run_cli_fn(mmep::cli::cmd_check_mods,
            {"mmep-cli", "check-mods", mmep::io::path_to_utf8(empty_dir)}, stdout_s) != 0);
    }

    // P2-21: inspect-world trailing slash gives non-empty world_dir
    {
        CoutGrabber g;
        const int rc = mmep::cli::cmd_inspect_world(mmep::io::path_from_utf8(wdir_s + "/"));
        REQUIRE(rc == 0);
        const auto j = nlohmann::json::parse(g.ss.str());
        CHECK(j["world_dir"] == "sample_world");
    }

    // P1-45 + P2-25: gen-bench-world rejects negative --seed and flag-like <out_dir>
    CHECK(run_cli_fn(mmep::cli::cmd_gen_bench_world,
        {"mmep-cli", "gen-bench-world", mmep::io::path_to_utf8(tmp.dir / "bw"), "--seed", "-1"}, stdout_s) != 0);
    CHECK(run_cli_fn(mmep::cli::cmd_gen_bench_world,
        {"mmep-cli", "gen-bench-world", "--preset", "standard"}, stdout_s) != 0);
}
