// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/io/zip_archive.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string_view>
#include <vector>

namespace {

std::vector<std::uint8_t> to_bytes(std::string_view sv) {
    return std::vector<std::uint8_t>(sv.begin(), sv.end());
}

} // namespace

TEST_CASE("AssetVfs path normalization blocks zip-slip and resolves resource locations", "[assets][vfs]") {
    using namespace mmep::assets;

    REQUIRE(normalize_vfs_path("assets/minecraft/models/block/stone.json") ==
            "assets/minecraft/models/block/stone.json");
    REQUIRE(normalize_vfs_path("assets\\modid\\./textures//a.png") ==
            "assets/modid/textures/a.png");

    REQUIRE_FALSE(normalize_vfs_path("../escape.txt").has_value());
    REQUIRE_FALSE(normalize_vfs_path("assets/../../etc/passwd").has_value());
    REQUIRE_FALSE(normalize_vfs_path("/abs/path.json").has_value());
    REQUIRE_FALSE(normalize_vfs_path("C:\\windows\\file.txt").has_value());
    REQUIRE_FALSE(normalize_vfs_path("assets/minecraft/").has_value());

    REQUIRE(resource_location_to_vfs_path("oak_stairs", "assets", "blockstates", ".json") ==
            "assets/minecraft/blockstates/oak_stairs.json");
    REQUIRE(resource_location_to_vfs_path("biomesoplenty:block/redwood_log", "assets", "textures", ".png") ==
            "assets/biomesoplenty/textures/block/redwood_log.png");
}

TEST_CASE("AssetVfs layers Vanilla -> Mods -> ResourcePacks with boolean toggles", "[assets][vfs]") {
    using namespace mmep::assets;

    auto vanilla_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/models/block/stone.json", to_bytes("vanilla_stone")},
        {"assets/minecraft/models/block/dirt.json", to_bytes("vanilla_dirt")}
    });
    auto mod_zip = mmep::io::create_zip_in_memory({
        {"assets/examplemod/models/block/brick.json", to_bytes("mod_brick")},
        {"assets/minecraft/models/block/stone.json", to_bytes("mod_override_stone")}
    });
    auto rp_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/models/block/stone.json", to_bytes("rp_override_stone")},
        {"assets/examplemod/models/block/brick.json", to_bytes("rp_override_brick")}
    });
    REQUIRE(vanilla_zip.ok());
    REQUIRE(mod_zip.ok());
    REQUIRE(rp_zip.ok());

    AssetVfs vfs;
    REQUIRE(vfs.add_memory_zip_source({"vanilla", "Vanilla", SourceLayer::VanillaBase, {}, true, 0},
                                      vanilla_zip.value()).ok());
    REQUIRE(vfs.add_memory_zip_source({"mod_example", "Example Mod", SourceLayer::Mod, {}, true, 0},
                                      mod_zip.value()).ok());
    REQUIRE(vfs.add_memory_zip_source({"rp_custom", "Custom RP", SourceLayer::ResourcePack, {}, true, 0},
                                      rp_zip.value()).ok());

    // Highest layer (ResourcePack) wins for both vanilla and modded assets
    REQUIRE(vfs.read_string("assets/minecraft/models/block/stone.json").value() == "rp_override_stone");
    REQUIRE(vfs.read_string("assets/examplemod/models/block/brick.json").value() == "rp_override_brick");
    REQUIRE(vfs.resolve_owner_source("assets/examplemod/models/block/brick.json") == "rp_custom");

    // Disable ResourcePack via boolean toggle -> falls back to Mod layer
    REQUIRE(vfs.set_source_enabled("rp_custom", false));
    REQUIRE(vfs.read_string("assets/minecraft/models/block/stone.json").value() == "mod_override_stone");
    REQUIRE(vfs.read_string("assets/examplemod/models/block/brick.json").value() == "mod_brick");

    // Disable Mod via boolean toggle -> falls back to Vanilla, modded asset disappears
    REQUIRE(vfs.set_source_enabled("mod_example", false));
    REQUIRE(vfs.read_string("assets/minecraft/models/block/stone.json").value() == "vanilla_stone");
    REQUIRE_FALSE(vfs.exists("assets/examplemod/models/block/brick.json"));

    // Re-enable Mod -> modded asset returns immediately
    REQUIRE(vfs.set_source_enabled("mod_example", true));
    REQUIRE(vfs.exists("assets/examplemod/models/block/brick.json"));
}

TEST_CASE("AssetVfs supports pack.mcmeta overlays and filter.block", "[assets][vfs][mcmeta]") {
    using namespace mmep::assets;

    auto vanilla_zip = mmep::io::create_zip_in_memory({
        {"assets/minecraft/models/block/stone.json", to_bytes("base_stone")},
        {"assets/minecraft/models/block/hidden_block.json", to_bytes("should_be_filtered")}
    });

    const std::string mcmeta = R"({
        "pack": { "pack_format": 34, "description": "Overlay Test" },
        "overlays": {
            "entries": [
                { "directory": "overlay_46", "formats": [42, 55] },
                { "directory": "overlay_26", "min_format": [64, 0], "max_format": [99, 0] }
            ]
        },
        "filter": {
            "block": [
                { "namespace": "minecraft", "path": "models/block/hidden_.*" }
            ]
        }
    })";

    auto rp_zip = mmep::io::create_zip_in_memory({
        {"pack.mcmeta", to_bytes(mcmeta)},
        {"assets/minecraft/models/block/stone.json", to_bytes("rp_default_stone")},
        {"overlay_46/assets/minecraft/models/block/stone.json", to_bytes("rp_overlay_46_stone")},
        {"overlay_26/assets/minecraft/models/block/stone.json", to_bytes("rp_overlay_26_stone")}
    });
    REQUIRE(vanilla_zip.ok());
    REQUIRE(rp_zip.ok());

    AssetVfs vfs;
    vfs.set_target_pack_format(34);
    REQUIRE(vfs.add_memory_zip_source({"vanilla", "Vanilla", SourceLayer::VanillaBase, {}, true, 0},
                                      vanilla_zip.value()).ok());
    REQUIRE(vfs.add_memory_zip_source({"rp", "RP", SourceLayer::ResourcePack, {}, true, 0},
                                      rp_zip.value()).ok());

    // filter.block hides lower-layer hidden_block.json
    REQUIRE_FALSE(vfs.exists("assets/minecraft/models/block/hidden_block.json"));

    // Format 34 -> base RP file
    REQUIRE(vfs.read_string("assets/minecraft/models/block/stone.json").value() == "rp_default_stone");

    // Switch target pack format to 46 -> overlay_46 activates
    vfs.set_target_pack_format(46);
    REQUIRE(vfs.read_string("assets/minecraft/models/block/stone.json").value() == "rp_overlay_46_stone");

    // Switch target pack format to 70 (26.x min_format/max_format) -> overlay_26 activates
    vfs.set_target_pack_format(70);
    REQUIRE(vfs.read_string("assets/minecraft/models/block/stone.json").value() == "rp_overlay_26_stone");
}

#include "mmep/assets/instance_scanner.hpp"
#include <fstream>

namespace {

struct TempInstGuard {
    std::filesystem::path dir;

    explicit TempInstGuard(std::string suffix) {
        dir = std::filesystem::temp_directory_path() / ("mmep_inst_" + suffix);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }

    ~TempInstGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

void write_bytes_file(const std::filesystem::path& p, const std::vector<std::uint8_t>& data) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

} // namespace

TEST_CASE("Instance scanner parses PrismLauncher layout, .jar/.jar.disabled, and AssetProfile", "[assets][instance]") {
    using namespace mmep::assets;
    TempInstGuard tmp("prism_mock");

    const auto inst_dir = tmp.dir / "instances" / "StudioPack";
    const auto mc_dir = inst_dir / "minecraft";
    std::filesystem::create_directories(mc_dir / "mods");
    std::filesystem::create_directories(mc_dir / "resourcepacks");
    std::filesystem::create_directories(mc_dir / "saves" / "TestWorld" / "region");

    write_bytes_file(inst_dir / "instance.cfg", to_bytes("name=Studio Modpack\n"));
    write_bytes_file(inst_dir / "mmc-pack.json", to_bytes(R"({
        "components": [
            { "uid": "net.minecraft", "version": "1.21.4" },
            { "uid": "net.fabricmc.fabric-loader", "version": "0.16.10" }
        ]
    })"));

    auto mod_on_zip = mmep::io::create_zip_in_memory({
        {"fabric.mod.json", to_bytes(R"({"id":"decor","name":"Decor Mod","version":"1.0.0"})")},
        {"assets/decor/models/block/lamp.json", to_bytes("lamp_on")}
    });
    auto mod_off_zip = mmep::io::create_zip_in_memory({
        {"fabric.mod.json", to_bytes(R"({"id":"extra","name":"Extra Mod","version":"2.0.0"})")},
        {"assets/extra/models/block/pillar.json", to_bytes("pillar_off")}
    });
    REQUIRE(mod_on_zip.ok());
    REQUIRE(mod_off_zip.ok());

    write_bytes_file(mc_dir / "mods" / "decor.jar", mod_on_zip.value());
    write_bytes_file(mc_dir / "mods" / "extra.jar.disabled", mod_off_zip.value());

    auto scanned = scan_instance_directory(inst_dir);
    REQUIRE(scanned.ok());

    const auto& inst = scanned.value();
    REQUIRE(inst.launcher == LauncherKind::PrismLauncher);
    REQUIRE(inst.name == "Studio Modpack");
    REQUIRE(inst.minecraft_version == "1.21.4");
    REQUIRE(inst.mod_loader == "fabric");
    REQUIRE(inst.mods.size() == 2);
    REQUIRE(inst.worlds.size() == 1);
    REQUIRE(inst.worlds[0].name == "TestWorld");

    const AssetProfile prof = build_profile_from_instance(inst);
    auto json_res = serialize_asset_profile(prof);
    REQUIRE(json_res.ok());

    auto parsed_prof = parse_asset_profile(json_res.value());
    REQUIRE(parsed_prof.ok());
    REQUIRE(parsed_prof.value().mods.size() == 2);

    AssetVfs vfs;
    auto mounted = apply_profile_to_vfs(parsed_prof.value(), vfs);
    REQUIRE(mounted.ok());
    REQUIRE(mounted.value() == 2);

    // Enabled mod is active, .jar.disabled mod stays hidden until toggled on
    REQUIRE(vfs.exists("assets/decor/models/block/lamp.json"));
    REQUIRE_FALSE(vfs.exists("assets/extra/models/block/pillar.json"));

    // Toggle disabled mod ON via boolean switch
    for (const auto& s : vfs.list_sources()) {
        if (!s.enabled) {
            REQUIRE(vfs.set_source_enabled(s.id, true));
        }
    }
    REQUIRE(vfs.exists("assets/extra/models/block/pillar.json"));
}

TEST_CASE("ModelResolver preserves parent #texture variables for child overrides and resolves MC 26.3+ default end_rod", "[assets][model]") {
    using namespace mmep::assets;

    auto zip = mmep::io::create_zip_in_memory({
        {"assets/mymod/models/template/half_slab.json", to_bytes(R"({
            "textures": {
                "sides": "mymod:block/template_yellow",
                "top": "mymod:block/template_yellow"
            },
            "elements": [{
                "from": [0, 0, 0],
                "to": [16, 4, 16],
                "faces": {
                    "up": { "texture": "#top" },
                    "north": { "texture": "#sides" }
                }
            }]
        })")},
        {"assets/mymod/models/block/grass_half_slab.json", to_bytes(R"({
            "parent": "mymod:template/half_slab",
            "textures": {
                "top": "mymod:block/grass_top",
                "sides": "mymod:block/grass_side"
            }
        })")},
        {"assets/mymod/blockstates/grass_half_slab.json", to_bytes(R"({
            "variants": { "": { "model": "mymod:block/grass_half_slab" } }
        })")},
        {"assets/minecraft/models/block/end_rod.json", to_bytes(R"({
            "textures": { "end_rod": "minecraft:block/end_rod" },
            "elements": [{
                "from": [7, 0, 7],
                "to": [9, 16, 9],
                "faces": { "up": { "texture": "#end_rod" } }
            }]
        })")},
        {"assets/minecraft/blockstates/end_rod.json", to_bytes(R"({
            "variants": {
                "facing=down":  { "model": "minecraft:block/end_rod", "x": 180 },
                "facing=east":  { "model": "minecraft:block/end_rod", "x": 90, "y": 90 },
                "facing=north": { "model": "minecraft:block/end_rod", "x": 90 },
                "facing=south": { "model": "minecraft:block/end_rod", "x": 90, "y": 180 },
                "facing=up":    { "model": "minecraft:block/end_rod" },
                "facing=west":  { "model": "minecraft:block/end_rod", "x": 90, "y": 270 }
            }
        })")},
    });
    REQUIRE(zip.ok());

    AssetVfs vfs;
    SourceDescriptor sd{};
    sd.id = "test_zip";
    sd.layer = SourceLayer::Mod;
    REQUIRE(vfs.add_memory_zip_source(sd, zip.value()).ok());

    ModelResolver resolver(vfs);

    // Load parent first to populate cache, then resolve child: child must get grass_top, NOT template_yellow!
    auto parent_res = resolver.load_model("mymod:template/half_slab");
    REQUIRE(parent_res.ok());
    REQUIRE(parent_res.value()->elements[0].faces[static_cast<std::size_t>(Direction::Up)]->texture ==
            "mymod:block/template_yellow");

    auto child_app = resolver.resolve("mymod:grass_half_slab", {}, 0);
    REQUIRE_FALSE(child_app.is_missing_fallback);
    REQUIRE(child_app.parts.size() == 1);
    const auto& child_elem = child_app.parts[0].model->elements[0];
    REQUIRE(child_elem.faces[static_cast<std::size_t>(Direction::Up)]->texture == "mymod:block/grass_top");
    REQUIRE(child_elem.faces[static_cast<std::size_t>(Direction::North)]->texture == "mymod:block/grass_side");

    // MC 26.3+ compact string palette stores default end_rod with empty properties -> must resolve facing=up (rot_x=0)!
    auto rod_app = resolver.resolve("minecraft:end_rod", {}, 0);
    REQUIRE_FALSE(rod_app.is_missing_fallback);
    REQUIRE(rod_app.parts.size() == 1);
    REQUIRE(rod_app.parts[0].rot_x == 0);
    REQUIRE(rod_app.parts[0].rot_y == 0);
}
