// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/io/zip_archive.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::vector<std::uint8_t> to_bytes(std::string_view sv) {
    return std::vector<std::uint8_t>(sv.begin(), sv.end());
}

} // namespace

TEST_CASE("ModelResolver handles parent inheritance, #textures, default UVs, tintindex, and full-cube detection", "[assets][model]") {
    using namespace mmep::assets;

    auto zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/models/block/cube.json", to_bytes(R"({
            "elements": [{
                "from": [0, 0, 0],
                "to": [16, 16, 16],
                "faces": {
                    "down":  { "texture": "#down",  "cullface": "down" },
                    "up":    { "texture": "#up",    "cullface": "up", "tintindex": 0 },
                    "north": { "texture": "#north", "cullface": "north" },
                    "south": { "texture": "#south", "cullface": "south" },
                    "west":  { "texture": "#west",  "cullface": "west" },
                    "east":  { "texture": "#east",  "cullface": "east" }
                }
            }]
        })")},
        {"assets/minecraft/models/block/cube_all.json", to_bytes(R"({
            "parent": "minecraft:block/cube",
            "textures": {
                "down": "#all", "up": "#all", "north": "#all",
                "south": "#all", "west": "#all", "east": "#all"
            }
        })")},
        {"assets/minecraft/models/block/tinted_stone.json", to_bytes(R"({
            "parent": "block/cube_all",
            "textures": { "all": "block/stone" }
        })")},
        {"assets/minecraft/models/block/half_slab.json", to_bytes(R"({
            "textures": { "side": "minecraft:block/oak_planks" },
            "elements": [{
                "from": [0, 0, 0],
                "to": [16, 8, 16],
                "faces": {
                    "south": { "texture": "#side" }
                }
            }]
        })")},
        {"assets/minecraft/blockstates/tinted_stone.json", to_bytes(R"({
            "variants": { "": { "model": "minecraft:block/tinted_stone" } }
        })")},
        {"assets/minecraft/blockstates/half_slab.json", to_bytes(R"({
            "variants": { "": { "model": "minecraft:block/half_slab" } }
        })")}
    });
    REQUIRE(zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"vanilla", "Vanilla", SourceLayer::VanillaBase, {}, true, 0},
                                      zip.value()).ok());

    ModelResolver resolver(vfs);

    const auto stone = resolver.resolve("minecraft:tinted_stone", {});
    REQUIRE_FALSE(stone.is_missing_fallback);
    REQUIRE(stone.is_full_opaque_cube);
    REQUIRE(stone.parts.size() == 1);

    const auto& elem = stone.parts[0].model->elements[0];
    const auto& up_face = elem.faces[static_cast<std::size_t>(Direction::Up)];
    const auto& down_face = elem.faces[static_cast<std::size_t>(Direction::Down)];
    REQUIRE(up_face.has_value());
    REQUIRE(up_face->texture == "minecraft:block/stone");
    REQUIRE(up_face->tintindex == 0);
    REQUIRE(down_face.has_value());
    REQUIRE(down_face->tintindex == -1);

    // Partial slab must NOT be flagged as full opaque cube, and default South UV must be [0, 8, 16, 16]
    const auto slab = resolver.resolve("minecraft:half_slab", {});
    REQUIRE_FALSE(slab.is_missing_fallback);
    REQUIRE_FALSE(slab.is_full_opaque_cube);
    const auto& south_face = slab.parts[0].model->elements[0].faces[static_cast<std::size_t>(Direction::South)];
    REQUIRE(south_face.has_value());
    REQUIRE(south_face->uv[0] == 0.0f);
    REQUIRE(south_face->uv[1] == 8.0f);
    REQUIRE(south_face->uv[2] == 16.0f);
    REQUIRE(south_face->uv[3] == 16.0f);
}

TEST_CASE("ModelResolver supports multipart (OR / pipe values) and projection caching for modded blocks", "[assets][model]") {
    using namespace mmep::assets;

    auto zip = mmep::io::create_zip_in_memory({
        {"assets/examplemod/models/block/post.json", to_bytes(R"({
            "elements": [{ "from": [6, 0, 6], "to": [10, 16, 10], "faces": { "up": { "texture": "examplemod:block/pipe" } } }]
        })")},
        {"assets/examplemod/models/block/arm.json", to_bytes(R"({
            "elements": [{ "from": [6, 6, 0], "to": [10, 10, 6], "faces": { "up": { "texture": "examplemod:block/pipe" } } }]
        })")},
        {"assets/examplemod/blockstates/cable.json", to_bytes(R"({
            "multipart": [
                { "apply": { "model": "examplemod:block/post" } },
                { "when": { "north": "true" }, "apply": { "model": "examplemod:block/arm", "y": 0 } },
                { "when": { "OR": [ { "east": "low|tall" }, { "west": "true" } ] },
                  "apply": { "model": "examplemod:block/arm", "y": 90 } }
            ]
        })")}
    });
    REQUIRE(zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"mod", "ExampleMod", SourceLayer::Mod, {}, true, 0},
                                      zip.value()).ok());

    ModelResolver resolver(vfs);
    const auto relevant = resolver.get_relevant_properties("examplemod:cable");
    REQUIRE(relevant == std::vector<std::string>{"east", "north", "west"});

    // Resolving 100 states with varying irrelevant properties ("energy", "waterlogged")
    // must collapse into a SINGLE cached appearance via relevant-property projection!
    for (int energy = 0; energy < 100; ++energy) {
        std::map<std::string, std::string> props = {
            {"north", "true"},
            {"east", "tall"},
            {"west", "false"},
            {"energy", std::to_string(energy)},
            {"waterlogged", (energy % 2 == 0) ? "true" : "false"}
        };
        const auto app = resolver.resolve("examplemod:cable", props, static_cast<std::uint64_t>(energy));
        REQUIRE_FALSE(app.is_missing_fallback);
        REQUIRE(app.parts.size() == 3); // post + north arm + OR(east=tall) arm
    }
    REQUIRE(resolver.cached_appearance_count() == 1);

    // Code-only unknown modded block falls back gracefully
    const auto unknown = resolver.resolve("create:cogwheel", {{"axis", "y"}});
    REQUIRE(unknown.is_missing_fallback);
}

TEST_CASE("ModelResolver loads Forge/NeoForge OBJ custom block models", "[assets][model][obj]") {
    using namespace mmep::assets;

    const std::string obj_src = R"(
        # Simple quad in OBJ format with negative indices
        v 0.0 0.0 0.0
        v 1.0 0.0 0.0
        v 1.0 1.0 0.0
        v 0.0 1.0 0.0
        vt 0.0 0.0
        vt 1.0 0.0
        vt 1.0 1.0
        vt 0.0 1.0
        usemtl copper_plate
        f -4/-4 -3/-3 -2/-2 -1/-1
    )";

    auto zip = mmep::io::create_zip_in_memory({
        {"assets/techmod/models/block/gear.obj", to_bytes(obj_src)},
        {"assets/techmod/models/block/gear.json", to_bytes(R"({
            "loader": "neoforge:obj",
            "model": "techmod:models/block/gear.obj",
            "flip_v": true
        })")},
        {"assets/techmod/blockstates/gear.json", to_bytes(R"({
            "variants": { "": { "model": "techmod:block/gear" } }
        })")}
    });
    REQUIRE(zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"techmod", "TechMod", SourceLayer::Mod, {}, true, 0},
                                      zip.value()).ok());

    ModelResolver resolver(vfs);
    const auto gear = resolver.resolve("techmod:gear", {});
    REQUIRE_FALSE(gear.is_missing_fallback);
    REQUIRE(gear.parts.size() == 1);

    // Quad fan-triangulates into 2 triangles with material "copper_plate"
    const auto& tris = gear.parts[0].model->obj_triangles;
    REQUIRE(tris.size() == 2);
    REQUIRE(tris[0].material == "copper_plate");
    REQUIRE(tris[1].material == "copper_plate");
}

TEST_CASE("ModelResolver supports MC 26.x object textures with force_translucent and 0-match multipart walls", "[assets][model][26x]") {
    using namespace mmep::assets;

    auto zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/models/block/template_glass_pane_post.json", to_bytes(R"({
            "elements": [{
                "from": [7, 0, 7],
                "to": [9, 16, 9],
                "faces": {
                    "north": { "texture": "#pane" },
                    "up":    { "texture": "#edge" }
                }
            }]
        })")},
        {"assets/minecraft/models/block/glass_pane_post.json", to_bytes(R"({
            "parent": "minecraft:block/template_glass_pane_post",
            "textures": {
                "edge": { "force_translucent": true, "sprite": "minecraft:block/glass_pane_top" },
                "pane": { "force_translucent": true, "sprite": "minecraft:block/glass" }
            }
        })")},
        {"assets/minecraft/blockstates/glass_pane.json", to_bytes(R"({
            "multipart": [
                { "apply": { "model": "minecraft:block/glass_pane_post" } }
            ]
        })")},
        {"assets/minecraft/models/block/wall_post.json", to_bytes(R"({
            "elements": [{ "from": [4, 0, 4], "to": [12, 16, 12], "faces": { "up": { "texture": "minecraft:block/stone" } } }]
        })")},
        {"assets/minecraft/blockstates/empty_wall.json", to_bytes(R"({
            "multipart": [
                { "when": { "up": "true" }, "apply": { "model": "minecraft:block/wall_post" } }
            ]
        })")}
    });
    REQUIRE(zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"vanilla26", "Vanilla26", SourceLayer::VanillaBase, {}, true, 0},
                                      zip.value()).ok());

    ModelResolver resolver(vfs);

    // 1. Object texture { "sprite": ..., "force_translucent": true } must resolve cleanly
    const auto pane = resolver.resolve("minecraft:glass_pane", {});
    REQUIRE_FALSE(pane.is_missing_fallback);
    REQUIRE(pane.parts.size() == 1);
    const auto& elem = pane.parts[0].model->elements[0];
    const auto& north = elem.faces[static_cast<std::size_t>(Direction::North)];
    const auto& up = elem.faces[static_cast<std::size_t>(Direction::Up)];
    REQUIRE(north.has_value());
    REQUIRE(north->texture == "minecraft:block/glass");
    REQUIRE(north->force_translucent);
    REQUIRE(up.has_value());
    REQUIRE(up->texture == "minecraft:block/glass_pane_top");
    REQUIRE(up->force_translucent);

    // 2. Valid multipart blockstate whose conditions match 0 parts must be empty, NOT missing fallback
    const auto wall_empty = resolver.resolve("minecraft:empty_wall", {{"up", "false"}});
    REQUIRE_FALSE(wall_empty.is_missing_fallback);
    REQUIRE(wall_empty.parts.empty());
}

TEST_CASE("ModelResolver supports 1.21.11-26.3 z-rotation, Euler rotation, shade_direction_override, and light_emission", "[assets][model][26x]") {
    using namespace mmep::assets;

    auto zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/models/block/modern_lamp.json", to_bytes(R"({
            "elements": [{
                "from": [4, 4, 4],
                "to": [12, 12, 12],
                "shade_direction_override": "up",
                "light_emission": 15,
                "rotation": { "origin": [8, 8, 8], "x": 15.0, "y": 30.0, "z": 45.0 },
                "faces": {
                    "north": { "texture": "minecraft:block/glowstone" }
                }
            }]
        })")},
        {"assets/minecraft/blockstates/modern_lamp.json", to_bytes(R"({
            "variants": {
                "": { "model": "minecraft:block/modern_lamp", "x": 90, "y": 180, "z": 270 }
            }
        })")}
    });
    REQUIRE(zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"v263", "V263", SourceLayer::VanillaBase, {}, true, 0},
                                      zip.value()).ok());

    ModelResolver resolver(vfs);
    const auto lamp = resolver.resolve("minecraft:modern_lamp", {});
    REQUIRE_FALSE(lamp.is_missing_fallback);
    REQUIRE(lamp.parts.size() == 1);
    REQUIRE(lamp.parts[0].rot_x == 90);
    REQUIRE(lamp.parts[0].rot_y == 180);
    REQUIRE(lamp.parts[0].rot_z == 270);

    const auto& elem = lamp.parts[0].model->elements[0];
    REQUIRE(elem.shade_direction_override == Direction::Up);
    REQUIRE_FALSE(elem.shade);
    REQUIRE(elem.light_emission == 15);
    REQUIRE(elem.rotation.has_value());
    REQUIRE(elem.rotation->is_euler);
    REQUIRE(elem.rotation->euler_deg[0] == 15.0f);
    REQUIRE(elem.rotation->euler_deg[1] == 30.0f);
    REQUIRE(elem.rotation->euler_deg[2] == 45.0f);
}
