// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <catch2/catch_test_macros.hpp>

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/mod_adapter.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/mod_codecs/mod_codec.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/world_metadata.hpp"

#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace mmep;

namespace {

std::vector<std::uint8_t> make_png_bytes(int w, int h, const std::vector<std::uint8_t>& rgba) {
    std::vector<std::uint8_t> out;
    auto cb = [](void* ctx, void* data, int size) {
        auto* vec = static_cast<std::vector<std::uint8_t>*>(ctx);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        vec->insert(vec->end(), bytes, bytes + size);
    };
    const int ok = stbi_write_png_to_func(cb, &out, w, h, 4, rgba.data(), w * 4);
    REQUIRE(ok != 0);
    return out;
}

std::vector<std::uint8_t> make_solid_png(int w, int h, std::array<std::uint8_t, 4> rgba) {
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL);
    for (std::size_t i = 0; i < buf.size(); i += 4) {
        buf[i + 0] = rgba[0];
        buf[i + 1] = rgba[1];
        buf[i + 2] = rgba[2];
        buf[i + 3] = rgba[3];
    }
    return make_png_bytes(w, h, buf);
}

std::vector<std::uint8_t> make_grid_png(
    int cols,
    int rows,
    int tile_w,
    int tile_h) {
    const int w = cols * tile_w;
    const int h = rows * tile_h;
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL, 255);
    for (int ty = 0; ty < rows; ++ty) {
        for (int tx = 0; tx < cols; ++tx) {
            const std::uint8_t r = static_cast<std::uint8_t>(20 + tx * 40);
            const std::uint8_t g = static_cast<std::uint8_t>(30 + ty * 45);
            const std::uint8_t b = static_cast<std::uint8_t>(100 + (tx + ty) * 15);
            for (int y = 0; y < tile_h; ++y) {
                for (int x = 0; x < tile_w; ++x) {
                    const std::size_t idx =
                        (static_cast<std::size_t>(ty * tile_h + y) * static_cast<std::size_t>(w) +
                         static_cast<std::size_t>(tx * tile_w + x)) * 4ULL;
                    buf[idx + 0] = r;
                    buf[idx + 1] = g;
                    buf[idx + 2] = b;
                    buf[idx + 3] = 255;
                }
            }
        }
    }
    return make_png_bytes(w, h, buf);
}

std::vector<std::uint8_t> str_bytes(std::string_view s) {
    return std::vector<std::uint8_t>(s.begin(), s.end());
}

std::vector<std::uint8_t> serialize_nbt_compound(nbt::NbtCompound comp) {
    nbt::NamedTag named{"", nbt::NbtTag(std::move(comp))};
    auto res = nbt::serialize_nbt(named);
    REQUIRE(res.ok());
    return std::move(res.value());
}

} // namespace

TEST_CASE("ModCodecs: Fusion and CTM spritesheets crop cleanly and extract isolated tiles",
          "[mod_codecs][assets][fusion][ctm]") {
    const auto pieced_png = make_grid_png(5, 1, 16, 16);
    const auto horiz_png = make_grid_png(4, 1, 16, 16);
    const auto pattern_png = make_grid_png(2, 2, 16, 16);

    const std::string pieced_meta = R"({"fusion":{"type":"connecting","layout":"pieced"}})";
    const std::string horiz_meta  = R"({"fusion":{"type":"connecting","layout":"horizontal"}})";
    const std::string pat_meta    = R"({"ctm":{"ctm_version":1,"type":"pattern","extra":{"size":2}}})";

    auto z = io::create_zip_in_memory({
        {"assets/demo/textures/block/wall_pieced.png", pieced_png},
        {"assets/demo/textures/block/wall_pieced.png.mcmeta", str_bytes(pieced_meta)},
        {"assets/demo/textures/block/beam_h.png", horiz_png},
        {"assets/demo/textures/block/beam_h.png.mcmeta", str_bytes(horiz_meta)},
        {"assets/demo/textures/block/mural.png", pattern_png},
        {"assets/demo/textures/block/mural.png.mcmeta", str_bytes(pat_meta)},
        {"assets/demo/blockstates/beam_h.json", str_bytes(R"({"variants":{"":{"model":"demo:block/beam_h"}}})")},
        {"assets/demo/models/block/beam_h.json", str_bytes(R"({
            "loader": "fusion:model",
            "type": "fusion:connecting",
            "textures": {"all": "demo:block/beam_h"},
            "elements": [{
                "from": [0,0,0], "to": [16,16,16],
                "faces": {
                    "down": {"texture": "#all"}, "up": {"texture": "#all"},
                    "north": {"texture": "#all"}, "south": {"texture": "#all"},
                    "west": {"texture": "#all"}, "east": {"texture": "#all"}
                }
            }]
        })")},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"m", "Demo", assets::SourceLayer::Mod, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    // 1. Default crop extracts clean 16x16 tile (0,0) instead of squashed 80x16 spritesheet
    auto pieced = textures.load_texture("demo:block/wall_pieced");
    REQUIRE(pieced.ok());
    CHECK(pieced.value()->full_width == 80);
    CHECK(pieced.value()->full_height == 16);
    CHECK(pieced.value()->frame_width == 16);
    CHECK(pieced.value()->frame_height == 16);
    CHECK(pieced.value()->sprite_sheet.kind == assets::SpriteSheetKind::FusionConnecting);
    CHECK(pieced.value()->sprite_sheet.cols == 5);
    CHECK(pieced.value()->rgba_first_frame[0] == 20);

    // 2. Sub-tile extraction returns exact isolated pixels for tile (2,0) & (1,1)
    auto tile2 = textures.load_texture_tile("demo:block/wall_pieced", 2, 0);
    REQUIRE(tile2.ok());
    CHECK(tile2.value()->frame_width == 16);
    CHECK(tile2.value()->frame_height == 16);
    CHECK(tile2.value()->rgba_first_frame[0] == 20 + 2 * 40);

    auto pat11 = textures.load_texture_tile("demo:block/mural", 1, 1);
    REQUIRE(pat11.ok());
    CHECK(pat11.value()->rgba_first_frame[0] == 20 + 1 * 40);
    CHECK(pat11.value()->rgba_first_frame[1] == 30 + 1 * 45);

    // 3. ConnectedTexturesCodec selects distinct connected tiles across 3 horizontal blocks in a row
    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};
    const auto beam_id = binterner.intern(world::BlockState{"demo:beam_h", {}, {}});
    chunk->set_block(4, 64, 4, beam_id);
    chunk->set_block(5, 64, 4, beam_id);
    chunk->set_block(6, 64, 4, beam_id);

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {4, 64, 4}, {6, 64, 4});
    REQUIRE(mesh.ok());
    // Should reference base tile AND connected sub-tiles (#1_0, #2_0, #3_0)!
    bool found_middle = false;
    for (const auto& tid : mesh.value().texture_ids) {
        if (tid.find("#2_0") != std::string::npos) {
            found_middle = true;
        }
    }
    CHECK(found_middle);
}

TEST_CASE("ModCodecs: Chromatic autumn leaves skip default green biome tint while grayscale leaves keep tint",
          "[mod_codecs][assets][tint]") {
    const auto gray_leaf_png   = make_solid_png(16, 16, {145, 145, 145, 255});
    const auto orange_leaf_png = make_solid_png(16, 16, {185, 92, 32, 255});

    const std::string leaves_parent = R"({
        "elements": [{
            "from": [0,0,0], "to": [16,16,16],
            "faces": {
                "up": {"texture": "#all", "tintindex": 0},
                "down": {"texture": "#all", "tintindex": 0},
                "north": {"texture": "#all", "tintindex": 0},
                "south": {"texture": "#all", "tintindex": 0},
                "west": {"texture": "#all", "tintindex": 0},
                "east": {"texture": "#all", "tintindex": 0}
            }
        }]
    })";

    auto z = io::create_zip_in_memory({
        {"assets/minecraft/models/block/leaves.json", str_bytes(leaves_parent)},
        {"assets/regions_unexplored/textures/block/maple_leaves.png", gray_leaf_png},
        {"assets/regions_unexplored/textures/block/orange_maple_leaves.png", orange_leaf_png},
        {"assets/regions_unexplored/blockstates/maple_leaves.json",
         str_bytes(R"({"variants":{"":{"model":"regions_unexplored:block/maple_leaves"}}})")},
        {"assets/regions_unexplored/blockstates/orange_maple_leaves.json",
         str_bytes(R"({"variants":{"":{"model":"regions_unexplored:block/orange_maple_leaves"}}})")},
        {"assets/regions_unexplored/models/block/maple_leaves.json",
         str_bytes(R"({"parent":"minecraft:block/leaves","textures":{"all":"regions_unexplored:block/maple_leaves"}})")},
        {"assets/regions_unexplored/models/block/orange_maple_leaves.json",
         str_bytes(R"({"parent":"minecraft:block/leaves","textures":{"all":"regions_unexplored:block/orange_maple_leaves"}})")},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"m", "RU", assets::SourceLayer::Mod, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    auto t_gray = textures.load_texture("regions_unexplored:block/maple_leaves");
    auto t_orange = textures.load_texture("regions_unexplored:block/orange_maple_leaves");
    REQUIRE(t_gray.ok());
    REQUIRE(t_orange.ok());
    CHECK(t_gray.value()->is_grayscale);
    CHECK_FALSE(t_orange.value()->is_grayscale);

    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};
    chunk->set_block(2, 64, 2, binterner.intern(world::BlockState{"regions_unexplored:maple_leaves", {}, {}}));
    chunk->set_block(5, 64, 2, binterner.intern(world::BlockState{"regions_unexplored:orange_maple_leaves", {}, {}}));

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {2, 64, 2}, {5, 64, 2});
    REQUIRE(mesh.ok());

    bool checked_gray = false;
    bool checked_orange = false;
    for (const auto& batch : mesh.value().batches) {
        if (batch.vertices.empty()) continue;
        const auto& tid = mesh.value().texture_ids[batch.texture_index];
        const auto col = batch.vertices[0].color;
        if (tid == "regions_unexplored:block/maple_leaves") {
            checked_gray = true;
            // Grayscale modded leaf MUST receive biome foliage tint (not white 255,255,255)
            CHECK_FALSE(col == std::array<std::uint8_t, 4>{255, 255, 255, 255});
        } else if (tid == "regions_unexplored:block/orange_maple_leaves") {
            checked_orange = true;
            // Pre-colored autumn leaf MUST stay untinted (255,255,255) so orange stays orange!
            CHECK(col == std::array<std::uint8_t, 4>{255, 255, 255, 255});
        }
    }
    REQUIRE(checked_gray);
    REQUIRE(checked_orange);
}

TEST_CASE("ModCodecs: BuildersDelight connectedblockloader and connectedpaneloader resolve real textures and panes",
          "[mod_codecs][buildersdelight]") {
    const auto glass_png = make_solid_png(16, 16, {180, 220, 240, 200});
    const auto top_png   = make_solid_png(16, 16, {120, 140, 150, 255});
    const auto stone_png = make_solid_png(16, 16, {128, 128, 128, 255});

    const std::string cube_parent = R"({
        "elements": [{
            "from": [0,0,0], "to": [16,16,16],
            "faces": {
                "down": {"texture": "#down"}, "up": {"texture": "#up"},
                "north": {"texture": "#north"}, "south": {"texture": "#south"},
                "west": {"texture": "#west"}, "east": {"texture": "#east"}
            }
        }]
    })";

    auto z = io::create_zip_in_memory({
        {"assets/minecraft/models/block/cube.json", str_bytes(cube_parent)},
        {"assets/minecraft/textures/block/stone.png", stone_png},
        {"assets/minecraft/blockstates/stone.json", str_bytes(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        {"assets/minecraft/models/block/stone.json", str_bytes(R"({
            "parent":"minecraft:block/cube",
            "textures":{"down":"minecraft:block/stone","up":"minecraft:block/stone","north":"minecraft:block/stone","south":"minecraft:block/stone","west":"minecraft:block/stone","east":"minecraft:block/stone"}
        })")},
        {"assets/buildersdelight/textures/block/glass_2.png", glass_png},
        {"assets/buildersdelight/textures/block/glass_2_top.png", top_png},
        {"assets/buildersdelight/blockstates/glass_2.json", str_bytes(R"({"variants":{"":{"model":"buildersdelight:block/glass_2"}}})")},
        {"assets/buildersdelight/models/block/glass_2.json", str_bytes(R"({"parent":"minecraft:block/cube","loader":"buildersdelight:connectedblockloader"})")},
        {"assets/buildersdelight/blockstates/glass_pane_2.json", str_bytes(R"({"variants":{"":{"model":"buildersdelight:block/glass_pane_2"}}})")},
        {"assets/buildersdelight/models/block/glass_pane_2.json", str_bytes(R"({"parent":"minecraft:block/cube","loader":"buildersdelight:connectedpaneloader"})")},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"m", "BD", assets::SourceLayer::Mod, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};
    chunk->set_block(2, 64, 2, binterner.intern(world::BlockState{"buildersdelight:glass_2", {}, {}}));
    chunk->set_block(5, 64, 2, binterner.intern(world::BlockState{"buildersdelight:glass_pane_2", {}, {}}));
    chunk->set_block(6, 64, 2, binterner.intern(world::BlockState{"minecraft:stone", {}, {}}));

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {2, 64, 2}, {6, 64, 2});
    REQUIRE(mesh.ok());
    CHECK(mesh.value().stats.missing_model_blocks == 0);
    bool has_glass_tex = false;
    bool has_top_tex = false;
    for (const auto& tid : mesh.value().texture_ids) {
        if (tid == "buildersdelight:block/glass_2") has_glass_tex = true;
        if (tid == "buildersdelight:block/glass_2_top") has_top_tex = true;
    }
    CHECK(has_glass_tex);
    CHECK(has_top_tex);
    // Glass cube (12) + connected pane (post 10 + east arm 10 = 20) + full stone cube (12, not culled by pane!) >= 44 tris
    CHECK(mesh.value().stats.total_triangles >= 44);
}

TEST_CASE("ModCodecs: LittleTilesCodec decodes sub-voxels, ARGB tint, children, and internal face culling",
          "[mod_codecs][littletiles]") {
    const auto metal_png = make_solid_png(16, 16, {160, 160, 170, 255});
    const std::string metal_model = R"({
        "elements": [{
            "from": [0,0,0], "to": [16,16,16],
            "faces": {
                "down": {"texture": "xkdeco:block/factory_block"},
                "up": {"texture": "xkdeco:block/factory_block"},
                "north": {"texture": "xkdeco:block/factory_block"},
                "south": {"texture": "xkdeco:block/factory_block"},
                "west": {"texture": "xkdeco:block/factory_block"},
                "east": {"texture": "xkdeco:block/factory_block"}
            }
        }]
    })";
    auto z = io::create_zip_in_memory({
        {"assets/xkdeco/textures/block/factory_block.png", metal_png},
        {"assets/xkdeco/blockstates/factory_block.json", str_bytes(R"({"variants":{"":{"model":"xkdeco:block/factory_block"}}})")},
        {"assets/xkdeco/models/block/factory_block.json", str_bytes(metal_model)},
        {"assets/littletiles/blockstates/tiles.json", str_bytes(R"({"variants":{"":{"model":"littletiles:block/tiles"}}})")},
        {"assets/littletiles/models/block/tiles.json", str_bytes(R"({"loader":"creativecore:empty"})")},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"m", "LT", assets::SourceLayer::Mod, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    // Build real LittleTiles 1.21.1 BlockEntity NBT with 2 flush adjacent sub-boxes + custom ARGB red tint
    nbt::NbtList boxes_list;
    boxes_list.element_type = nbt::TagType::IntArray;
    boxes_list.items.push_back(nbt::NbtTag(nbt::IntArray{static_cast<std::int32_t>(0xFFFF4020U)})); // tint color
    boxes_list.items.push_back(nbt::NbtTag(nbt::IntArray{6381844, 0, 0, 0, 8, 16, 16}));  // left half
    boxes_list.items.push_back(nbt::NbtTag(nbt::IntArray{6381844, 8, 0, 0, 16, 16, 16})); // right half (flush seam at x=8!)

    nbt::NbtCompound tiles_comp;
    tiles_comp.set("xkdeco:factory_block", nbt::NbtTag(std::move(boxes_list)));
    nbt::NbtCompound content;
    content.set("tiles", nbt::NbtTag(std::move(tiles_comp)));
    nbt::NbtCompound root;
    root.set("id", nbt::NbtTag(std::string("littletiles:tiles")));
    root.set("grid", nbt::NbtTag(std::int32_t{16}));
    root.set("content", nbt::NbtTag(std::move(content)));

    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};
    chunk->set_block(4, 64, 4, binterner.intern(world::BlockState{"littletiles:tiles", {}, {}}));
    chunk->block_entities.push_back({{4, 64, 4}, "littletiles:tiles", serialize_nbt_compound(std::move(root))});

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {4, 64, 4}, {4, 64, 4});
    REQUIRE(mesh.ok());
    // 2 touching half-cubes: 12 faces minus 2 internal culled flush faces = 10 faces = 20 triangles!
    CHECK(mesh.value().stats.total_triangles == 20);
    REQUIRE_FALSE(mesh.value().batches.empty());
    CHECK(mesh.value().texture_ids[mesh.value().batches[0].texture_index] == "xkdeco:block/factory_block");
    CHECK(mesh.value().batches[0].vertices[0].color == std::array<std::uint8_t, 4>{0xFF, 0x40, 0x20, 0xFF});
}

TEST_CASE("ModCodecs: FramedBlocksCodec camouflages frame geometry and YuushyaModellingCodec emits transformed showblocks",
          "[mod_codecs][framedblocks][yuushya]") {
    const auto plank_png = make_solid_png(16, 16, {180, 140, 90, 255});
    const auto frame_png = make_solid_png(16, 16, {210, 180, 130, 255});
    const std::string slab_model = R"({
        "elements": [{
            "from": [0,0,0], "to": [16,8,16],
            "faces": {
                "down": {"texture": "framedblocks:block/framed_block"},
                "up": {"texture": "framedblocks:block/framed_block"},
                "north": {"texture": "framedblocks:block/framed_block"},
                "south": {"texture": "framedblocks:block/framed_block"},
                "west": {"texture": "framedblocks:block/framed_block"},
                "east": {"texture": "framedblocks:block/framed_block"}
            }
        }]
    })";
    const std::string plank_model = R"({
        "elements": [{
            "from": [0,0,0], "to": [16,16,16],
            "faces": {
                "down": {"texture": "minecraft:block/oak_planks"},
                "up": {"texture": "minecraft:block/oak_planks"},
                "north": {"texture": "minecraft:block/oak_planks"},
                "south": {"texture": "minecraft:block/oak_planks"},
                "west": {"texture": "minecraft:block/oak_planks"},
                "east": {"texture": "minecraft:block/oak_planks"}
            }
        }]
    })";

    auto z = io::create_zip_in_memory({
        {"assets/minecraft/textures/block/oak_planks.png", plank_png},
        {"assets/minecraft/blockstates/oak_planks.json", str_bytes(R"({"variants":{"":{"model":"minecraft:block/oak_planks"}}})")},
        {"assets/minecraft/models/block/oak_planks.json", str_bytes(plank_model)},
        {"assets/framedblocks/textures/block/framed_block.png", frame_png},
        {"assets/framedblocks/blockstates/framed_slab.json", str_bytes(R"({"variants":{"":{"model":"framedblocks:block/framed_slab"}}})")},
        {"assets/framedblocks/models/block/framed_slab.json", str_bytes(slab_model)},
        {"assets/yuushya/blockstates/showblock.json", str_bytes(R"({"variants":{"":{"model":"yuushya:block/blank"}}})")},
        {"assets/yuushya/models/block/blank.json", str_bytes(R"({"textures":{"particle":"minecraft:block/oak_planks"}})")},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"m", "FY", assets::SourceLayer::Mod, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    // 1. FramedBlocks slab with oak_planks camouflage
    nbt::NbtCompound camo_state;
    camo_state.set("Name", nbt::NbtTag(std::string("minecraft:oak_planks")));
    nbt::NbtCompound camo;
    camo.set("state", nbt::NbtTag(std::move(camo_state)));
    nbt::NbtCompound fb_root;
    fb_root.set("id", nbt::NbtTag(std::string("framedblocks:framed_tile")));
    fb_root.set("camo", nbt::NbtTag(std::move(camo)));

    // 2. Yuushya showblock with 1 visible + 1 hidden entry
    nbt::NbtCompound y_bs;
    y_bs.set("Name", nbt::NbtTag(std::string("minecraft:oak_planks")));
    nbt::NbtList y_pos; y_pos.element_type = nbt::TagType::Float;
    y_pos.items = {nbt::NbtTag(0.0f), nbt::NbtTag(8.0f), nbt::NbtTag(0.0f)};
    nbt::NbtList y_rot; y_rot.element_type = nbt::TagType::Float;
    y_rot.items = {nbt::NbtTag(0.0f), nbt::NbtTag(45.0f), nbt::NbtTag(0.0f)};
    nbt::NbtList y_sc; y_sc.element_type = nbt::TagType::Float;
    y_sc.items = {nbt::NbtTag(0.5f), nbt::NbtTag(0.5f), nbt::NbtTag(0.5f)};
    nbt::NbtCompound y_entry1;
    y_entry1.set("BlockState", nbt::NbtTag(std::move(y_bs)));
    y_entry1.set("ShowPos", nbt::NbtTag(std::move(y_pos)));
    y_entry1.set("ShowRotation", nbt::NbtTag(std::move(y_rot)));
    y_entry1.set("ShowScales", nbt::NbtTag(std::move(y_sc)));
    y_entry1.set("isShown", nbt::NbtTag(std::int8_t{1}));

    nbt::NbtCompound y_bs2;
    y_bs2.set("Name", nbt::NbtTag(std::string("minecraft:oak_planks")));
    nbt::NbtCompound y_entry2;
    y_entry2.set("BlockState", nbt::NbtTag(std::move(y_bs2)));
    y_entry2.set("isShown", nbt::NbtTag(std::int8_t{0})); // hidden!

    nbt::NbtList y_blocks;
    y_blocks.element_type = nbt::TagType::Compound;
    y_blocks.items.push_back(nbt::NbtTag(std::move(y_entry1)));
    y_blocks.items.push_back(nbt::NbtTag(std::move(y_entry2)));
    nbt::NbtCompound y_root;
    y_root.set("id", nbt::NbtTag(std::string("yuushya:showblock")));
    y_root.set("Blocks", nbt::NbtTag(std::move(y_blocks)));

    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};
    chunk->set_block(2, 64, 2, binterner.intern(world::BlockState{"framedblocks:framed_slab", {}, {}}));
    chunk->block_entities.push_back({{2, 64, 2}, "framedblocks:framed_tile", serialize_nbt_compound(std::move(fb_root))});
    chunk->set_block(5, 64, 2, binterner.intern(world::BlockState{"yuushya:showblock", {}, {}}));
    chunk->block_entities.push_back({{5, 64, 2}, "yuushya:showblock", serialize_nbt_compound(std::move(y_root))});

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {2, 64, 2}, {5, 64, 2});
    REQUIRE(mesh.ok());
    // Framed slab (12 tris) + 1 visible Yuushya showblock cube (12 tris) = 24 triangles, ALL textured with oak_planks!
    CHECK(mesh.value().stats.total_triangles == 24);
    REQUIRE(mesh.value().texture_ids.size() == 1);
    CHECK(mesh.value().texture_ids[0] == "minecraft:block/oak_planks");
}

namespace {

void check_all_triangles_outward_ccw(const mesher::MeshResult& mesh) {
    std::size_t tri_count = 0;
    for (const auto& batch : mesh.batches) {
        REQUIRE(batch.indices.size() % 3 == 0);
        for (std::size_t i = 0; i < batch.indices.size(); i += 3) {
            const auto& v0 = batch.vertices[batch.indices[i + 0]];
            const auto& v1 = batch.vertices[batch.indices[i + 1]];
            const auto& v2 = batch.vertices[batch.indices[i + 2]];
            const float ux = v1.pos[0] - v0.pos[0];
            const float uy = v1.pos[1] - v0.pos[1];
            const float uz = v1.pos[2] - v0.pos[2];
            const float vx = v2.pos[0] - v0.pos[0];
            const float vy = v2.pos[1] - v0.pos[1];
            const float vz = v2.pos[2] - v0.pos[2];
            const float cx = uy * vz - uz * vy;
            const float cy = uz * vx - ux * vz;
            const float cz = ux * vy - uy * vx;
            const float area2 = std::sqrt(cx * cx + cy * cy + cz * cz);
            CHECK(area2 > 1e-5f);
            const float dot = cx * v0.normal[0] + cy * v0.normal[1] + cz * v0.normal[2];
            CHECK(dot > 0.0f);
            ++tri_count;
        }
    }
    CHECK(tri_count > 0);
}

} // namespace

TEST_CASE("ModCodecs Wave 2: 8-neighbor 4-quadrant Fusion pieced, 47-tile Fusion full, Chisel CTM & ctm.proxy",
          "[mod_codecs][fusion][ctm]") {
    CHECK(mod_codecs::default_mod_codec_registry().codec_count() == 9);

    const auto pieced_png = make_grid_png(5, 1, 16, 16);
    const auto full_png = make_grid_png(8, 8, 16, 16);
    const auto base_png = make_solid_png(16, 16, {10, 10, 10, 255});
    const auto ctm2x2_png = make_grid_png(2, 2, 16, 16);
    const auto pat2x2_png = make_grid_png(2, 2, 16, 16);

    auto make_cube_model = [](const std::string& tex_id, const std::string& loader = "") {
        std::string lstr = loader.empty() ? "" : ("\"loader\":\"" + loader + "\",");
        return "{" + lstr +
            "\"textures\":{\"all\":\"" + tex_id + "\"},"
            "\"elements\":[{\"from\":[0,0,0],\"to\":[16,16,16],\"faces\":{"
            "\"down\":{\"texture\":\"#all\"},\"up\":{\"texture\":\"#all\"},"
            "\"north\":{\"texture\":\"#all\"},\"south\":{\"texture\":\"#all\"},"
            "\"west\":{\"texture\":\"#all\"},\"east\":{\"texture\":\"#all\"}}}]}";
    };

    auto z = io::create_zip_in_memory({
        // 1. Fusion pieced 5x1
        {"assets/demo/textures/block/pwall.png", pieced_png},
        {"assets/demo/textures/block/pwall.png.mcmeta", str_bytes(R"({"fusion":{"type":"connecting","layout":"pieced"}})")},
        {"assets/demo/blockstates/pwall.json", str_bytes(R"({"variants":{"":{"model":"demo:block/pwall"}}})")},
        {"assets/demo/models/block/pwall.json", str_bytes(make_cube_model("demo:block/pwall", "fusion:model"))},
        // 2. Fusion full 8x8 (47 tiles)
        {"assets/demo/textures/block/fwall.png", full_png},
        {"assets/demo/textures/block/fwall.png.mcmeta", str_bytes(R"({"fusion":{"type":"connecting","layout":"full"}})")},
        {"assets/demo/blockstates/fwall.json", str_bytes(R"({"variants":{"":{"model":"demo:block/fwall"}}})")},
        {"assets/demo/models/block/fwall.json", str_bytes(make_cube_model("demo:block/fwall", "fusion:model"))},
        // 3. Chisel CTM base + 2x2 companion sheet
        {"assets/chisel/textures/block/circ.png", base_png},
        {"assets/chisel/textures/block/circ.png.mcmeta",
         str_bytes(R"({"ctm":{"ctm_version":1,"type":"ctm","textures":["chisel:block/circ-ctm"]}})")},
        {"assets/chisel/textures/block/circ-ctm.png", ctm2x2_png},
        {"assets/chisel/blockstates/circ.json", str_bytes(R"({"variants":{"":{"model":"chisel:block/circ"}}})")},
        {"assets/chisel/models/block/circ.json", str_bytes(make_cube_model("chisel:block/circ"))},
        // 4. Chisel ctm.proxy -> pattern 2x2
        {"assets/chisel/textures/block/arr.png", base_png},
        {"assets/chisel/textures/block/arr.png.mcmeta",
         str_bytes(R"({"ctm":{"ctm_version":1,"proxy":"chisel:block/arr-2x2"}})")},
        {"assets/chisel/textures/block/arr-2x2.png", pat2x2_png},
        {"assets/chisel/textures/block/arr-2x2.png.mcmeta",
         str_bytes(R"({"ctm":{"ctm_version":1,"type":"pattern","extra":{"size":2}}})")},
        {"assets/chisel/blockstates/arr.json", str_bytes(R"({"variants":{"":{"model":"chisel:block/arr"}}})")},
        {"assets/chisel/models/block/arr.json", str_bytes(make_cube_model("chisel:block/arr"))},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"m", "CTM2", assets::SourceLayer::Mod, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};

    // L-shape of Fusion pieced in XY plane (south face sees right=+X, up=+Y, missing diagonal +X,+Y -> inner corner!)
    const auto pwall = binterner.intern(world::BlockState{"demo:pwall", {}, {}});
    chunk->set_block(2, 64, 2, pwall);
    chunk->set_block(3, 64, 2, pwall);
    chunk->set_block(2, 65, 2, pwall);

    // L-shape of Fusion full (8x8)
    const auto fwall = binterner.intern(world::BlockState{"demo:fwall", {}, {}});
    chunk->set_block(6, 64, 2, fwall);
    chunk->set_block(7, 64, 2, fwall);
    chunk->set_block(6, 65, 2, fwall);

    // Chisel CTM companion pair
    const auto circ = binterner.intern(world::BlockState{"chisel:circ", {}, {}});
    chunk->set_block(2, 64, 6, circ);
    chunk->set_block(3, 64, 6, circ);

    // Chisel proxy -> 2x2 pattern
    const auto arr = binterner.intern(world::BlockState{"chisel:arr", {}, {}});
    chunk->set_block(6, 64, 6, arr);
    chunk->set_block(7, 65, 6, arr);

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {2, 64, 2}, {8, 66, 7});
    REQUIRE(mesh.ok());
    check_all_triangles_outward_ccw(mesh.value());

    bool saw_pieced_qtile = false;
    bool saw_full_tile = false;
    bool saw_chisel_qtile = false;
    bool saw_proxy_pattern = false;
    for (const auto& tid : mesh.value().texture_ids) {
        if (tid.find("mmep:qtile/demo:block/pwall#m") != std::string::npos) {
            saw_pieced_qtile = true;
            // Verify composited quadrant texture actually loaded with 16x16 distinct corner pixels
            auto qt = textures.load_texture(tid);
            REQUIRE(qt.ok());
            CHECK(qt.value()->frame_width == 16);
            CHECK(qt.value()->frame_height == 16);
        }
        if (tid.find("mmep:tile/demo:block/fwall#") != std::string::npos) saw_full_tile = true;
        if (tid.find("mmep:qtile/chisel:block/circ#m") != std::string::npos) saw_chisel_qtile = true;
        if (tid.find("chisel:block/arr-2x2") != std::string::npos) saw_proxy_pattern = true;
    }
    CHECK(saw_pieced_qtile);
    CHECK(saw_full_tile);
    CHECK(saw_chisel_qtile);
    CHECK(saw_proxy_pattern);
}

TEST_CASE("ModCodecs Wave 2: ChiselsAndBitsCodec decodes 16x16x16 padded LongArray with 2D greedy merging",
          "[mod_codecs][chisels_and_bits]") {
    const auto oak_png = make_solid_png(16, 16, {175, 135, 85, 255});
    const auto stone_png = make_solid_png(16, 16, {128, 128, 128, 255});
    auto cube_json = [](const std::string& t) {
        return "{\"elements\":[{\"from\":[0,0,0],\"to\":[16,16,16],\"faces\":{"
               "\"down\":{\"texture\":\"" + t + "\"},\"up\":{\"texture\":\"" + t + "\"},"
               "\"north\":{\"texture\":\"" + t + "\"},\"south\":{\"texture\":\"" + t + "\"},"
               "\"west\":{\"texture\":\"" + t + "\"},\"east\":{\"texture\":\"" + t + "\"}}}]}";
    };

    auto z = io::create_zip_in_memory({
        {"assets/minecraft/textures/block/oak_planks.png", oak_png},
        {"assets/minecraft/blockstates/oak_planks.json", str_bytes(R"({"variants":{"":{"model":"minecraft:block/oak_planks"}}})")},
        {"assets/minecraft/models/block/oak_planks.json", str_bytes(cube_json("minecraft:block/oak_planks"))},
        {"assets/minecraft/textures/block/stone.png", stone_png},
        {"assets/minecraft/blockstates/stone.json", str_bytes(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        {"assets/minecraft/models/block/stone.json", str_bytes(cube_json("minecraft:block/stone"))},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"v", "V", assets::SourceLayer::VanillaBase, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);
    assets::ModAdapterRegistry adapters;
    adapters.load_builtin_defaults();
    // Built-in defaults must NOT hide chiselsandbits:chiseled now that ChiselsAndBitsCodec renders it natively!
    CHECK_FALSE(adapters.is_hidden_technical_block("chiselsandbits:chiseled"));

    // Pack 3-entry palette (0=air, 1=oak_planks, 2=stone) -> 2 bits/entry -> 32 entries/long -> 128 longs
    nbt::LongArray packed(128, 0);
    auto set_bit = [&](int x, int y, int z, std::uint64_t val) {
        const std::size_t idx = static_cast<std::size_t>((y << 8) | (z << 4) | x);
        const std::size_t li = idx / 32ULL;
        const std::size_t bo = (idx % 32ULL) * 2ULL;
        packed[li] |= static_cast<std::int64_t>((val & 3ULL) << bo);
    };
    // Solid 8x8x8 oak_planks cube at [0..7]^3
    for (int y = 0; y < 8; ++y)
        for (int z = 0; z < 8; ++z)
            for (int x = 0; x < 8; ++x)
                set_bit(x, y, z, 1);
    // Separate solid 4x4x4 stone cube at [12..15]^3
    for (int y = 12; y < 16; ++y)
        for (int z = 12; z < 16; ++z)
            for (int x = 12; x < 16; ++x)
                set_bit(x, y, z, 2);

    nbt::NbtList pal;
    pal.element_type = nbt::TagType::Compound;
    auto mk_state = [](const std::string& name) {
        nbt::NbtCompound c;
        c.set("Name", nbt::NbtTag(name));
        return nbt::NbtTag(std::move(c));
    };
    pal.items.push_back(mk_state("minecraft:air"));
    pal.items.push_back(mk_state("minecraft:oak_planks"));
    pal.items.push_back(mk_state("minecraft:stone"));

    nbt::NbtCompound section;
    section.set("palette", nbt::NbtTag(std::move(pal)));
    section.set("data", nbt::NbtTag(std::move(packed)));
    nbt::NbtCompound root;
    root.set("id", nbt::NbtTag(std::string("chiselsandbits:chiseled")));
    root.set("data", nbt::NbtTag(std::move(section)));

    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};
    chunk->set_block(4, 64, 4, binterner.intern(world::BlockState{"chiselsandbits:chiseled", {}, {}}));
    chunk->block_entities.push_back({{4, 64, 4}, "chiselsandbits:chiseled", serialize_nbt_compound(std::move(root))});

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    mesher::MeshOptions opts{};
    opts.adapters = &adapters;
    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {4, 64, 4}, {4, 64, 4}, opts);
    REQUIRE(mesh.ok());
    // 2D greedy merging collapses 512 oak bits + 64 stone bits into exactly 12 quads = 24 triangles!
    CHECK(mesh.value().stats.total_triangles == 24);
    CHECK(mesh.value().stats.missing_model_blocks == 0);
    check_all_triangles_outward_ccw(mesh.value());
}

TEST_CASE("ModCodecs Wave 2: CreateCodec renders belts with pulley/casing and camouflaged Copycats",
          "[mod_codecs][create]") {
    const auto belt_png = make_solid_png(16, 16, {45, 45, 50, 255});
    const auto axis_png = make_solid_png(16, 16, {120, 120, 125, 255});
    const auto brass_png = make_solid_png(16, 16, {210, 170, 75, 255});
    const auto plank_png = make_solid_png(16, 16, {180, 140, 90, 255});

    auto z = io::create_zip_in_memory({
        {"assets/create/textures/block/belt.png", belt_png},
        {"assets/create/textures/block/axis.png", axis_png},
        {"assets/create/textures/block/brass_casing.png", brass_png},
        {"assets/minecraft/textures/block/oak_planks.png", plank_png},
        {"assets/minecraft/blockstates/oak_planks.json", str_bytes(R"({"variants":{"":{"model":"minecraft:block/oak_planks"}}})")},
        {"assets/minecraft/models/block/oak_planks.json", str_bytes(R"({
            "elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{
                "down":{"texture":"minecraft:block/oak_planks"},"up":{"texture":"minecraft:block/oak_planks"},
                "north":{"texture":"minecraft:block/oak_planks"},"south":{"texture":"minecraft:block/oak_planks"},
                "west":{"texture":"minecraft:block/oak_planks"},"east":{"texture":"minecraft:block/oak_planks"}}}]
        })")},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"m", "Create", assets::SourceLayer::Mod, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};

    // 1. Create diagonal belt with pulley shaft & brass casing
    world::BlockState belt_st{"create:belt", {{"facing", "east"}, {"slope", "upward"}, {"part", "start"}, {"casing", "true"}}, {}};
    chunk->set_block(2, 64, 2, binterner.intern(belt_st));
    nbt::NbtCompound belt_be;
    belt_be.set("id", nbt::NbtTag(std::string("create:belt")));
    belt_be.set("Casing", nbt::NbtTag(std::string("BRASS")));
    chunk->block_entities.push_back({{2, 64, 2}, "create:belt", serialize_nbt_compound(std::move(belt_be))});

    // 2. Copycat panel + step camouflaged with oak_planks
    auto mk_copycat_be = [](const std::string& id) {
        nbt::NbtCompound mat;
        mat.set("Name", nbt::NbtTag(std::string("minecraft:oak_planks")));
        nbt::NbtCompound r;
        r.set("id", nbt::NbtTag(id));
        r.set("Material", nbt::NbtTag(std::move(mat)));
        return serialize_nbt_compound(std::move(r));
    };
    chunk->set_block(5, 64, 2, binterner.intern(world::BlockState{"create:copycat_panel", {{"facing", "north"}}, {}}));
    chunk->block_entities.push_back({{5, 64, 2}, "create:copycat", mk_copycat_be("create:copycat")});
    chunk->set_block(7, 64, 2, binterner.intern(world::BlockState{"create:copycat_step", {{"facing", "west"}, {"half", "top"}}, {}}));
    chunk->block_entities.push_back({{7, 64, 2}, "create:copycat", mk_copycat_be("create:copycat")});

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {2, 64, 2}, {8, 65, 3});
    REQUIRE(mesh.ok());
    CHECK(mesh.value().stats.missing_model_blocks == 0);
    // Belt (12) + pulley shaft (12) + casing (12) + panel (12) + step (12) = 60 triangles!
    CHECK(mesh.value().stats.total_triangles == 60);
    check_all_triangles_outward_ccw(mesh.value());

    bool has_belt = false, has_axis = false, has_brass = false, has_oak = false;
    for (const auto& tid : mesh.value().texture_ids) {
        if (tid == "create:block/belt") has_belt = true;
        if (tid == "create:block/axis") has_axis = true;
        if (tid == "create:block/brass_casing") has_brass = true;
        if (tid == "minecraft:block/oak_planks") has_oak = true;
    }
    CHECK(has_belt);
    CHECK(has_axis);
    CHECK(has_brass);
    CHECK(has_oak);
}

TEST_CASE("ModCodecs Wave 2: Modding API v2 geometry_templates emit box, even/odd cylinder & sloped_roof with CCW normals",
          "[mod_codecs][adapters][v2]") {
    const auto copper_png = make_solid_png(16, 16, {195, 110, 80, 255});
    const auto slate_png = make_solid_png(16, 16, {70, 75, 85, 255});
    auto z = io::create_zip_in_memory({
        {"assets/minecraft/textures/block/copper_block.png", copper_png},
        {"assets/minecraft/textures/block/deepslate_tiles.png", slate_png},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"v", "V", assets::SourceLayer::VanillaBase, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    assets::ModAdapterRegistry adapters;
    // Schema v3 must be rejected cleanly
    CHECK_FALSE(adapters.load_from_json(R"({"schema_version": 3})", "bad_v3.json").ok());

    const std::string v2_json = R"({
        "schema_version": 2,
        "geometry_templates": {
            "mymod:copper_pipe": {
                "facing_rotate": false,
                "full_opaque": false,
                "primitives": [
                    {
                        "type": "cylinder",
                        "center": [8, 8, 8],
                        "radius": 3.5,
                        "height": 16,
                        "axis": "y",
                        "segments": 12,
                        "texture": "minecraft:block/copper_block"
                    },
                    {
                        "type": "box",
                        "from": [3, 0, 3],
                        "to": [13, 3, 13],
                        "texture": "minecraft:block/copper_block"
                    }
                ]
            },
            "mymod:pent_post": {
                "facing_rotate": false,
                "primitives": [
                    {
                        "type": "cylinder",
                        "center": [8, 8, 8],
                        "radius": 4,
                        "height": 16,
                        "axis": "x",
                        "segments": 5,
                        "texture": "minecraft:block/copper_block"
                    }
                ]
            },
            "mymod:slate_roof": {
                "facing_rotate": true,
                "full_opaque": false,
                "primitives": [
                    {
                        "type": "sloped_roof",
                        "from": [0, 0, 0],
                        "to": [16, 16, 16],
                        "texture": "minecraft:block/deepslate_tiles",
                        "tint": "#38BDF8"
                    }
                ]
            }
        }
    })";
    auto loaded = adapters.load_from_json(v2_json, "v2_test.json");
    REQUIRE(loaded.ok());
    CHECK(adapters.geometry_template_count() == 3);
    CHECK(adapters.find_geometry_template("mymod:copper_pipe") != nullptr);

    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};
    chunk->set_block(2, 64, 2, binterner.intern(world::BlockState{"mymod:copper_pipe", {}, {}}));
    chunk->set_block(5, 64, 2, binterner.intern(world::BlockState{"mymod:pent_post", {}, {}}));
    chunk->set_block(8, 64, 2, binterner.intern(world::BlockState{"mymod:slate_roof", {{"facing", "east"}}, {}}));

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    mesher::MeshOptions opts{};
    opts.adapters = &adapters;
    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {2, 64, 2}, {9, 65, 3}, opts);
    REQUIRE(mesh.ok());
    CHECK(mesh.value().stats.missing_model_blocks == 0);
    // Every quad in Box, 12-seg Y-cylinder, 5-seg odd X-cylinder, and east-rotated SlopedRoof must have positive area & outward CCW winding!
    check_all_triangles_outward_ccw(mesh.value());

    bool saw_tinted_roof = false;
    for (const auto& b : mesh.value().batches) {
        if (!b.vertices.empty() && mesh.value().texture_ids[b.texture_index] == "minecraft:block/deepslate_tiles") {
            if (b.vertices[0].color == std::array<std::uint8_t, 4>{0x38, 0xBD, 0xF8, 0xFF}) {
                saw_tinted_roof = true;
            }
        }
    }
    CHECK(saw_tinted_roof);
}

TEST_CASE("Batch 12: deduplicate_world_players merges [Pirate] + [License] duplicates cleanly",
          "[batch12][world][players]") {
    std::vector<world::WorldPlayerInfo> list;

    world::WorldPlayerInfo p_offline{};
    p_offline.uuid = "11111111-1111-3111-8111-111111111111";
    p_offline.name = "Alex";
    p_offline.original_name = "Alex";
    p_offline.custom_alias = "BuilderAlex";
    p_offline.name_resolved = true;
    p_offline.uuid_version = 3;
    p_offline.account_kind = world::PlayerAccountKind::Offline;
    p_offline.last_modified_unix = 1700000100;
    p_offline.x = 10.0;

    world::WorldPlayerInfo p_online{};
    p_online.uuid = "22222222-2222-4222-8222-222222222222";
    p_online.name = "alex"; // Case-insensitive duplicate!
    p_online.original_name = "alex";
    p_online.name_resolved = true;
    p_online.uuid_version = 4;
    p_online.account_kind = world::PlayerAccountKind::Online;
    p_online.last_modified_unix = 1700000500;
    p_online.x = 250.0;

    world::WorldPlayerInfo p_unres1{};
    p_unres1.uuid = "33333333-3333-4333-8333-333333333333";
    p_unres1.name = "Игрок 33333333";
    p_unres1.original_name = p_unres1.name;
    p_unres1.name_resolved = false;
    p_unres1.uuid_version = 4;
    p_unres1.account_kind = world::PlayerAccountKind::Online;

    world::WorldPlayerInfo p_bedrock{};
    p_bedrock.uuid = "00000000-0000-0000-0009-01f512345678";
    p_bedrock.name = "Alex";
    p_bedrock.original_name = "Alex";
    p_bedrock.name_resolved = true;
    p_bedrock.account_kind = world::PlayerAccountKind::Bedrock;

    list.push_back(p_offline);
    list.push_back(p_online);
    list.push_back(p_unres1);
    list.push_back(p_bedrock);

    world::deduplicate_world_players(list);
    // Offline + Online "Alex" collapsed to 1 (keeping newer Online + preserving custom_alias!),
    // while unresolved player and separate Bedrock player are untouched -> 3 entries total!
    REQUIRE(list.size() == 3);
    bool found_online_alex = false;
    bool found_offline_alex = false;
    bool found_bedrock_alex = false;
    for (const auto& p : list) {
        if (p.uuid == p_online.uuid) {
            found_online_alex = true;
            CHECK(p.custom_alias == "BuilderAlex");
            CHECK(p.x == 250.0);
        }
        if (p.uuid == p_offline.uuid) found_offline_alex = true;
        if (p.uuid == p_bedrock.uuid) found_bedrock_alex = true;
    }
    CHECK(found_online_alex);
    CHECK_FALSE(found_offline_alex);
    CHECK(found_bedrock_alex);
}

TEST_CASE("ModCodecs Wave 3A: CreateCodec clean-room kinetic, fluid & track blocks have strict outward CCW geometry",
          "[mod_codecs][create][wave3a]") {
    const auto axis_png     = make_solid_png(16, 16, {120, 120, 128, 255});
    const auto axis_top_png = make_solid_png(16, 16, {140, 140, 148, 255});
    const auto cog_png      = make_solid_png(16, 16, {150, 110, 70, 255});
    const auto lcog_png     = make_solid_png(16, 16, {135, 95, 60, 255});
    const auto wmetal_png   = make_solid_png(16, 16, {95, 100, 110, 255});
    const auto crush_p_png  = make_solid_png(16, 16, {130, 130, 134, 255});
    const auto crush_i_png  = make_solid_png(16, 16, {110, 82, 54, 255});
    const auto pipe_png     = make_solid_png(16, 16, {198, 112, 78, 255});
    const auto gpipe_png    = make_solid_png(16, 16, {195, 225, 240, 180});
    const auto pump_png     = make_solid_png(16, 16, {180, 96, 62, 255});
    const auto track_png    = make_solid_png(16, 16, {88, 92, 98, 255});
    const auto tcross_png   = make_solid_png(16, 16, {96, 100, 108, 255});
    const auto tportal_png  = make_solid_png(16, 16, {122, 74, 168, 255});
    const auto tie_png      = make_solid_png(16, 16, {118, 96, 74, 255});
    const auto oak_png      = make_solid_png(16, 16, {180, 140, 90, 255});
    const auto log_png      = make_solid_png(16, 16, {112, 86, 56, 255});
    const auto casing_png   = make_solid_png(16, 16, {188, 108, 72, 255});

    auto z = io::create_zip_in_memory({
        {"assets/create/textures/block/axis.png", axis_png},
        {"assets/create/textures/block/axis_top.png", axis_top_png},
        {"assets/create/textures/block/cogwheel_axis.png", axis_png},
        {"assets/create/textures/block/cogwheel.png", cog_png},
        {"assets/create/textures/block/large_cogwheel.png", lcog_png},
        {"assets/create/textures/block/waterwheel_metal.png", wmetal_png},
        {"assets/create/textures/block/crushing_wheel_plates.png", crush_p_png},
        {"assets/create/textures/block/crushing_wheel_insert.png", crush_i_png},
        {"assets/create/textures/block/pipes.png", pipe_png},
        {"assets/create/textures/block/copper_casing.png", casing_png},
        {"assets/create/textures/block/glass_fluid_pipe.png", gpipe_png},
        {"assets/create/textures/block/pump.png", pump_png},
        {"assets/create/textures/block/standard_track.png", track_png},
        {"assets/create/textures/block/standard_track_crossing.png", tcross_png},
        {"assets/create/textures/block/portal_track.png", tportal_png},
        {"assets/create/textures/block/palettes/stone_types/polished/andesite_cut_polished.png", tie_png},
        {"assets/minecraft/textures/block/oak_planks.png", oak_png},
        {"assets/minecraft/textures/block/oak_log.png", log_png},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"m", "CreateW3A", assets::SourceLayer::Mod, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    auto compute_signed_volume = [](const mesher::MeshResult& mesh) -> double {
        double vol6 = 0.0;
        for (const auto& batch : mesh.batches) {
            for (std::size_t i = 0; i < batch.indices.size(); i += 3) {
                const auto& a = batch.vertices[batch.indices[i + 0]].pos;
                const auto& b = batch.vertices[batch.indices[i + 1]].pos;
                const auto& c = batch.vertices[batch.indices[i + 2]].pos;
                const double cx = static_cast<double>(b[1]) * c[2] - static_cast<double>(b[2]) * c[1];
                const double cy = static_cast<double>(b[2]) * c[0] - static_cast<double>(b[0]) * c[2];
                const double cz = static_cast<double>(b[0]) * c[1] - static_cast<double>(b[1]) * c[0];
                vol6 += static_cast<double>(a[0]) * cx + static_cast<double>(a[1]) * cy + static_cast<double>(a[2]) * cz;
            }
        }
        return vol6 / 6.0;
    };

    // Verify every single one of the 10 new Create blocks individually (zero missing, strict area2 > 1e-5, outward CCW, positive signed volume!)
    const std::vector<world::BlockState> cases = {
        {"create:shaft", {{"axis", "x"}}, {}},
        {"create:shaft", {{"axis", "y"}}, {}},
        {"create:shaft", {{"axis", "z"}}, {}},
        {"create:cogwheel", {{"axis", "x"}}, {}},
        {"create:cogwheel", {{"axis", "y"}}, {}},
        {"create:cogwheel", {{"axis", "z"}}, {}},
        {"create:large_cogwheel", {{"axis", "x"}}, {}},
        {"create:large_cogwheel", {{"axis", "z"}}, {}},
        {"create:water_wheel", {{"facing", "north"}}, {}},
        {"create:water_wheel", {{"facing", "east"}}, {}},
        {"create:water_wheel", {{"facing", "up"}}, {}},
        {"create:water_wheel", {{"facing", "down"}}, {}},
        {"create:large_water_wheel", {{"axis", "x"}, {"extension", "false"}}, {}},
        {"create:large_water_wheel", {{"axis", "z"}, {"extension", "true"}}, {}},
        {"create:crushing_wheel", {{"axis", "x"}}, {}},
        {"create:crushing_wheel", {{"axis", "y"}}, {}},
        {"create:fluid_pipe", {{"east", "true"}, {"west", "true"}}, {}},
        {"create:fluid_pipe", {{"north", "true"}, {"up", "true"}, {"east", "true"}}, {}},
        {"create:glass_fluid_pipe", {{"axis", "x"}}, {}},
        {"create:glass_fluid_pipe", {{"axis", "z"}}, {}},
        {"create:mechanical_pump", {{"facing", "south"}}, {}},
        {"create:mechanical_pump", {{"facing", "west"}}, {}},
        {"create:mechanical_pump", {{"facing", "up"}}, {}},
        {"create:track", {{"shape", "zo"}}, {}},
        {"create:track", {{"shape", "xo"}}, {}},
        {"create:track", {{"shape", "cr_o"}}, {}},
        {"create:track", {{"shape", "pd"}}, {}},
        {"create:track", {{"shape", "nd"}}, {}},
        {"create:track", {{"shape", "cr_d"}}, {}},
        {"create:track", {{"shape", "an"}}, {}},
        {"create:track", {{"shape", "as"}}, {}},
        {"create:track", {{"shape", "ae"}}, {}},
        {"create:track", {{"shape", "aw"}}, {}},
        {"create:track", {{"shape", "tn"}}, {}},
        {"create:track", {{"shape", "none"}}, {}},
    };

    for (const auto& st : cases) {
        INFO("Testing Create block: " << st.id);
        world::BlockStateInterner binterner;
        world::BiomeInterner bio_interner;
        auto chunk = std::make_shared<world::ChunkData>();
        chunk->pos = {0, 0};
        chunk->set_block(4, 64, 4, binterner.intern(st));

        mesher::ChunkGridSnapshot snap;
        snap.block_interner = &binterner;
        snap.biome_interner = &bio_interner;
        snap.chunks[{0, 0}] = chunk;

        auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {4, 64, 4}, {4, 64, 4});
        REQUIRE(mesh.ok());
        CHECK(mesh.value().stats.missing_model_blocks == 0);
        CHECK(mesh.value().stats.total_triangles >= 12);
        check_all_triangles_outward_ccw(mesh.value());
        CHECK(compute_signed_volume(mesh.value()) > 1e-4);
    }

    // Verify all 10 blocks together resolve expected VFS textures and auto-connect neighbor fluid pipes
    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};
    chunk->set_block(1, 64, 2, binterner.intern(world::BlockState{"create:shaft", {{"axis", "x"}}, {}}));
    chunk->set_block(2, 64, 2, binterner.intern(world::BlockState{"create:cogwheel", {{"axis", "y"}}, {}}));
    chunk->set_block(3, 64, 2, binterner.intern(world::BlockState{"create:large_cogwheel", {{"axis", "z"}}, {}}));
    chunk->set_block(4, 64, 2, binterner.intern(world::BlockState{"create:water_wheel", {{"facing", "north"}}, {}}));
    chunk->set_block(5, 64, 2, binterner.intern(world::BlockState{"create:large_water_wheel", {{"axis", "x"}}, {}}));
    chunk->set_block(6, 64, 2, binterner.intern(world::BlockState{"create:crushing_wheel", {{"axis", "z"}}, {}}));
    chunk->set_block(7, 64, 2, binterner.intern(world::BlockState{"create:fluid_pipe", {}, {}})); // neighbor auto-connect!
    chunk->set_block(8, 64, 2, binterner.intern(world::BlockState{"create:glass_fluid_pipe", {{"axis", "x"}}, {}}));
    chunk->set_block(9, 64, 2, binterner.intern(world::BlockState{"create:mechanical_pump", {{"facing", "east"}}, {}}));
    chunk->set_block(10, 64, 2, binterner.intern(world::BlockState{"create:track", {{"shape", "an"}}, {}}));

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {1, 64, 2}, {10, 64, 2});
    REQUIRE(mesh.ok());
    CHECK(mesh.value().stats.missing_model_blocks == 0);
    check_all_triangles_outward_ccw(mesh.value());

    auto has_tex = [&](std::string_view tid) {
        return std::find(mesh.value().texture_ids.begin(), mesh.value().texture_ids.end(), tid) !=
               mesh.value().texture_ids.end();
    };
    CHECK(has_tex("create:block/axis"));
    CHECK(has_tex("create:block/axis_top"));
    CHECK(has_tex("create:block/cogwheel"));
    CHECK(has_tex("create:block/large_cogwheel"));
    CHECK(has_tex("create:block/waterwheel_metal"));
    CHECK(has_tex("create:block/crushing_wheel_plates"));
    CHECK(has_tex("create:block/crushing_wheel_insert"));
    CHECK(has_tex("create:block/pipes"));
    CHECK(has_tex("create:block/glass_fluid_pipe"));
    CHECK(has_tex("create:block/pump"));
    CHECK(has_tex("create:block/standard_track"));
}

TEST_CASE("ModCodecs Wave 3A: Domum Ornamentum, Supplementaries Mimic, OBJ .mtl, bare models, modded signs, Chisel pillar & hedges",
          "[mod_codecs][wave3a][assets]") {
    const auto oak_png     = make_solid_png(16, 16, {180, 140, 90, 255});
    const auto spruce_png  = make_solid_png(16, 16, {115, 82, 52, 255});
    const auto brick_png   = make_solid_png(16, 16, {160, 88, 76, 255});
    const auto frame_png   = make_solid_png(16, 16, {130, 95, 58, 255});
    const auto sign64_png  = make_solid_png(64, 32, {165, 130, 92, 255});
    const auto canvas64_png = make_solid_png(64, 32, {40, 42, 46, 255});
    const auto gray_leaf   = make_solid_png(16, 16, {140, 140, 140, 255});
    const auto pillar_base = make_solid_png(16, 16, {90, 90, 95, 255});
    const auto pillar_ctmv = make_grid_png(2, 2, 16, 16);
    const auto rand48_png  = make_grid_png(3, 3, 16, 16);

    auto cube_model = [](const std::string& t, int tint = -1) {
        std::string ti = (tint >= 0) ? (",\"tintindex\":" + std::to_string(tint)) : "";
        return "{\"elements\":[{\"from\":[0,0,0],\"to\":[16,16,16],\"faces\":{"
               "\"down\":{\"texture\":\"" + t + "\"" + ti + "},\"up\":{\"texture\":\"" + t + "\"" + ti + "},"
               "\"north\":{\"texture\":\"" + t + "\"" + ti + "},\"south\":{\"texture\":\"" + t + "\"" + ti + "},"
               "\"west\":{\"texture\":\"" + t + "\"" + ti + "},\"east\":{\"texture\":\"" + t + "\"" + ti + "}}}]}";
    };

    const std::string obj_src =
        "mtllib test_widget.mtl\n"
        "v 0 0 0\n"
        "v 1 0 0\n"
        "v 1 1 0\n"
        "vt 0 0\n"
        "vt 1 0\n"
        "vt 1 1\n"
        "vn 0 0 1\n"
        "usemtl mat_brick\n"
        "f 1/1/1 2/2/1 3/3/1\n";
    const std::string mtl_src =
        "newmtl mat_brick\n"
        "map_Kd #surf\n";

    auto z = io::create_zip_in_memory({
        {"assets/minecraft/textures/block/oak_planks.png", oak_png},
        {"assets/minecraft/textures/block/spruce_planks.png", spruce_png},
        {"assets/minecraft/textures/block/bricks.png", brick_png},
        {"assets/minecraft/blockstates/spruce_planks.json", str_bytes(R"({"variants":{"":{"model":"minecraft:block/spruce_planks"}}})")},
        {"assets/minecraft/models/block/spruce_planks.json", str_bytes(cube_model("minecraft:block/spruce_planks"))},
        {"assets/minecraft/blockstates/bricks.json", str_bytes(R"({"variants":{"":{"model":"minecraft:block/bricks"}}})")},
        {"assets/minecraft/models/block/bricks.json", str_bytes(cube_model("minecraft:block/bricks"))},

        // 1. Domum Ornamentum 2-slot shingle block
        {"assets/domum_ornamentum/blockstates/shingle.json", str_bytes(R"({"variants":{"":{"model":"domum_ornamentum:block/shingle"}}})")},
        {"assets/domum_ornamentum/models/block/shingle.json", str_bytes(R"({
            "elements":[
                {"from":[0,0,0],"to":[16,8,16],"faces":{"up":{"texture":"minecraft:block/oak_planks"},"down":{"texture":"minecraft:block/oak_planks"},"north":{"texture":"minecraft:block/oak_planks"},"south":{"texture":"minecraft:block/oak_planks"},"west":{"texture":"minecraft:block/oak_planks"},"east":{"texture":"minecraft:block/oak_planks"}}},
                {"from":[0,8,0],"to":[16,16,8],"faces":{"up":{"texture":"domum_ornamentum:block/shingle_cap"},"down":{"texture":"domum_ornamentum:block/shingle_cap"},"north":{"texture":"domum_ornamentum:block/shingle_cap"},"south":{"texture":"domum_ornamentum:block/shingle_cap"},"west":{"texture":"domum_ornamentum:block/shingle_cap"},"east":{"texture":"domum_ornamentum:block/shingle_cap"}}}
            ]
        })")},

        // 2. Supplementaries timber frame with Mimic BlockEntity
        {"assets/supplementaries/textures/block/timber_border.png", frame_png},
        {"assets/supplementaries/blockstates/timber_frame.json", str_bytes(R"({"variants":{"":{"model":"supplementaries:block/timber_frame"}}})")},
        {"assets/supplementaries/models/block/timber_frame.json", str_bytes(R"({
            "elements":[
                {"from":[0.5,0.5,0.5],"to":[15.5,15.5,15.5],"faces":{"up":{"texture":"supplementaries:block/daub"},"down":{"texture":"supplementaries:block/daub"},"north":{"texture":"supplementaries:block/daub"},"south":{"texture":"supplementaries:block/daub"},"west":{"texture":"supplementaries:block/daub"},"east":{"texture":"supplementaries:block/daub"}}},
                {"from":[0,0,0],"to":[16,2,16],"faces":{"up":{"texture":"supplementaries:block/timber_border"},"down":{"texture":"supplementaries:block/timber_border"},"north":{"texture":"supplementaries:block/timber_border"},"south":{"texture":"supplementaries:block/timber_border"},"west":{"texture":"supplementaries:block/timber_border"},"east":{"texture":"supplementaries:block/timber_border"}}}
            ]
        })")},

        // 3. Wavefront OBJ with sibling .mtl `map_Kd #surf`
        {"assets/demo/blockstates/obj_widget.json", str_bytes(R"({"variants":{"":{"model":"demo:block/obj_widget"}}})")},
        {"assets/demo/models/block/obj_widget.json", str_bytes(R"({
            "loader":"neoforge:obj",
            "model":"demo:models/block/test_widget.obj",
            "textures":{"surf":"minecraft:block/bricks","particle":"#surf"}
        })")},
        {"assets/demo/models/block/test_widget.obj", str_bytes(obj_src)},
        {"assets/demo/models/block/test_widget.mtl", str_bytes(mtl_src)},

        // 4. Bare model ref (no `block/` prefix) + legacy `blocks/` texture fallback
        {"assets/legacy/blockstates/furnace_x.json", str_bytes(R"({"variants":{"":{"model":"legacy:furnace_x"}}})")},
        {"assets/legacy/models/block/furnace_x.json", str_bytes(cube_model("legacy:blocks/furnace_skin"))},
        {"assets/legacy/textures/block/furnace_skin.png", frame_png},

        // 5. Modded signs (Regions Unexplored standing sign + Farmer's Delight hanging canvas sign)
        {"assets/regions_unexplored/blockstates/baobab_sign.json", str_bytes(R"({"variants":{"":{"model":"regions_unexplored:block/baobab_sign"}}})")},
        {"assets/regions_unexplored/models/block/baobab_sign.json", str_bytes(R"({"textures":{"particle":"minecraft:block/oak_planks"}})")},
        {"assets/regions_unexplored/textures/entity/signs/baobab.png", sign64_png},
        {"assets/farmersdelight/blockstates/black_hanging_canvas_sign.json", str_bytes(R"({"variants":{"":{"model":"farmersdelight:block/canvas_sign"}}})")},
        {"assets/farmersdelight/models/block/canvas_sign.json", str_bytes(R"({"textures":{"particle":"minecraft:block/oak_planks"}})")},
        {"assets/farmersdelight/textures/entity/signs/hanging/canvas_black.png", canvas64_png},

        // 6. Chisel pillar (-ctmv 2x2 companion) & Chisel 48x48 random with mismatched extra.size=2
        {"assets/chisel/textures/block/rough.png", pillar_base},
        {"assets/chisel/textures/block/rough.png.mcmeta", str_bytes(R"({"ctm":{"ctm_version":1,"type":"pillar","textures":["chisel:block/rough-ctmv"]}})")},
        {"assets/chisel/textures/block/rough-ctmv.png", pillar_ctmv},
        {"assets/chisel/blockstates/rough_pillar.json", str_bytes(R"({"variants":{"":{"model":"chisel:block/rough_pillar"}}})")},
        {"assets/chisel/models/block/rough_pillar.json", str_bytes(cube_model("chisel:block/rough"))},
        {"assets/chisel/textures/block/chaotic-3x3.png", rand48_png},
        {"assets/chisel/textures/block/chaotic-3x3.png.mcmeta", str_bytes(R"({"ctm":{"ctm_version":1,"type":"random","extra":{"size":2}}})")},

        // 7. Macaw's Fences oak_hedge & Regions Unexplored clover grayscale tinting
        {"assets/mcwfences/textures/block/oak_leaves.png", gray_leaf},
        {"assets/mcwfences/blockstates/oak_hedge.json", str_bytes(R"({"variants":{"":{"model":"mcwfences:block/oak_hedge"}}})")},
        {"assets/mcwfences/models/block/oak_hedge.json", str_bytes(cube_model("mcwfences:block/oak_leaves", 0))},
        {"assets/regions_unexplored/textures/block/clover.png", gray_leaf},
        {"assets/regions_unexplored/blockstates/clover.json", str_bytes(R"({"variants":{"":{"model":"regions_unexplored:block/clover"}}})")},
        {"assets/regions_unexplored/models/block/clover.json", str_bytes(cube_model("regions_unexplored:block/clover", 0))},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"m", "Wave3A", assets::SourceLayer::Mod, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    // Verify 48x48 Chisel random with size=2 correctly slices to 3x3 of 16x16 instead of 24x24!
    auto rand48 = textures.load_texture("chisel:block/chaotic-3x3");
    REQUIRE(rand48.ok());
    CHECK(rand48.value()->frame_width == 16);
    CHECK(rand48.value()->frame_height == 16);
    CHECK(rand48.value()->sprite_sheet.cols == 3);
    CHECK(rand48.value()->sprite_sheet.rows == 3);

    // Verify OBJ .mtl mapped `mat_brick` -> `#surf` -> `minecraft:block/bricks` while preserving raw material name
    auto obj_m = models.load_model("demo:block/obj_widget");
    REQUIRE(obj_m.ok());
    REQUIRE(obj_m.value()->obj_triangles.size() == 1);
    CHECK(obj_m.value()->obj_triangles[0].material == "mat_brick");
    REQUIRE(obj_m.value()->textures.contains("mat_brick"));
    CHECK(obj_m.value()->textures.at("mat_brick") == "minecraft:block/bricks");

    // Verify built-in defaults hide Create multiblock air helpers
    assets::ModAdapterRegistry adapters;
    adapters.load_builtin_defaults();
    CHECK(adapters.is_hidden_technical_block("create:water_wheel_structure"));
    CHECK(adapters.is_hidden_technical_block("create:crushing_wheel_controller"));
    CHECK(adapters.is_hidden_technical_block("supplementaries:structure_temp"));

    // Build chunk with all test blocks
    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};

    // Domum Ornamentum shingle with 2-slot textureData
    chunk->set_block(1, 64, 2, binterner.intern(world::BlockState{"domum_ornamentum:shingle", {}, {}}));
    {
        nbt::NbtCompound td;
        td.set("minecraft:block/oak_planks", nbt::NbtTag(std::string("minecraft:spruce_planks")));
        td.set("domum_ornamentum:block/shingle_cap", nbt::NbtTag(std::string("minecraft:bricks")));
        nbt::NbtCompound r;
        r.set("id", nbt::NbtTag(std::string("domum_ornamentum:materially_textured")));
        r.set("textureData", nbt::NbtTag(std::move(td)));
        chunk->block_entities.push_back({{1, 64, 2}, "domum_ornamentum:materially_textured", serialize_nbt_compound(std::move(r))});
    }

    // Supplementaries timber frame with Mimic=bricks
    chunk->set_block(3, 64, 2, binterner.intern(world::BlockState{"supplementaries:timber_frame", {}, {}}));
    {
        nbt::NbtCompound mim;
        mim.set("Name", nbt::NbtTag(std::string("minecraft:bricks")));
        nbt::NbtCompound r;
        r.set("id", nbt::NbtTag(std::string("supplementaries:timber_frame")));
        r.set("Mimic", nbt::NbtTag(std::move(mim)));
        chunk->block_entities.push_back({{3, 64, 2}, "supplementaries:timber_frame", serialize_nbt_compound(std::move(r))});
    }

    // Bare model + legacy blocks/ texture
    chunk->set_block(5, 64, 2, binterner.intern(world::BlockState{"legacy:furnace_x", {}, {}}));

    // Modded signs
    chunk->set_block(7, 64, 2, binterner.intern(world::BlockState{"regions_unexplored:baobab_sign", {{"rotation", "4"}}, {}}));
    chunk->set_block(9, 64, 2, binterner.intern(world::BlockState{"farmersdelight:black_hanging_canvas_sign", {{"rotation", "0"}}, {}}));

    // Chisel pillar stacked 2 high (so companion -ctmv activates!)
    const auto pillar_sid = binterner.intern(world::BlockState{"chisel:rough_pillar", {}, {}});
    chunk->set_block(11, 64, 2, pillar_sid);
    chunk->set_block(11, 65, 2, pillar_sid);

    // Macaw's oak_hedge & RU clover
    chunk->set_block(13, 64, 2, binterner.intern(world::BlockState{"mcwfences:oak_hedge", {}, {}}));
    chunk->set_block(15, 64, 2, binterner.intern(world::BlockState{"regions_unexplored:clover", {}, {}}));

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    mesher::MeshOptions opts{};
    opts.adapters = &adapters;
    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {1, 64, 2}, {15, 65, 2}, opts);
    REQUIRE(mesh.ok());
    CHECK(mesh.value().stats.missing_model_blocks == 0);
    check_all_triangles_outward_ccw(mesh.value());

    auto has_tex_sub = [&](std::string_view needle) {
        for (const auto& tid : mesh.value().texture_ids) {
            if (tid.find(needle) != std::string::npos) return true;
        }
        return false;
    };
    CHECK(has_tex_sub("minecraft:block/spruce_planks"));
    CHECK(has_tex_sub("minecraft:block/bricks"));
    CHECK(has_tex_sub("supplementaries:block/timber_border"));
    CHECK(has_tex_sub("legacy:blocks/furnace_skin"));
    CHECK(has_tex_sub("regions_unexplored:entity/signs/baobab"));
    CHECK(has_tex_sub("farmersdelight:entity/signs/hanging/canvas_black"));
    CHECK(has_tex_sub("mmep:qtile/chisel:block/rough#lin_"));

    // Verify grayscale oak_hedge and clover both received biome tint (not white 255,255,255)
    bool tinted_hedge = false;
    bool tinted_clover = false;
    for (const auto& b : mesh.value().batches) {
        if (b.vertices.empty()) continue;
        const auto& tid = mesh.value().texture_ids[b.texture_index];
        const auto col = b.vertices[0].color;
        if (tid == "mcwfences:block/oak_leaves") {
            tinted_hedge = (col != std::array<std::uint8_t, 4>{255, 255, 255, 255});
        } else if (tid == "regions_unexplored:block/clover") {
            tinted_clover = (col != std::array<std::uint8_t, 4>{255, 255, 255, 255});
        }
    }
    CHECK(tinted_hedge);
    CHECK(tinted_clover);
}

TEST_CASE("Modding API v2: sign_board primitive, rotation_deg & per-face textures emit outward CCW geometry",
          "[mod_codecs][adapters][v2]") {
    const auto front_png = make_solid_png(16, 16, {230, 50, 50, 255});
    const auto back_png  = make_solid_png(16, 16, {60, 60, 70, 255});
    const auto top_png   = make_solid_png(16, 16, {80, 180, 90, 255});
    const auto bot_png   = make_solid_png(16, 16, {120, 90, 60, 255});
    const auto east_png  = make_solid_png(16, 16, {90, 130, 220, 255});
    const auto west_png  = make_solid_png(16, 16, {220, 190, 60, 255});
    const auto post_png  = make_solid_png(16, 16, {150, 150, 155, 255});

    auto z = io::create_zip_in_memory({
        {"assets/mymod/textures/block/sign_front.png", front_png},
        {"assets/mymod/textures/block/sign_back.png", back_png},
        {"assets/mymod/textures/block/crate_top.png", top_png},
        {"assets/mymod/textures/block/crate_bottom.png", bot_png},
        {"assets/mymod/textures/block/crate_east.png", east_png},
        {"assets/mymod/textures/block/crate_west.png", west_png},
        {"assets/mymod/textures/block/metal_post.png", post_png},
    });
    REQUIRE(z.ok());

    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"m", "V2Ext", assets::SourceLayer::Mod, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    assets::ModAdapterRegistry adapters;
    const std::string v2_json = R"({
        "schema_version": 2,
        "texture_aliases": {
            "mymod:block/virtual_front": "mymod:block/sign_front"
        },
        "geometry_templates": {
            "mymod:standing_sign": {
                "facing_rotate": true,
                "primitives": [
                    {
                        "type": "sign_board",
                        "mount": "standing",
                        "post": true,
                        "post_width": 1.6,
                        "post_texture": "mymod:block/metal_post",
                        "texture": "mymod:block/sign_back",
                        "faces": {
                            "north": "mymod:block/virtual_front",
                            "south": "mymod:block/sign_back"
                        }
                    }
                ]
            },
            "mymod:wall_plaque": {
                "facing_rotate": true,
                "primitives": [
                    {
                        "type": "sign_board",
                        "mount": "wall",
                        "texture": "mymod:block/sign_back",
                        "faces": {
                            "north": {"texture": "mymod:block/sign_front"}
                        }
                    }
                ]
            },
            "mymod:rotated_crate": {
                "facing_rotate": false,
                "rotation_deg": 90,
                "primitives": [
                    {
                        "type": "box",
                        "from": [2, 0, 2],
                        "to": [14, 12, 14],
                        "rotation_deg": [0, 45, 15],
                        "origin": [8, 6, 8],
                        "faces": {
                            "up": "mymod:block/crate_top",
                            "down": "mymod:block/crate_bottom",
                            "north": "mymod:block/sign_front",
                            "south": "mymod:block/sign_back",
                            "east": "mymod:block/crate_east",
                            "west": "mymod:block/crate_west"
                        }
                    }
                ]
            },
            "mymod:barrel_pipe": {
                "facing_rotate": false,
                "primitives": [
                    {
                        "type": "cylinder",
                        "center": [8, 8, 8],
                        "radius": 6,
                        "height": 14,
                        "axis": "y",
                        "segments": 8,
                        "rotation_deg": 30,
                        "texture": "mymod:block/sign_back",
                        "faces": {
                            "up": "mymod:block/crate_top",
                            "down": "mymod:block/crate_bottom"
                        }
                    }
                ]
            },
            "mymod:gabled_roof": {
                "facing_rotate": true,
                "primitives": [
                    {
                        "type": "sloped_roof",
                        "from": [0, 0, 0],
                        "to": [16, 16, 16],
                        "texture": "mymod:block/sign_back",
                        "faces": {
                            "up": "mymod:block/crate_top",
                            "down": "mymod:block/crate_bottom",
                            "north": "mymod:block/sign_front",
                            "east": "mymod:block/crate_east",
                            "west": "mymod:block/crate_west"
                        }
                    }
                ]
            }
        }
    })";
    auto load_res = adapters.load_from_json(v2_json, "v2_ext.json");
    REQUIRE(load_res.ok());
    CHECK(adapters.geometry_template_count() == 5);
    CHECK(adapters.geometry_templates().size() == 5);

    const auto* standing_rule = adapters.find_geometry_template("mymod:standing_sign");
    REQUIRE(standing_rule != nullptr);
    REQUIRE(standing_rule->primitives.size() == 1);
    CHECK(standing_rule->primitives[0].kind == assets::ParametricPrimitiveKind::SignBoard);
    CHECK(standing_rule->primitives[0].sign_has_post);
    CHECK(standing_rule->primitives[0].face_textures[2] == "mymod:block/virtual_front");

    const auto* crate_rule = adapters.find_geometry_template("mymod:rotated_crate");
    REQUIRE(crate_rule != nullptr);
    CHECK(crate_rule->rotation_deg[1] == 90.0f);
    CHECK(crate_rule->primitives[0].rotation_deg[1] == 45.0f);
    CHECK(crate_rule->primitives[0].rotation_deg[2] == 15.0f);

    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};

    // Standing sign with Minecraft 0..15 rotation=4 (West)
    chunk->set_block(1, 64, 2, binterner.intern(world::BlockState{"mymod:standing_sign", {{"rotation", "4"}}, {}}));
    // Wall plaque facing East
    chunk->set_block(4, 64, 2, binterner.intern(world::BlockState{"mymod:wall_plaque", {{"facing", "east"}}, {}}));
    // Multi-face rotated crate
    chunk->set_block(7, 64, 2, binterner.intern(world::BlockState{"mymod:rotated_crate", {}, {}}));
    // Barrel cylinder with per-face caps
    chunk->set_block(10, 64, 2, binterner.intern(world::BlockState{"mymod:barrel_pipe", {}, {}}));
    // Per-face sloped roof
    chunk->set_block(13, 64, 2, binterner.intern(world::BlockState{"mymod:gabled_roof", {{"facing", "south"}}, {}}));

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    mesher::MeshOptions opts{};
    opts.adapters = &adapters;
    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {1, 64, 2}, {14, 65, 3}, opts);
    REQUIRE(mesh.ok());
    CHECK(mesh.value().stats.missing_model_blocks == 0);
    check_all_triangles_outward_ccw(mesh.value());

    // Verify ALL 7 distinct textures (including aliased virtual_front -> sign_front and post_texture) were emitted
    auto has_tex = [&](std::string_view tid) {
        return std::find(mesh.value().texture_ids.begin(), mesh.value().texture_ids.end(), tid) !=
               mesh.value().texture_ids.end();
    };
    CHECK(has_tex("mymod:block/sign_front"));
    CHECK(has_tex("mymod:block/sign_back"));
    CHECK(has_tex("mymod:block/crate_top"));
    CHECK(has_tex("mymod:block/crate_bottom"));
    CHECK(has_tex("mymod:block/crate_east"));
    CHECK(has_tex("mymod:block/crate_west"));
    CHECK(has_tex("mymod:block/metal_post"));

    // Verify standing sign rotation=4 (West) actually rotated its front face normal to (-1, 0, 0)
    auto sign_only = mesher::mesh_snapshot_box(snap, models, textures, biomes, {1, 64, 2}, {1, 64, 2}, opts);
    REQUIRE(sign_only.ok());
    check_all_triangles_outward_ccw(sign_only.value());
    // Board (6 faces = 12 tris) + Post with post_width=1.6 > board thickness 1.34 (6 faces = 12 tris) = 24 triangles!
    CHECK(sign_only.value().stats.total_triangles == 24);
    bool front_faces_west_full_uv = false;
    for (const auto& b : sign_only.value().batches) {
        if (sign_only.value().texture_ids[b.texture_index] == "mymod:block/sign_front") {
            REQUIRE(b.vertices.size() >= 4);
            // Normal should point West (-X)
            if (b.vertices[0].normal[0] < -0.95f && std::fabs(b.vertices[0].normal[2]) < 0.05f) {
                // Full 0..1 UVs on sign front face
                float min_u = 1.0f, max_u = 0.0f, min_v = 1.0f, max_v = 0.0f;
                for (const auto& v : b.vertices) {
                    min_u = std::min(min_u, v.uv[0]);
                    max_u = std::max(max_u, v.uv[0]);
                    min_v = std::min(min_v, v.uv[1]);
                    max_v = std::max(max_v, v.uv[1]);
                }
                if (min_u <= 0.01f && max_u >= 0.99f && min_v <= 0.01f && max_v >= 0.99f) {
                    front_faces_west_full_uv = true;
                }
            }
        }
    }
    CHECK(front_faces_west_full_uv);

    // Verify wall_plaque facing=east sits flush against the West (-X) wall (min X == 0 in local mesh space)
    auto wall_only = mesher::mesh_snapshot_box(snap, models, textures, biomes, {4, 64, 2}, {4, 64, 2}, opts);
    REQUIRE(wall_only.ok());
    CHECK(wall_only.value().stats.total_triangles == 12); // Board only, no post
    float wall_min_x = 1e9f;
    for (const auto& b : wall_only.value().batches) {
        for (const auto& v : b.vertices) {
            wall_min_x = std::min(wall_min_x, v.pos[0]);
        }
    }
    // MeshResult coordinates are relative to min_pos={4,64,2}; facing=east puts +Z back at local x=0.0
    CHECK(std::fabs(wall_min_x - 0.0f) < 1e-4f);

    // Verify rotated_crate's rule rotation_deg (90 Y) + prim rotation_deg ([0, 45, 15]) tilted the Up face normal
    auto crate_only = mesher::mesh_snapshot_box(snap, models, textures, biomes, {7, 64, 2}, {7, 64, 2}, opts);
    REQUIRE(crate_only.ok());
    check_all_triangles_outward_ccw(crate_only.value());
    bool top_face_tilted = false;
    for (const auto& b : crate_only.value().batches) {
        if (crate_only.value().texture_ids[b.texture_index] == "mymod:block/crate_top") {
            REQUIRE(b.vertices.size() >= 4);
            // 15 deg Z tilt -> normal.y ~= cos(15 deg) ~= 0.966, horizontal length ~= sin(15 deg) ~= 0.259
            const float ny = b.vertices[0].normal[1];
            const float horiz = std::hypot(b.vertices[0].normal[0], b.vertices[0].normal[2]);
            if (std::fabs(ny - 0.9659f) < 0.01f && std::fabs(horiz - 0.2588f) < 0.01f) {
                top_face_tilted = true;
            }
        }
    }
    CHECK(top_face_tilted);
}

TEST_CASE("Modding API v2: generate_missing_blocks_adapter_template_v2 round-trips cleanly & resolves missing blocks",
          "[mod_codecs][adapters][v2]") {
    // 1. Empty map still emits valid v2 JSON skeleton
    const std::string empty_json = assets::generate_missing_blocks_adapter_template_v2({});
    assets::ModAdapterRegistry empty_reg;
    auto empty_res = empty_reg.load_from_json(empty_json, "empty_template.json");
    REQUIRE(empty_res.ok());
    CHECK(empty_res.value() == 0);

    // 2. Diverse missing blocks get inferred primitives (sign_board, sloped_roof, cylinder, box)
    const std::map<std::string, std::size_t> missing_counts{
        {"custommod:neon_wall_sign", 4},
        {"custommod:town_sign", 2},
        {"custommod:clay_roof", 18},
        {"custommod:steel_pipe", 7},
        {"custommod:mystery_crate", 12},
    };
    const std::string gen_json = assets::generate_missing_blocks_adapter_template_v2(missing_counts);
    CHECK(gen_json.find("\"schema_version\": 2") != std::string::npos);

    assets::ModAdapterRegistry reg;
    auto load_res = reg.load_from_json(gen_json, "generated_mmep_adapter.json");
    REQUIRE(load_res.ok());
    CHECK(reg.geometry_template_count() == missing_counts.size());

    const auto* wall_sign_r = reg.find_geometry_template("custommod:neon_wall_sign");
    REQUIRE(wall_sign_r != nullptr);
    CHECK(wall_sign_r->primitives[0].kind == assets::ParametricPrimitiveKind::SignBoard);
    CHECK_FALSE(wall_sign_r->primitives[0].sign_has_post);

    const auto* stand_sign_r = reg.find_geometry_template("custommod:town_sign");
    REQUIRE(stand_sign_r != nullptr);
    CHECK(stand_sign_r->primitives[0].kind == assets::ParametricPrimitiveKind::SignBoard);
    CHECK(stand_sign_r->primitives[0].sign_has_post);

    const auto* roof_r = reg.find_geometry_template("custommod:clay_roof");
    REQUIRE(roof_r != nullptr);
    CHECK(roof_r->primitives[0].kind == assets::ParametricPrimitiveKind::SlopedRoof);

    const auto* pipe_r = reg.find_geometry_template("custommod:steel_pipe");
    REQUIRE(pipe_r != nullptr);
    CHECK(pipe_r->primitives[0].kind == assets::ParametricPrimitiveKind::Cylinder);

    const auto* crate_r = reg.find_geometry_template("custommod:mystery_crate");
    REQUIRE(crate_r != nullptr);
    CHECK(crate_r->primitives[0].kind == assets::ParametricPrimitiveKind::Box);
    CHECK(crate_r->full_opaque);

    // 3. Meshing all 5 blocks using the generated adapter leaves 0 missing blocks and valid CCW geometry!
    const auto solid_png = make_solid_png(16, 16, {140, 140, 140, 255});
    auto z = io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", solid_png},
        {"assets/minecraft/textures/block/oak_planks.png", solid_png},
        {"assets/minecraft/textures/block/deepslate_tiles.png", solid_png},
    });
    REQUIRE(z.ok());
    assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"v", "V", assets::SourceLayer::VanillaBase, {}, true, 0}, z.value()).ok());
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModelResolver models(vfs);

    world::BlockStateInterner binterner;
    world::BiomeInterner bio_interner;
    auto chunk = std::make_shared<world::ChunkData>();
    chunk->pos = {0, 0};
    chunk->set_block(1, 64, 2, binterner.intern(world::BlockState{"custommod:neon_wall_sign", {{"facing", "north"}}, {}}));
    chunk->set_block(3, 64, 2, binterner.intern(world::BlockState{"custommod:town_sign", {{"rotation", "0"}}, {}}));
    chunk->set_block(5, 64, 2, binterner.intern(world::BlockState{"custommod:clay_roof", {{"facing", "west"}}, {}}));
    chunk->set_block(7, 64, 2, binterner.intern(world::BlockState{"custommod:steel_pipe", {}, {}}));
    chunk->set_block(9, 64, 2, binterner.intern(world::BlockState{"custommod:mystery_crate", {}, {}}));

    mesher::ChunkGridSnapshot snap;
    snap.block_interner = &binterner;
    snap.biome_interner = &bio_interner;
    snap.chunks[{0, 0}] = chunk;

    mesher::MeshOptions opts{};
    opts.adapters = &reg;
    auto mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, {1, 64, 2}, {9, 64, 2}, opts);
    REQUIRE(mesh.ok());
    CHECK(mesh.value().stats.missing_model_blocks == 0);
    CHECK(mesh.value().stats.missing_block_counts.empty());
    check_all_triangles_outward_ccw(mesh.value());
}
