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

#include <stb_image_write.h>

#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace {

std::vector<std::uint8_t> to_bytes_z(const std::string& s) {
    return std::vector<std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(s.data()),
        reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
}

std::vector<std::uint8_t> make_png_z(
    int w, int h,
    std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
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

} // namespace

TEST_CASE("Step Z: ModAdapterRegistry parses aliases, tints, alpha overrides, hidden blocks & VFS", "[step-z][adapters]") {
    mmep::assets::ModAdapterRegistry reg;
    reg.load_builtin_defaults();
    CHECK(reg.is_hidden_technical_block("minecraft:light"));
    CHECK(reg.find_block_alias("framedblocks:framed_cube") != nullptr);

    // Malformed JSON must fail cleanly without throwing
    CHECK_FALSE(reg.load_from_json("{bad json", "broken.json").ok());

    const std::string adapter_json = R"({
        "schema_version": 1,
        "hidden_technical_blocks": ["mymod:hitbox"],
        "block_aliases": {
            "mymod:dyn_stone": {
                "target": "minecraft:stone",
                "tint": "#123456"
            }
        },
        "texture_aliases": {
            "mymod:block/virt": "mymod:block/real"
        },
        "block_tints": {
            "mymod:leaf_custom": "foliage",
            "mymod:water_custom": "water"
        },
        "alpha_overrides": {
            "mymod:glass_solid": "opaque"
        }
    })";

    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/mymod/mmep_adapter.json", to_bytes_z(adapter_json)},
    });
    REQUIRE(zip_res.ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source(
                {"mymod", "mymod", mmep::assets::SourceLayer::Mod, {}, true, 0},
                zip_res.value()).ok());

    CHECK(reg.load_from_vfs(vfs) >= 5);
    CHECK(reg.is_hidden_technical_block("mymod:hitbox"));
    const auto* alias = reg.find_block_alias("mymod:dyn_stone");
    REQUIRE(alias != nullptr);
    CHECK(alias->target_block_id == "minecraft:stone");
    REQUIRE(alias->tint.has_value());
    CHECK(alias->tint->kind == mmep::assets::AdapterTintKind::Fixed);
    CHECK(alias->tint->fixed_rgba[0] == 0x12);
    CHECK(alias->tint->fixed_rgba[1] == 0x34);
    CHECK(alias->tint->fixed_rgba[2] == 0x56);
    CHECK(reg.find_texture_alias("mymod:block/virt") == "mymod:block/real");
    CHECK(reg.find_block_tint("mymod:leaf_custom")->kind == mmep::assets::AdapterTintKind::Foliage);
    CHECK(reg.find_block_tint("mymod:water_custom")->kind == mmep::assets::AdapterTintKind::Water);
    CHECK(reg.find_alpha_override("mymod:glass_solid") == mmep::assets::AlphaClass::Opaque);
}

TEST_CASE("Step Z: Mesher applies ModAdapter aliases, hidden blocks & fixed hex tint", "[step-z][mesher][adapters]") {
    const std::string stone_bs = R"({"variants":{"":{"model":"minecraft:block/stone"}}})";
    const std::string stone_m = R"({"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"up":{"texture":"minecraft:block/stone"}}}]})";
    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/blockstates/stone.json", to_bytes_z(stone_bs)},
        {"assets/minecraft/models/block/stone.json", to_bytes_z(stone_m)},
        {"assets/minecraft/textures/block/stone.png", make_png_z(16, 16, 255, 255, 255, 255)},
    });
    REQUIRE(zip_res.ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source(
                {"v", "v", mmep::assets::SourceLayer::VanillaBase, {}, true, 0},
                zip_res.value()).ok());
    mmep::assets::ModAdapterRegistry reg;
    REQUIRE(reg.load_from_json(R"({
        "hidden_technical_blocks": ["mymod:ghost"],
        "block_aliases": {
            "mymod:proxy": {"target": "minecraft:stone", "tint": "#204080"}
        }
    })", "test").ok());

    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    mmep::world::BlockStateInterner b_int;
    mmep::world::BiomeInterner bm_int;
    auto chunk = std::make_shared<mmep::world::ChunkData>();
    chunk->pos = {0, 0};

    mmep::world::BlockState ghost;
    ghost.id = "mymod:ghost";
    chunk->set_block(2, 10, 2, b_int.intern(ghost));

    mmep::world::BlockState proxy;
    proxy.id = "mymod:proxy";
    chunk->set_block(5, 10, 2, b_int.intern(proxy));

    mmep::mesher::ChunkGridSnapshot snap{};
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks[{0, 0}] = chunk;

    mmep::mesher::MeshOptions opts{};
    opts.adapters = &reg;
    auto m_res = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {0, 10, 0}, {8, 11, 4}, opts);
    REQUIRE(m_res.ok());
    const auto& m = m_res.value();
    CHECK(m.stats.missing_model_blocks == 0);
    bool saw_tinted_stone = false;
    for (const auto& b : m.batches) {
        if (!b.indices.empty() && m.texture_ids[b.texture_index] == "minecraft:block/stone") {
            for (const auto& v : b.vertices) {
                if (v.color[0] == 0x20 && v.color[1] == 0x40 && v.color[2] == 0x80) {
                    saw_tinted_stone = true;
                }
            }
        }
    }
    CHECK(saw_tinted_stone);
}

TEST_CASE("Step Z: Authentic 3D shulker box, signs, hanging sign & conduit meshing", "[step-z][mesher]") {
    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/entity/shulker/shulker_red.png", make_png_z(64, 64, 180, 40, 40, 255)},
        {"assets/minecraft/textures/entity/signs/oak.png", make_png_z(64, 32, 160, 120, 70, 255)},
        {"assets/minecraft/textures/entity/signs/hanging/oak.png", make_png_z(64, 32, 150, 110, 60, 255)},
        {"assets/minecraft/textures/entity/conduit/base.png", make_png_z(32, 16, 120, 180, 200, 255)},
        {"assets/minecraft/textures/entity/conduit/cage.png", make_png_z(32, 16, 190, 220, 230, 255)},
    });
    REQUIRE(zip_res.ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source(
                {"v", "v", mmep::assets::SourceLayer::VanillaBase, {}, true, 0},
                zip_res.value()).ok());
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    mmep::world::BlockStateInterner b_int;
    mmep::world::BiomeInterner bm_int;
    auto chunk = std::make_shared<mmep::world::ChunkData>();
    chunk->pos = {0, 0};

    mmep::world::BlockState sb;
    sb.id = "minecraft:red_shulker_box";
    sb.properties["facing"] = "east";
    chunk->set_block(1, 10, 1, b_int.intern(sb));

    mmep::world::BlockState sg;
    sg.id = "minecraft:oak_sign";
    sg.properties["rotation"] = "4";
    chunk->set_block(4, 10, 1, b_int.intern(sg));

    mmep::world::BlockState hsg;
    hsg.id = "minecraft:oak_wall_hanging_sign";
    hsg.properties["facing"] = "south";
    chunk->set_block(7, 10, 1, b_int.intern(hsg));

    mmep::world::BlockState cd;
    cd.id = "minecraft:conduit";
    chunk->set_block(10, 10, 1, b_int.intern(cd));

    mmep::mesher::ChunkGridSnapshot snap{};
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks[{0, 0}] = chunk;

    auto m_res = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {0, 10, 0}, {12, 12, 4});
    REQUIRE(m_res.ok());
    std::set<std::string> seen;
    for (const auto& b : m_res.value().batches) {
        if (!b.indices.empty()) {
            seen.insert(m_res.value().texture_ids[b.texture_index]);
        }
    }
    CHECK(seen.contains("minecraft:entity/shulker/shulker_red"));
    CHECK(seen.contains("minecraft:entity/signs/oak"));
    CHECK(seen.contains("minecraft:entity/signs/hanging/oak"));
    CHECK(seen.contains("minecraft:entity/conduit/base"));
    CHECK(seen.contains("minecraft:entity/conduit/cage"));
}
