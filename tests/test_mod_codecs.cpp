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

#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cstdint>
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
