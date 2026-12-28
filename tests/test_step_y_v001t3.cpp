// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include <catch2/catch_test_macros.hpp>

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/obj_exporter.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/render/camera.hpp"
#include "mmep/render/texture_atlas.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/world_generator.hpp"
#include "mmep/world/world_session.hpp"

#include <stb_image.h>
#include <stb_image_write.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace {

struct ScopedTempDirY {
    std::filesystem::path dir;
    explicit ScopedTempDirY(const std::string& tag) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        dir = std::filesystem::temp_directory_path() /
              ("mmep_test_step_y_" + tag + "_" + std::to_string(stamp));
        std::filesystem::create_directories(dir);
    }
    ~ScopedTempDirY() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

std::vector<std::uint8_t> make_png_y(
    int w, int h,
    std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a,
    bool cutout_hole = false) {
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4ULL);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                   static_cast<std::size_t>(x)) * 4ULL;
            rgba[i + 0] = r;
            rgba[i + 1] = g;
            rgba[i + 2] = b;
            rgba[i + 3] = (cutout_hole && x == 0 && y == 0) ? 0U : a;
        }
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

std::vector<std::uint8_t> to_bytes(const std::string& s) {
    return std::vector<std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(s.data()),
        reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
}

} // namespace

TEST_CASE("Step Y: WorldSession::clear_clean_cache drops clean chunks and preserves dirty", "[step-y][world]") {
    ScopedTempDirY tmp("clear_clean");
    mmep::world::BenchWorldOptions gen_opts{};
    gen_opts.output_dir = tmp.dir / "w";
    gen_opts.preset = "debug-grid";
    REQUIRE(mmep::world::generate_bench_world(gen_opts).ok());

    auto ws_res = mmep::world::WorldSession::open(tmp.dir / "w", "minecraft:overworld");
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();

    auto c0 = ws.get_chunk_shared({0, 0});
    auto c1 = ws.get_chunk_shared({1, 0});
    REQUIRE(c0.ok());
    REQUIRE(c1.ok());
    REQUIRE(ws.loaded_chunk_count() >= 2);

    // Mutate one block so chunk (0,0) becomes dirty
    mmep::world::BlockState stone;
    stone.id = "minecraft:stone";
    REQUIRE(ws.set_block({0, 70, 0}, ws.block_interner().intern(stone)).ok());
    REQUIRE(ws.dirty_chunk_count() >= 1);

    ws.clear_clean_cache();
    CHECK(ws.find_loaded_chunk_shared({0, 0}) != nullptr);
    CHECK(ws.find_loaded_chunk_shared({1, 0}) == nullptr);
}

TEST_CASE("Step Y: Legacy minecraft:item with Health NBT is not a living mob", "[step-y][chunk]") {
    mmep::nbt::NbtCompound item;
    item.set("id", mmep::nbt::NbtTag(std::string("Item")));
    item.set("Health", mmep::nbt::NbtTag(static_cast<std::int16_t>(5)));
    mmep::nbt::NbtList pos;
    pos.element_type = mmep::nbt::TagType::Double;
    pos.items.emplace_back(2.5);
    pos.items.emplace_back(64.0);
    pos.items.emplace_back(3.5);
    item.set("Pos", mmep::nbt::NbtTag(std::move(pos)));

    mmep::nbt::NbtList list;
    list.element_type = mmep::nbt::TagType::Compound;
    list.items.emplace_back(std::move(item));

    const auto parsed = mmep::world::parse_entities_nbt_list(list);
    REQUIRE(parsed.size() == 1);
    CHECK(parsed[0].id == "minecraft:item");
    CHECK_FALSE(parsed[0].is_living_mob);
}

TEST_CASE("Step Y: DynamicTextureAtlas isolates shelf 0 from regular block tiles", "[step-y][atlas]") {
    mmep::assets::AssetVfs vfs;
    const auto stone_png = make_png_y(16, 16, 128, 128, 128, 255);
    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", stone_png},
    });
    REQUIRE(zip_res.ok());
    REQUIRE(vfs.add_memory_zip_source(
                {"s0", "s0", mmep::assets::SourceLayer::VanillaBase, {}, true, 0},
                zip_res.value()).ok());

    mmep::assets::TextureRegistry textures(vfs);
    mmep::render::DynamicTextureAtlas atlas(512, 512, 2);

    const auto uv = atlas.ensure_texture("minecraft:block/stone", textures);
    // Regular tile must NOT be placed on shelf 0 (y=0..31) next to red barrier_fallback
    const float pixel_y = uv.v0 * static_cast<float>(atlas.height());
    CHECK(pixel_y >= 32.0f);
}

TEST_CASE("Step Y: Camera ortho screen_ray depth >= 16384 for giant worlds", "[step-y][camera]") {
    mmep::render::Camera cam;
    cam.focus_box({0, 64, 0}, {0, 64, 0});
    cam.set_mode(mmep::render::CameraMode::IsometricOrtho);
    cam.set_ortho_height(256.0);
    const auto ray = cam.screen_ray(0.0f, 0.0f, 16.0f / 9.0f);
    const double dist = glm::length(ray.origin - glm::dvec3(0.5, 64.5, 0.5));
    CHECK(dist >= 16384.0);
}

TEST_CASE("Step Y: forge:composite keeps private #texture scope per child", "[step-y][assets]") {
    const std::string comp_json = R"({
        "loader": "forge:composite",
        "children": {
            "a": {
                "textures": {"t": "minecraft:block/red"},
                "elements": [{"from":[0,0,0],"to":[8,8,8],"faces":{"up":{"texture":"#t"}}}]
            },
            "b": {
                "textures": {"t": "minecraft:block/blue"},
                "elements": [{"from":[8,0,0],"to":[16,8,8],"faces":{"up":{"texture":"#t"}}}]
            }
        }
    })";
    const std::string bs_json = R"({"variants":{"":{"model":"testmod:block/comp"}}})";
    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/testmod/blockstates/comp.json", to_bytes(bs_json)},
        {"assets/testmod/models/block/comp.json", to_bytes(comp_json)},
    });
    REQUIRE(zip_res.ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source(
                {"tmod", "tmod", mmep::assets::SourceLayer::Mod, {}, true, 0},
                zip_res.value()).ok());
    mmep::assets::ModelResolver models(vfs);
    const auto app = models.resolve("testmod:comp", {}, 0);
    REQUIRE_FALSE(app.is_missing_fallback);
    REQUIRE(!app.parts.empty());
    std::set<std::string> up_tex;
    for (const auto& p : app.parts) {
        for (const auto& e : p.model->elements) {
            const auto& up = e.faces[static_cast<std::size_t>(mmep::assets::Direction::Up)];
            if (up.has_value()) up_tex.insert(up->texture);
        }
    }
    CHECK(up_tex.contains("minecraft:block/red"));
    CHECK(up_tex.contains("minecraft:block/blue"));
}

TEST_CASE("Step Y: Fabric Jar-in-Jar mounts nested mod assets below parent", "[step-y][vfs]") {
    ScopedTempDirY tmp("jij");
    auto inner_zip = mmep::io::create_zip_in_memory({
        {"assets/nested/textures/block/a.png", make_png_y(16, 16, 10, 20, 30, 255)},
        {"assets/nested/textures/block/override.png", make_png_y(16, 16, 1, 1, 1, 255)},
    });
    REQUIRE(inner_zip.ok());

    const std::string fmj = R"({"id":"parent","jars":[{"file":"META-INF/jars/nested.jar"}]})";
    auto outer_zip = mmep::io::create_zip_in_memory({
        {"fabric.mod.json", to_bytes(fmj)},
        {"META-INF/jars/nested.jar", inner_zip.value()},
        {"assets/nested/textures/block/override.png", make_png_y(16, 16, 200, 200, 200, 255)},
    });
    REQUIRE(outer_zip.ok());
    const auto outer_path = tmp.dir / "parent.jar";
    {
        std::ofstream out(outer_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(outer_zip.value().data()),
                  static_cast<std::streamsize>(outer_zip.value().size()));
    }

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_path_source(
                {"parent", "parent", mmep::assets::SourceLayer::Mod, outer_path, true, 0}).ok());
    CHECK(vfs.exists("assets/nested/textures/block/a.png"));
    CHECK(vfs.exists("assets/nested/textures/block/override.png"));
    // Parent must override nested jar
    auto bytes = vfs.read_bytes("assets/nested/textures/block/override.png");
    REQUIRE(bytes.ok());
    int w = 0, h = 0, c = 0;
    unsigned char* px = stbi_load_from_memory(bytes.value().data(), static_cast<int>(bytes.value().size()), &w, &h, &c, 4);
    REQUIRE(px != nullptr);
    CHECK(px[0] == 200);
    stbi_image_free(px);
}

TEST_CASE("Step Y: Beds stay inside [0..1, 0..9/16, 0..1], bell adds gold body, water caps under ice", "[step-y][mesher]") {
    const auto bed_png = make_png_y(64, 64, 200, 50, 50, 255);
    const auto bell_png = make_png_y(32, 32, 230, 190, 50, 255);
    const auto pot_base = make_png_y(32, 32, 160, 100, 70, 255);
    const auto pot_heart = make_png_y(16, 16, 180, 110, 80, 255);
    const auto water_png = make_png_y(16, 16, 40, 80, 200, 180);
    const auto ice_png = make_png_y(16, 16, 160, 200, 255, 180);
    const std::string bell_bs = R"({"variants":{"attachment=floor,facing=north":{"model":"minecraft:block/bell_frame"}}})";
    const std::string bell_frame = R"({"elements":[{"from":[0,0,6],"to":[2,16,10],"faces":{"north":{"texture":"#p"}}}]})";
    const std::string ice_bs = R"({"variants":{"":{"model":"minecraft:block/ice"}}})";
    const std::string ice_model = R"({"parent":"block/cube_all","textures":{"all":"minecraft:block/ice"}})";
    const std::string cube_all = R"({"elements":[{"from":[0,0,0],"to":[16,16,16],"faces":{"up":{"texture":"#all"}}}]})";

    auto zip_res = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/entity/bed/red.png", bed_png},
        {"assets/minecraft/textures/entity/bell/bell_body.png", bell_png},
        {"assets/minecraft/textures/entity/decorated_pot/decorated_pot_base.png", pot_base},
        {"assets/minecraft/textures/entity/decorated_pot/decorated_pot_side.png", pot_base},
        {"assets/minecraft/textures/entity/decorated_pot/heart_pottery_pattern.png", pot_heart},
        {"assets/minecraft/textures/block/water_still.png", water_png},
        {"assets/minecraft/textures/block/ice.png", ice_png},
        {"assets/minecraft/blockstates/bell.json", to_bytes(bell_bs)},
        {"assets/minecraft/models/block/bell_frame.json", to_bytes(bell_frame)},
        {"assets/minecraft/blockstates/ice.json", to_bytes(ice_bs)},
        {"assets/minecraft/models/block/ice.json", to_bytes(ice_model)},
        {"assets/minecraft/models/block/cube_all.json", to_bytes(cube_all)},
    });
    REQUIRE(zip_res.ok());

    mmep::assets::AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source(
                {"sy", "sy", mmep::assets::SourceLayer::VanillaBase, {}, true, 0},
                zip_res.value()).ok());
    mmep::assets::ModelResolver models(vfs);
    mmep::assets::TextureRegistry textures(vfs);
    mmep::assets::BiomeColorRegistry biomes(vfs);

    mmep::world::BlockStateInterner b_int;
    mmep::world::BiomeInterner bm_int;
    auto chunk = std::make_shared<mmep::world::ChunkData>();
    chunk->pos = {0, 0};

    // Bed at (2, 10, 2)
    mmep::world::BlockState bed;
    bed.id = "minecraft:red_bed";
    bed.properties["part"] = "head";
    bed.properties["facing"] = "east";
    chunk->set_block(2, 10, 2, b_int.intern(bed));

    // Bell at (6, 10, 2)
    mmep::world::BlockState bell;
    bell.id = "minecraft:bell";
    bell.properties["attachment"] = "floor";
    bell.properties["facing"] = "north";
    chunk->set_block(6, 10, 2, b_int.intern(bell));

    // Decorated pot at (10, 10, 2) with heart pottery sherd
    mmep::world::BlockState pot;
    pot.id = "minecraft:decorated_pot";
    pot.properties["facing"] = "north";
    chunk->set_block(10, 10, 2, b_int.intern(pot));
    {
        mmep::nbt::NbtCompound be;
        be.set("id", mmep::nbt::NbtTag(std::string("minecraft:decorated_pot")));
        mmep::nbt::NbtList sherds;
        sherds.element_type = mmep::nbt::TagType::String;
        sherds.items.emplace_back(std::string("minecraft:heart_pottery_sherd"));
        sherds.items.emplace_back(std::string("minecraft:brick"));
        sherds.items.emplace_back(std::string("minecraft:brick"));
        sherds.items.emplace_back(std::string("minecraft:heart_pottery_sherd"));
        be.set("sherds", mmep::nbt::NbtTag(std::move(sherds)));
        auto raw = mmep::nbt::serialize_nbt(mmep::nbt::NamedTag{"", mmep::nbt::NbtTag(std::move(be))});
        REQUIRE(raw.ok());
        chunk->block_entities.push_back({{10, 10, 2}, "minecraft:decorated_pot", std::move(raw.value())});
    }

    // Water directly under ice at (13, 10, 2) / (13, 11, 2)
    mmep::world::BlockState water;
    water.id = "minecraft:water";
    water.properties["level"] = "0";
    mmep::world::BlockState ice;
    ice.id = "minecraft:ice";
    chunk->set_block(13, 10, 2, b_int.intern(water));
    chunk->set_block(13, 11, 2, b_int.intern(ice));

    mmep::mesher::ChunkGridSnapshot snap{};
    snap.block_interner = &b_int;
    snap.biome_interner = &bm_int;
    snap.chunks[{0, 0}] = chunk;

    auto m_res = mmep::mesher::mesh_snapshot_box(snap, models, textures, biomes, {0, 10, 0}, {15, 12, 4});
    REQUIRE(m_res.ok());
    const auto& m = m_res.value();

    bool saw_bell_body = false;
    bool saw_pot_heart = false;
    bool saw_water_top_under_ice = false;
    for (const auto& b : m.batches) {
        if (b.indices.empty()) continue;
        const auto& tid = m.texture_ids[b.texture_index];
        if (tid == "minecraft:entity/bed/red") {
            for (const auto& v : b.vertices) {
                const float lx = v.pos[0] + static_cast<float>(m.origin.x) - 2.0f;
                const float ly = v.pos[1] + static_cast<float>(m.origin.y) - 10.0f;
                const float lz = v.pos[2] + static_cast<float>(m.origin.z) - 2.0f;
                CHECK(lx >= -0.01f);
                CHECK(lx <= 1.01f);
                CHECK(ly >= -0.01f);
                CHECK(ly <= 9.0f / 16.0f + 0.01f);
                CHECK(lz >= -0.01f);
                CHECK(lz <= 1.01f);
            }
        } else if (tid == "minecraft:entity/bell/bell_body") {
            saw_bell_body = true;
        } else if (tid == "minecraft:entity/decorated_pot/heart_pottery_pattern") {
            saw_pot_heart = true;
        } else if (tid == "minecraft:block/water_still") {
            for (const auto& v : b.vertices) {
                if (v.normal[1] > 0.5f) {
                    saw_water_top_under_ice = true;
                }
            }
        }
    }
    CHECK(saw_bell_body);
    CHECK(saw_pot_heart);
    CHECK_FALSE(saw_water_top_under_ice);
}

TEST_CASE("Step Y: OBJ exporter emits binary R=G=B=A _alpha.png mask for cutout", "[step-y][export]") {
    ScopedTempDirY tmp("obj_alpha");
    mmep::assets::AssetVfs vfs;
    mmep::assets::TextureRegistry textures(vfs);
    const auto leaf_png = make_png_y(16, 16, 40, 90, 40, 255, true);
    auto ptr = textures.register_procedural_texture(
        "mmep:test_leaf", 16, 16,
        [&]() {
            int w = 0, h = 0, c = 0;
            unsigned char* raw = stbi_load_from_memory(leaf_png.data(), static_cast<int>(leaf_png.size()), &w, &h, &c, 4);
            std::vector<std::uint8_t> rgba(raw, raw + w * h * 4);
            stbi_image_free(raw);
            return rgba;
        }(),
        mmep::assets::AlphaClass::Cutout);
    REQUIRE(ptr != nullptr);

    mmep::mesher::MeshResult mesh;
    mesh.texture_ids.push_back("mmep:test_leaf");
    mmep::mesher::MeshBatch batch;
    batch.texture_index = 0;
    batch.bucket = mmep::assets::AlphaClass::Cutout;
    batch.vertices = {
        {{0, 0, 0}, {0, 1, 0}, {0, 0}, {255, 255, 255, 255}},
        {{0, 0, 1}, {0, 1, 0}, {0, 1}, {255, 255, 255, 255}},
        {{1, 0, 1}, {0, 1, 0}, {1, 1}, {255, 255, 255, 255}},
        {{1, 0, 0}, {0, 1, 0}, {1, 0}, {255, 255, 255, 255}},
    };
    batch.indices = {0, 1, 2, 0, 2, 3};
    mesh.batches.push_back(std::move(batch));

    const auto obj_path = tmp.dir / "leaf.obj";
    REQUIRE(mmep::exporter::export_mesh_to_obj(mesh, textures, obj_path).ok());

    const auto alpha_path = tmp.dir / "textures" / "mmep_test_leaf_cutout_alpha.png";
    REQUIRE(std::filesystem::exists(alpha_path));
    std::ifstream in(alpha_path, std::ios::binary);
    REQUIRE(in.good());
    std::vector<std::uint8_t> abytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto dec = mmep::assets::decode_png_texture("test:alpha", abytes);
    REQUIRE(dec.ok());
    const auto& px = dec.value().rgba_first_frame;
    const int w = dec.value().frame_width;
    REQUIRE(px.size() >= static_cast<std::size_t>(w) * 2ULL * 4ULL);
    // Cutout hole pixel (0,0) must have R=G=B=A=0; opaque pixel (1,1) must have R=G=B=A=255
    CHECK(px[0] == 0);
    CHECK(px[1] == 0);
    CHECK(px[2] == 0);
    CHECK(px[3] == 0);
    const std::size_t idx11 = (1ULL * static_cast<std::size_t>(w) + 1ULL) * 4ULL;
    CHECK(px[idx11 + 0] == 255);
    CHECK(px[idx11 + 1] == 255);
    CHECK(px[idx11 + 2] == 255);
    CHECK(px[idx11 + 3] == 255);
}
