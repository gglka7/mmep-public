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
