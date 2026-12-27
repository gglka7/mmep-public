// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/mesher/mesh_data.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/render/camera.hpp"
#include "mmep/render/texture_atlas.hpp"
#include "mmep/render/voxel_raycast.hpp"
#include "mmep/render/world_map_2d.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_session.hpp"

#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <set>
#include <stb_image_write.h>

#include <cmath>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

using Catch::Approx;

TEST_CASE("Camera Reverse-Z perspective and Indev isometric projection", "[render][camera]") {
    mmep::render::Camera cam;
    cam.focus_box({-16, 60, -16}, {16, 96, 16});

    SECTION("Perspective Reverse-Z maps near plane to 1.0 and far points closer to 0.0") {
        cam.set_mode(mmep::render::CameraMode::Perspective);
        const glm::mat4 vp = cam.view_projection_relative(16.0f / 9.0f);
        const glm::vec3 fwd = glm::vec3(cam.forward());

        const glm::vec4 clip_near = vp * glm::vec4(fwd * cam.near_plane(), 1.0f);
        const glm::vec4 clip_mid  = vp * glm::vec4(fwd * 10.0f, 1.0f);
        const glm::vec4 clip_far  = vp * glm::vec4(fwd * 1000.0f, 1.0f);

        const float ndc_near = clip_near.z / clip_near.w;
        const float ndc_mid  = clip_mid.z / clip_mid.w;
        const float ndc_far  = clip_far.z / clip_far.w;

        REQUIRE(ndc_near == Approx(1.0f).margin(1e-4f));
        REQUIRE(ndc_mid > ndc_far);
        REQUIRE(ndc_far > 0.0f);
        REQUIRE(ndc_far < 0.01f);
    }

    SECTION("Indev Isometric Ortho keeps Reverse-Z ordering and 90-degree quarter turns") {
        cam.set_mode(mmep::render::CameraMode::IsometricOrtho);
        REQUIRE(cam.mode() == mmep::render::CameraMode::IsometricOrtho);
        REQUIRE(cam.pitch_deg() == Approx(mmep::render::Camera::kTrueIsometricPitchDeg).margin(1e-4));

        const glm::mat4 vp = cam.view_projection_relative(16.0f / 9.0f);
        const glm::vec3 fwd = glm::vec3(cam.forward());

        const glm::vec4 clip_front  = vp * glm::vec4(-fwd * 50.0f, 1.0f);
        const glm::vec4 clip_center = vp * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        const glm::vec4 clip_back   = vp * glm::vec4(fwd * 50.0f, 1.0f);

        REQUIRE(clip_center.z == Approx(0.5f).margin(1e-4f));
        REQUIRE(clip_front.z > clip_center.z);
        REQUIRE(clip_center.z > clip_back.z);

        const double yaw0 = cam.yaw_deg();
        cam.rotate_iso_90(1);
        const double diff = std::fmod(cam.yaw_deg() - yaw0 + 540.0, 360.0) - 180.0;
        REQUIRE(diff == Approx(90.0).margin(1e-4));

        // Проверяем точное авто-вписывание всех 8 углов произвольного AABB в кадр 16:9 и 1:1
        const mmep::world::BlockPos box_lo{-20, -64, -8};
        const mmep::world::BlockPos box_hi{35, 12, 22};
        for (const float test_aspect : {16.0f / 9.0f, 1.0f, 4.0f / 3.0f}) {
            cam.fit_box_ortho(box_lo, box_hi, test_aspect, 1.08);
            const glm::mat4 fit_vp = cam.view_projection_relative(test_aspect);
            const glm::dvec3 ref = cam.reference_origin();
            float max_abs_ndc_x = 0.0f;
            float max_abs_ndc_y = 0.0f;
            for (int ix = 0; ix < 2; ++ix) {
                for (int iy = 0; iy < 2; ++iy) {
                    for (int iz = 0; iz < 2; ++iz) {
                        const glm::dvec3 corner(
                            static_cast<double>(ix == 0 ? box_lo.x : box_hi.x + 1),
                            static_cast<double>(iy == 0 ? box_lo.y : box_hi.y + 1),
                            static_cast<double>(iz == 0 ? box_lo.z : box_hi.z + 1));
                        const glm::vec4 clip = fit_vp * glm::vec4(glm::vec3(corner - ref), 1.0f);
                        max_abs_ndc_x = std::max(max_abs_ndc_x, std::fabs(clip.x));
                        max_abs_ndc_y = std::max(max_abs_ndc_y, std::fabs(clip.y));
                    }
                }
            }
            REQUIRE(max_abs_ndc_x <= 0.94f);
            REQUIRE(max_abs_ndc_y <= 0.94f);
            REQUIRE(std::max(max_abs_ndc_x, max_abs_ndc_y) == Approx(1.0f / 1.08f).margin(1e-3f));
        }
    }

    SECTION("TopDownOrtho has orthonormal basis, zero gimbal lock, 90-degree turns, and Reverse-Z") {
        cam.set_mode(mmep::render::CameraMode::TopDownOrtho);
        REQUIRE(cam.mode() == mmep::render::CameraMode::TopDownOrtho);
        REQUIRE(cam.is_ortho());

        // Default a = 0: forward=(0,-1,0), right=(1,0,0) East, up=(0,0,-1) North
        REQUIRE(cam.forward().x == Approx(0.0).margin(1e-6));
        REQUIRE(cam.forward().y == Approx(-1.0).margin(1e-6));
        REQUIRE(cam.forward().z == Approx(0.0).margin(1e-6));
        REQUIRE(cam.right().x == Approx(1.0).margin(1e-6));
        REQUIRE(cam.right().y == Approx(0.0).margin(1e-6));
        REQUIRE(cam.right().z == Approx(0.0).margin(1e-6));
        REQUIRE(cam.up().x == Approx(0.0).margin(1e-6));
        REQUIRE(cam.up().y == Approx(0.0).margin(1e-6));
        REQUIRE(cam.up().z == Approx(-1.0).margin(1e-6));

        auto check_orthonormal_and_finite = [&]() {
            const glm::dvec3 f = cam.forward();
            const glm::dvec3 r = cam.right();
            const glm::dvec3 u = cam.up();
            REQUIRE(glm::length(f) == Approx(1.0).margin(1e-6));
            REQUIRE(glm::length(r) == Approx(1.0).margin(1e-6));
            REQUIRE(glm::length(u) == Approx(1.0).margin(1e-6));
            REQUIRE(glm::dot(f, r) == Approx(0.0).margin(1e-6));
            REQUIRE(glm::dot(f, u) == Approx(0.0).margin(1e-6));
            REQUIRE(glm::dot(r, u) == Approx(0.0).margin(1e-6));

            // Right-handed basis: cross(r, f) == u
            const glm::dvec3 rf = glm::cross(r, f);
            REQUIRE(rf.x == Approx(u.x).margin(1e-6));
            REQUIRE(rf.y == Approx(u.y).margin(1e-6));
            REQUIRE(rf.z == Approx(u.z).margin(1e-6));

            const glm::mat4 vp = cam.view_projection_relative(16.0f / 9.0f);
            for (int col = 0; col < 4; ++col) {
                for (int row = 0; row < 4; ++row) {
                    REQUIRE(std::isfinite(vp[col][row]));
                }
            }

            // Reverse-Z depth ordering: higher Y (closer to top-down camera) > center > lower Y
            const glm::vec4 clip_high   = vp * glm::vec4(0.0f, 50.0f, 0.0f, 1.0f);
            const glm::vec4 clip_center = vp * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            const glm::vec4 clip_low    = vp * glm::vec4(0.0f, -50.0f, 0.0f, 1.0f);
            REQUIRE(clip_center.z == Approx(0.5f).margin(1e-4f));
            REQUIRE(clip_high.z > clip_center.z);
            REQUIRE(clip_center.z > clip_low.z);
        };

        check_orthonormal_and_finite();

        // At default a=0: East (+X) maps to +NDC X, North (-Z) maps to +NDC Y
        const glm::mat4 vp0 = cam.view_projection_relative(16.0f / 9.0f);
        const glm::vec4 clip_east  = vp0 * glm::vec4(10.0f, 0.0f, 0.0f, 1.0f);
        const glm::vec4 clip_north = vp0 * glm::vec4(0.0f, 0.0f, -10.0f, 1.0f);
        REQUIRE(clip_east.x > 0.0f);
        REQUIRE(clip_north.y > 0.0f);

        // Q/E 90-degree turns keep orthonormal basis and finite VP
        cam.rotate_iso_90(1);
        REQUIRE(cam.top_down_yaw_deg() == Approx(90.0).margin(1e-4));
        check_orthonormal_and_finite();

        cam.rotate_iso_90(-1);
        REQUIRE(cam.top_down_yaw_deg() == Approx(0.0).margin(1e-4));
        check_orthonormal_and_finite();

        cam.look_delta(33.5, -20.0);
        check_orthonormal_and_finite();
    }
}

TEST_CASE("TextureAtlas packs MeshResult into 3 GPU buckets with fallback checkerboard", "[render][atlas]") {
    mmep::assets::AssetVfs empty_vfs;
    mmep::assets::TextureRegistry textures(empty_vfs);

    mmep::mesher::MeshResult mesh{};
    mesh.origin = {10, 64, -20};
    mesh.texture_ids = {"minecraft:block/stone", "minecraft:block/water_still"};

    mmep::mesher::MeshBatch opaque_batch{};
    opaque_batch.texture_index = 0;
    opaque_batch.bucket = mmep::assets::AlphaClass::Opaque;
    opaque_batch.vertices = {
        {{0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}, {255, 255, 255, 255}},
        {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}, {255, 255, 255, 255}},
        {{1.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}, {255, 255, 255, 255}},
    };
    opaque_batch.indices = {0, 1, 2};

    mmep::mesher::MeshBatch water_batch{};
    water_batch.texture_index = 1;
    water_batch.bucket = mmep::assets::AlphaClass::Translucent;
    water_batch.vertices = opaque_batch.vertices;
    water_batch.indices = {0, 1, 2};

    mesh.batches.push_back(std::move(opaque_batch));
    mesh.batches.push_back(std::move(water_batch));

    auto packed_res = mmep::render::pack_mesh_for_gpu(mesh, textures, 1);
    REQUIRE(packed_res.ok());

    const auto& packed = packed_res.value();
    REQUIRE(packed.origin == mesh.origin);
    REQUIRE(packed.atlas.width >= 64);
    REQUIRE(packed.atlas.height >= 16);
    REQUIRE(packed.atlas.rects.size() == 2);
    REQUIRE(packed.opaque.indices.size() == 3);
    REQUIRE(packed.cutout.indices.empty());
    REQUIRE(packed.translucent.indices.size() == 3);
    REQUIRE(packed.total_triangles == 2);

    // Проверяем, что перемапленные UV строго внутри атласа [0..1]
    for (const auto& v : packed.opaque.vertices) {
        REQUIRE(v.uv[0] >= 0.0f);
        REQUIRE(v.uv[0] <= 1.0f);
        REQUIRE(v.uv[1] >= 0.0f);
        REQUIRE(v.uv[1] <= 1.0f);
    }

    // Проверяем почанковую упаковку и инкрементальный перемаппинг UV
    std::vector<std::pair<mmep::world::ChunkPos, mmep::mesher::MeshResult>> chunk_list;
    chunk_list.emplace_back(mmep::world::ChunkPos{0, 0}, mesh);
    auto chunked_res = mmep::render::pack_chunk_meshes_for_gpu({0, 60, 0}, {15, 70, 15}, chunk_list, textures, 1);
    REQUIRE(chunked_res.ok());
    REQUIRE(chunked_res.value().chunks.size() == 1);
    REQUIRE(chunked_res.value().total_triangles == 2);
    REQUIRE(chunked_res.value().atlas.uv_by_id.contains("minecraft:block/stone"));

    // Перемаппинг чанка с уже известными текстурами успешен
    auto remapped_ok = mmep::render::remap_chunk_mesh_with_atlas(
        {0, 0}, mesh, chunked_res.value().atlas.uv_by_id);
    REQUIRE(remapped_ok.has_value());
    REQUIRE(remapped_ok->total_triangles == 2);

    // Новая текстура, которой нет в атласе -> std::nullopt (сигнал к пересборке атласа)
    mmep::mesher::MeshResult new_tex_mesh = mesh;
    new_tex_mesh.texture_ids.push_back("minecraft:block/diamond_block");
    REQUIRE_FALSE(mmep::render::remap_chunk_mesh_with_atlas(
                      {0, 0}, new_tex_mesh, chunked_res.value().atlas.uv_by_id)
                      .has_value());
}

namespace {

std::vector<std::uint8_t> str_to_bytes(std::string_view sv) {
    return std::vector<std::uint8_t>(sv.begin(), sv.end());
}

std::vector<std::uint8_t> make_solid_png_2x2(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    const std::vector<std::uint8_t> px = {
        r, g, b, a,  r, g, b, a,
        r, g, b, a,  r, g, b, a,
    };
    std::vector<std::uint8_t> out;
    auto cb = [](void* ctx, void* data, int size) {
        auto* vec = static_cast<std::vector<std::uint8_t>*>(ctx);
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        vec->insert(vec->end(), bytes, bytes + size);
    };
    const int ok = stbi_write_png_to_func(cb, &out, 2, 2, 4, px.data(), 8);
    REQUIRE(ok != 0);
    return out;
}

} // namespace

TEST_CASE("WorldMap2D scans chunks with VFS textures, biome tint, water depth, and hillshade", "[render][map2d]") {
    using namespace mmep::assets;
    using namespace mmep::world;
    using namespace mmep::render;

    const auto tmp_dir = std::filesystem::temp_directory_path() / "mmep_render_map2d_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir / "region", ec);

    struct CleanupGuard {
        std::filesystem::path dir;
        ~CleanupGuard() {
            std::error_code cleanup_ec;
            std::filesystem::remove_all(dir, cleanup_ec);
        }
    } guard{tmp_dir};

    auto pack_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/textures/block/stone.png", make_solid_png_2x2(160, 160, 160, 255)},
        {"assets/minecraft/textures/block/grass_top.png", make_solid_png_2x2(200, 200, 200, 255)},
        {"assets/minecraft/textures/block/water_still.png", make_solid_png_2x2(200, 200, 200, 180)},
        {"assets/minecraft/textures/colormap/grass.png", make_solid_png_2x2(80, 200, 60, 255)},
        {"assets/minecraft/models/block/stone.json", str_to_bytes(R"({
            "elements": [{
                "from": [0, 0, 0], "to": [16, 16, 16],
                "faces": { "up": { "texture": "#top" } }
            }],
            "textures": { "top": "minecraft:block/stone" }
        })")},
        {"assets/minecraft/models/block/grass_block.json", str_to_bytes(R"({
            "elements": [{
                "from": [0, 0, 0], "to": [16, 16, 16],
                "faces": { "up": { "texture": "#top", "tintindex": 0 } }
            }],
            "textures": { "top": "minecraft:block/grass_top" }
        })")},
        {"assets/minecraft/blockstates/stone.json", str_to_bytes(R"({"variants":{"":{"model":"minecraft:block/stone"}}})")},
        {"assets/minecraft/blockstates/grass_block.json", str_to_bytes(R"({"variants":{"":{"model":"minecraft:block/grass_block"}}})")},
    });
    REQUIRE(pack_zip.ok());

    AssetVfs vfs;
    SourceDescriptor desc{};
    desc.id = "test:vanilla";
    desc.layer = SourceLayer::VanillaBase;
    desc.enabled = true;
    REQUIRE(vfs.add_memory_zip_source(desc, pack_zip.value()).ok());

    BlockStateInterner b_int;
    BiomeInterner bm_int;
    const RuntimeStateId stone_id = b_int.intern_simple("minecraft:stone");
    const RuntimeStateId grass_id = b_int.intern_simple("minecraft:grass_block");
    const RuntimeStateId water_id = b_int.intern_simple("minecraft:water");
    const BiomeId plains_id = bm_int.intern("minecraft:plains");

    ChunkData chunk{};
    chunk.pos = {0, 0};
    chunk.data_version = 3953;
    chunk.y_pos = -4;

    // Секция выше поверхности целиком из воздуха (проверяем быстрый пропуск is_uniform_blocks)
    auto air_sec = std::make_shared<ChunkSection>();
    air_sec->fill_blocks(kAirStateId);
    chunk.sections[5] = air_sec;

    // Секция Y=0..15: плоское поле травы на Y=4, каменная ступенька на Y=8 и пруд с водой
    for (int lz = 0; lz < 16; ++lz) {
        for (int lx = 0; lx < 16; ++lx) {
            chunk.set_block(lx, 4, lz, grass_id);
            chunk.set_biome(lx, 4, lz, plains_id);
        }
    }
    // Высокий камень в (8, 8, 8) для проверки hillshade
    for (int y = 5; y <= 8; ++y) {
        chunk.set_block(8, y, 8, stone_id);
    }
    // Неглубокая вода (1 блок) в (2, 5, 2) и глубокая вода (6 блоков) в (4, 5..10, 4)
    chunk.set_block(2, 4, 2, stone_id);
    chunk.set_block(2, 5, 2, water_id);
    chunk.set_block(4, 3, 4, stone_id);
    chunk.set_block(4, 4, 4, water_id);
    for (int y = 5; y <= 10; ++y) {
        chunk.set_block(4, y, 4, water_id);
    }

    auto nbt_res = encode_chunk_nbt(chunk, b_int, bm_int);
    REQUIRE(nbt_res.ok());
    auto wire_res = mmep::nbt::serialize_nbt(nbt_res.value());
    REQUIRE(wire_res.ok());

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> updates;
    updates[{0, 0}] = RawChunkPayload{kChunkCompZlib, 1000, std::move(wire_res.value())};
    REQUIRE(write_region_chunks_atomic(tmp_dir / "region" / "r.0.0.mca", RegionPos{0, 0}, updates).ok());

    ModelResolver models(vfs);
    TextureRegistry textures(vfs);
    BiomeColorRegistry biomes(vfs);

    const std::vector<ChunkPos> existing = {{0, 0}};
    auto map_res = build_world_map_2d_from_regions(
        tmp_dir / "region", existing, models, textures, biomes);
    REQUIRE(map_res.ok());

    const Map2DImage& img = map_res.value();
    REQUIRE(img.width == 16);
    REQUIRE(img.height == 16);
    REQUIRE(img.chunks_rendered == 1);
    REQUIRE(img.rgba.size() == 16ULL * 16ULL * 4ULL);

    auto px_at = [&](int x, int z) -> std::array<std::uint8_t, 4> {
        const std::size_t off = (static_cast<std::size_t>(z) * 16ULL + static_cast<std::size_t>(x)) * 4ULL;
        return {img.rgba[off], img.rgba[off + 1], img.rgba[off + 2], img.rgba[off + 3]};
    };

    // Трава должна получить зеленый оттенок биома (G > R и G > B)
    const auto grass_px = px_at(1, 1);
    REQUIRE(grass_px[3] == 255);
    REQUIRE(grass_px[1] > grass_px[0]);
    REQUIRE(grass_px[1] > grass_px[2]);
    REQUIRE(img.surface_y_at(1, 1) == 4);

    // Каменный пик (8,8) выше соседей -> светлее базового 160 за счет hillshade
    const auto stone_peak = px_at(8, 8);
    REQUIRE(stone_peak[0] > 165);
    REQUIRE(img.surface_y_at(8, 8) == 8);

    // К югу от пика (8,9) рельеф падает -> темнее ровной травы в (1,1)
    const auto south_shadow = px_at(8, 9);
    REQUIRE(south_shadow[1] < grass_px[1]);

    // Глубокая вода (4,4) имеет синий преобладающий канал и темнее мелкой (2,2)
    const auto shallow_w = px_at(2, 2);
    const auto deep_w = px_at(4, 4);
    REQUIRE(deep_w[2] > deep_w[0]);
    REQUIRE(deep_w[2] > deep_w[1]);
    REQUIRE(img.surface_y_at(4, 4) == 10);
    REQUIRE((deep_w[0] + deep_w[1] + deep_w[2]) < (shallow_w[0] + shallow_w[1] + shallow_w[2]));
}

TEST_CASE("Amanatides & Woo 3D DDA raycast hits all 6 faces, negative coords, and ortho rays", "[render][raycast]") {
    using namespace mmep::render;
    using namespace mmep::world;

    const BlockPos target{-5, -40, -12};
    auto single_block = [&](BlockPos p) -> std::optional<RuntimeStateId> {
        if (p == target) {
            return RuntimeStateId{7};
        }
        return std::nullopt;
    };

    const BlockPos box_min{-20, -64, -20};
    const BlockPos box_max{20, 16, 20};
    const glm::dvec3 center(-4.5, -39.5, -11.5);

    struct FaceCase {
        glm::dvec3 offset;
        glm::ivec3 expected_normal;
    };
    const std::array<FaceCase, 6> cases{{
        {{ 10.0,  0.0,  0.0}, { 1,  0,  0}},
        {{-10.0,  0.0,  0.0}, {-1,  0,  0}},
        {{  0.0, 10.0,  0.0}, { 0,  1,  0}},
        {{  0.0,-10.0,  0.0}, { 0, -1,  0}},
        {{  0.0,  0.0, 10.0}, { 0,  0,  1}},
        {{  0.0,  0.0,-10.0}, { 0,  0, -1}},
    }};

    for (const auto& fc : cases) {
        const Ray64 ray{center + fc.offset, glm::normalize(-fc.offset)};
        const auto hit = raycast_voxels_dda(ray, box_min, box_max, single_block);
        REQUIRE(hit.has_value());
        REQUIRE(hit->block == target);
        REQUIRE(hit->face_normal == fc.expected_normal);
        REQUIRE(hit->adjacent == BlockPos{
            target.x + fc.expected_normal.x,
            target.y + fc.expected_normal.y,
            target.z + fc.expected_normal.z});
        REQUIRE(hit->state_id == 7U);
        REQUIRE(hit->distance == Approx(9.5).margin(1e-3));
    }

    // Луч мимо цели
    const Ray64 miss_ray{center + glm::dvec3(0.0, 10.0, 3.0), glm::dvec3(0.0, -1.0, 0.0)};
    REQUIRE_FALSE(raycast_voxels_dda(miss_ray, box_min, box_max, single_block).has_value());

    // Ортографический луч (TopDownOrtho стартует за 2048 блоков выше цели)
    Camera cam;
    cam.focus_box(target, target);
    cam.set_mode(CameraMode::TopDownOrtho);
    const Ray64 ortho_ray = cam.screen_ray(0.0f, 0.0f, 16.0f / 9.0f);
    const auto ortho_hit = raycast_voxels_dda(ortho_ray, box_min, box_max, single_block);
    REQUIRE(ortho_hit.has_value());
    REQUIRE(ortho_hit->block == target);
    REQUIRE(ortho_hit->face_normal == glm::ivec3(0, 1, 0));
    REQUIRE(ortho_hit->adjacent == BlockPos{target.x, target.y + 1, target.z});
}

TEST_CASE("DynamicTextureAtlas keeps UVs immutable and reports minimal dirty rows for streaming", "[render][atlas]") {
    using namespace mmep::assets;
    using namespace mmep::mesher;
    using namespace mmep::render;

    AssetVfs vfs;
    TextureRegistry textures(vfs);
    DynamicTextureAtlas atlas(256, 256, 1);

    // После инициализации fallback-тайлы занимают 2 изолированные полки (shelf 0: missing+barrier, shelf 1: solid_fallback)
    // с выравниванием до кратности 16/32 (для 0% bleed через мипмапы).
    const auto init_dirty = atlas.take_dirty_rows();
    REQUIRE(init_dirty.valid());
    REQUIRE(init_dirty.y_start == 0);
    REQUIRE(init_dirty.y_height >= 32);
    REQUIRE((init_dirty.y_height % 16) == 0);
    REQUIRE_FALSE(atlas.take_dirty_rows().valid());

    // Создадим два мини-меша с разными отсутствующими текстурами (fallback) и проверим стабильность UV
    MeshResult m1;
    m1.origin = {0, 0, 0};
    m1.texture_ids = {"minecraft:block/stone"};
    MeshBatch b1;
    b1.texture_index = 0;
    b1.bucket = AlphaClass::Opaque;
    b1.vertices = {
        {{0, 0, 0}, {0, 1, 0}, {0, 0}, {255, 255, 255, 255}},
        {{1, 0, 0}, {0, 1, 0}, {1, 0}, {255, 255, 255, 255}},
        {{1, 0, 1}, {0, 1, 0}, {1, 1}, {255, 255, 255, 255}},
    };
    b1.indices = {0, 1, 2};
    m1.batches.push_back(std::move(b1));

    const auto c1 = atlas.pack_chunk_mesh({0, 0}, m1, textures);
    REQUIRE(c1.total_triangles == 1);
    REQUIRE(c1.estimated_gpu_bytes() == 3ULL * 36ULL + 3ULL * 4ULL);
    const auto uv_stone_before = atlas.uv_by_id().at("minecraft:block/stone");

    // Добавляем второй чанк с новой текстурой — UV первого чанка не должны измениться!
    MeshResult m2 = m1;
    m2.texture_ids = {"minecraft:block/dirt"};
    const auto c2 = atlas.pack_chunk_mesh({1, 0}, m2, textures);
    REQUIRE(c2.total_triangles == 1);
    const auto uv_stone_after = atlas.uv_by_id().at("minecraft:block/stone");
    REQUIRE(uv_stone_after.u0 == Approx(uv_stone_before.u0));
    REQUIRE(uv_stone_after.v0 == Approx(uv_stone_before.v0));
    REQUIRE(uv_stone_after.du == Approx(uv_stone_before.du));
    REQUIRE(uv_stone_after.dv == Approx(uv_stone_before.dv));
    REQUIRE(atlas.texture_count() == 2);
}

TEST_CASE("PackedChunkMesh computes exact world-space geometry bounds for tight ortho framing", "[render][atlas][camera]") {
    using namespace mmep::assets;
    using namespace mmep::mesher;
    using namespace mmep::render;

    AssetVfs vfs;
    TextureRegistry textures(vfs);
    DynamicTextureAtlas atlas(256, 256, 1);

    // Чанк с геометрией в блоках X=[100..115], Y=[64..79], Z=[-32..-17]
    MeshResult m{};
    m.origin = {96, 60, -32};
    m.texture_ids = {"mmep:solid_fallback"};
    MeshBatch batch{};
    batch.texture_index = 0;
    batch.bucket = AlphaClass::Opaque;
    batch.vertices = {
        {{4.0f, 4.0f, 0.0f},   {0, 1, 0}, {0, 0}, {255, 255, 255, 255}},
        {{20.0f, 4.0f, 0.0f},  {0, 1, 0}, {1, 0}, {255, 255, 255, 255}},
        {{20.0f, 20.0f, 16.0f},{0, 1, 0}, {1, 1}, {255, 255, 255, 255}},
    };
    batch.indices = {0, 1, 2};
    m.batches.push_back(std::move(batch));

    const auto packed = atlas.pack_chunk_mesh({6, -2}, m, textures);
    REQUIRE(packed.has_bounds);
    REQUIRE(packed.bounds_min == mmep::world::BlockPos{100, 64, -32});
    REQUIRE(packed.bounds_max == mmep::world::BlockPos{115, 79, -17});

    // Пустой чанк не должен загрязнять границы сцены
    MeshResult empty_mesh{};
    empty_mesh.origin = {-4096, -64, -4096};
    const auto packed_empty = atlas.pack_chunk_mesh({-256, -256}, empty_mesh, textures);
    REQUIRE_FALSE(packed_empty.has_bounds);
    REQUIRE(packed_empty.total_triangles == 0);

    // Авто-кадрирование по реальным границам должно плотно заполнять кадр (~1/1.04 = 96.15%)
    Camera cam;
    cam.set_mode(CameraMode::IsometricOrtho);
    cam.fit_box_ortho(packed.bounds_min, packed.bounds_max, 16.0f / 9.0f, 1.04);
    const glm::mat4 vp = cam.view_projection_relative(16.0f / 9.0f);
    const glm::dvec3 ref = cam.reference_origin();
    float max_ndc = 0.0f;
    for (int ix = 0; ix < 2; ++ix) {
        for (int iy = 0; iy < 2; ++iy) {
            for (int iz = 0; iz < 2; ++iz) {
                const glm::dvec3 corner(
                    static_cast<double>(ix == 0 ? packed.bounds_min.x : packed.bounds_max.x + 1),
                    static_cast<double>(iy == 0 ? packed.bounds_min.y : packed.bounds_max.y + 1),
                    static_cast<double>(iz == 0 ? packed.bounds_min.z : packed.bounds_max.z + 1));
                const glm::vec4 clip = vp * glm::vec4(glm::vec3(corner - ref), 1.0f);
                max_ndc = std::max(max_ndc, std::max(std::fabs(clip.x), std::fabs(clip.y)));
            }
        }
    }
    REQUIRE(max_ndc == Approx(1.0f / 1.04f).margin(1e-3f));
}

TEST_CASE("raycast_world_box with cached_chunks_only skips disk I/O and respects allowed_chunks", "[render][raycast]") {
    using namespace mmep::world;
    using namespace mmep::render;

    const auto tmp_dir = std::filesystem::temp_directory_path() / "mmep_test_raycast_cached";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir / "region", ec);

    {
        BlockStateInterner b_int;
        BiomeInterner bm_int;
        const auto stone = b_int.intern_simple("minecraft:stone");
        auto make_c = [&](int cx, int cz) {
            ChunkData c;
            c.pos = ChunkPos{cx, cz};
            c.data_version = 4189;
            c.set_block(4, 64, 4, stone);
            auto nbt_res = encode_chunk_nbt(c, b_int, bm_int);
            REQUIRE(nbt_res.ok());
            auto wire = mmep::nbt::serialize_nbt(nbt_res.value());
            REQUIRE(wire.ok());
            return RawChunkPayload{kChunkCompZlib, 1000, std::move(wire.value())};
        };
        std::map<RegionChunkKey, std::optional<RawChunkPayload>> seed;
        seed[{0, 0}] = make_c(0, 0);
        seed[{1, 0}] = make_c(1, 0);
        REQUIRE(write_region_chunks_atomic(tmp_dir / "region" / "r.0.0.mca", RegionPos{0, 0}, seed).ok());
    }

    WorldSessionOptions opts;
    opts.read_only = true;
    auto ws_res = WorldSession::open(tmp_dir, "minecraft:overworld", opts);
    REQUIRE(ws_res.ok());
    auto& ws = *ws_res.value();
    REQUIRE(ws.loaded_chunk_count() == 0);

    // Ray aiming straight down at (4.5, 64.5, 4.5) in chunk (0,0)
    Ray64 ray;
    ray.origin = {4.5, 80.0, 4.5};
    ray.direction = {0.0, -1.0, 0.0};

    RaycastOptions ropt;
    ropt.cached_chunks_only = true;

    // Chunk (0,0) is NOT cached yet -> must miss AND perform zero disk loads!
    auto miss = raycast_world_box(ws, ray, BlockPos{0, 60, 0}, BlockPos{31, 80, 15}, ropt);
    REQUIRE_FALSE(miss.has_value());
    REQUIRE(ws.loaded_chunk_count() == 0);

    // Load chunk (0,0) into cache -> now cached_chunks_only hits (4, 64, 4)
    REQUIRE(ws.get_chunk_shared(ChunkPos{0, 0}).ok());
    REQUIRE(ws.loaded_chunk_count() == 1);
    auto hit = raycast_world_box(ws, ray, BlockPos{0, 60, 0}, BlockPos{31, 80, 15}, ropt);
    REQUIRE(hit.has_value());
    REQUIRE(hit->block == BlockPos{4, 64, 4});

    // Restrict allowed_chunks to {(1,0)} -> chunk (0,0) is skipped cleanly!
    std::set<ChunkPos> only_c1 = {ChunkPos{1, 0}};
    ropt.allowed_chunks = &only_c1;
    auto filtered = raycast_world_box(ws, ray, BlockPos{0, 60, 0}, BlockPos{31, 80, 15}, ropt);
    REQUIRE_FALSE(filtered.has_value());

    std::filesystem::remove_all(tmp_dir, ec);
}
