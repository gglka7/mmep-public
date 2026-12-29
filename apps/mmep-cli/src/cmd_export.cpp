// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_export.hpp"
#include "cli_utils.hpp"

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/mod_adapter.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/export/obj_exporter.hpp"
#include "mmep/export/schem_exporter.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/mod_codecs/lua_plugin_codec.hpp"
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::cli {
namespace {

bool parse_i32(const char* s, std::int32_t& out) {
    return s != nullptr && parse_i32_exact(s, out);
}

bool parse_f32(const char* s, float& out) {
    return s != nullptr && parse_f32_exact(s, out);
}

std::optional<exporter::GeometrySplitMode> parse_split_mode(std::string_view raw) {
    const std::string v = to_lower_ascii(raw);
    if (v == "monolithic" || v == "mono" || v == "single") {
        return exporter::GeometrySplitMode::Monolithic;
    }
    if (v == "material" || v == "materials" || v == "by-material" || v == "by_material") {
        return exporter::GeometrySplitMode::SplitByMaterial;
    }
    if (v == "block" || v == "blocks" || v == "block-type" || v == "block_type" || v == "by-block" || v == "by_block") {
        return exporter::GeometrySplitMode::SplitByBlockType;
    }
    return std::nullopt;
}

std::optional<exporter::TextureExportMode> parse_texture_mode(std::string_view raw) {
    const std::string v = to_lower_ascii(std::string(raw));
    if (v == "atlas") {
        return exporter::TextureExportMode::Atlas;
    }
    if (v == "individual" || v == "individual-pngs" || v == "individual_pngs" || v == "png" || v == "pngs") {
        return exporter::TextureExportMode::IndividualPngs;
    }
    if (v == "solid" || v == "solid-colors" || v == "solid_colors" || v == "none") {
        return exporter::TextureExportMode::SolidColors;
    }
    return std::nullopt;
}

std::optional<int> parse_rotate_y_turns(std::string_view raw) {
    std::int32_t deg = 0;
    const std::string s(raw);
    if (!parse_i32(s.c_str(), deg)) {
        return std::nullopt;
    }
    if (deg == 0 || deg == 90 || deg == 180 || deg == 270) {
        return deg / 90;
    }
    return std::nullopt;
}

bool parse_animatable_spec(std::string_view raw, mesher::AnimatableSplitOptions& sp) {
    const std::string low = to_lower_ascii(std::string(raw));
    if (low == "none" || low == "off" || low == "false") {
        sp.enabled = false;
        return true;
    }
    sp.enabled = true;
    sp.doors = sp.trapdoors = sp.fence_gates = sp.chests = sp.pistons =
        sp.levers = sp.buttons = sp.pressure_plates = sp.signs =
        sp.banners = sp.heads = sp.bells = false;
    if (low == "all" || low == "true") {
        sp.doors = sp.trapdoors = sp.fence_gates = sp.chests = sp.pistons =
            sp.levers = sp.buttons = sp.pressure_plates = sp.signs =
            sp.banners = sp.heads = sp.bells = true;
        return true;
    }
    std::size_t pos = 0;
    while (pos < low.size()) {
        std::size_t comma = low.find(',', pos);
        if (comma == std::string::npos) comma = low.size();
        const std::string_view tok = std::string_view(low).substr(pos, comma - pos);
        if (tok == "door" || tok == "doors") sp.doors = true;
        else if (tok == "trapdoor" || tok == "trapdoors") sp.trapdoors = true;
        else if (tok == "fence_gate" || tok == "fence_gates" || tok == "fence-gate" || tok == "fence-gates") sp.fence_gates = true;
        else if (tok == "chest" || tok == "chests") sp.chests = true;
        else if (tok == "piston" || tok == "pistons") sp.pistons = true;
        else if (tok == "lever" || tok == "levers") sp.levers = true;
        else if (tok == "button" || tok == "buttons") sp.buttons = true;
        else if (tok == "pressure_plate" || tok == "pressure_plates" || tok == "plates") sp.pressure_plates = true;
        else if (tok == "sign" || tok == "signs") sp.signs = true;
        else if (tok == "banner" || tok == "banners") sp.banners = true;
        else if (tok == "head" || tok == "heads" || tok == "skull" || tok == "skulls") sp.heads = true;
        else if (tok == "bell" || tok == "bells") sp.bells = true;
        else if (!tok.empty()) return false;
        pos = (comma < low.size()) ? (comma + 1) : low.size();
    }
    return true;
}

void print_export_help() {
    std::cout
        << "Usage:\n"
        << "  mmep-cli export <world_dir> --out <file.obj|file.glb|file.schem>\n"
        << "    --min <x> <y> <z> --max <x> <y> <z>\n"
        << "    [--dim <minecraft:overworld>] [--jar <client.jar>]\n"
        << "    [--mod <mod.jar> ...] [--mods-dir <dir> ...] [--rp <pack.zip|dir> ...]\n"
        << "    [--plugins-dir <dir> ...] [--plugin <script.lua> ...]\n"
        << "  Mineways-style 3D options (GLB & OBJ):\n"
        << "    [--split monolithic|material|block]   Geometry splitting mode\n"
        << "    [--up-axis y|z] [--z-up]              Up-axis orientation (default: y)\n"
        << "    [--rotate 0|90|180|270]               Rotate export CW around Y (degrees)\n"
        << "    [--textures atlas|individual|solid]   Texture mode (GLB default: atlas; OBJ default: individual)\n"
        << "    [--external-atlas | --external-textures] Write external PNGs instead of embedding in GLB\n"
        << "    [--gutter <0..8>] [--scale <1.0>] [--no-flip-v] [--no-double-sided]\n"
        << "    [--tile-chunks <4..64>]               Split large export into seamless NxN-chunk tiles\n"
        << "  Meshing, filtering & entity parity:\n"
        << "    [--center] [--blend <0..7>] [--no-cull] [--cull-caves] [--cull-void-bottom]\n"
        << "    [--cutaway | --no-cutaway] [--surface-only] [--surface-margin <N>]\n"
        << "    [--surface-skip-nether-ceiling] [--y-cut <Y>] [--solid-leaves]\n"
        << "    [--no-fluids] [--no-entities] [--no-display-entities] [--separate-display-entities]\n"
        << "    [--no-barriers] [--hide-plants] [--hide-stone]\n"
        << "    [--exclude-block <id> ...] [--only-block <substring>]\n"
        << "    [--missing-blocks include|separate|exclude] [--highlight-missing] [--no-colorize-missing]\n"
        << "    [--no-dedup-faces] [--no-textures]\n"
        << "    [--animatable all|none|doors,chests,levers,...] [--animatable-id-filter <substr>] [--animatable-max <N>]\n"
        << "  Sponge Schematic v2 (.schem):\n"
        << "    [--vanilla-only] [--no-block-entities] [--schem-name <name>]\n";
}

} // namespace

int cmd_export(int argc, char** argv) {
    if (argc < 3) {
        print_export_help();
        return 1;
    }
    if (std::string_view(argv[2]) == "--help" || std::string_view(argv[2]) == "-h") {
        print_export_help();
        return 0;
    }

    const std::filesystem::path world_dir = io::path_from_utf8(argv[2]);
    std::filesystem::path out_path;
    std::filesystem::path client_jar;
    std::vector<std::filesystem::path> mod_jars;
    std::vector<std::filesystem::path> mod_dirs;
    std::vector<std::filesystem::path> resource_packs;
    std::vector<std::filesystem::path> plugin_dirs;
    std::vector<std::filesystem::path> plugin_files;
    std::string dimension_id = "minecraft:overworld";

    world::BlockPos min_pos{0, 60, 0};
    world::BlockPos max_pos{31, 120, 31};
    bool has_min = false;
    bool has_max = false;

    float scale = 1.0f;
    int atlas_gutter_px = 4;
    int rotate_y_turns = 0;
    bool up_axis_z = false;
    bool embed_textures = true;
    bool double_sided_transparent = true;
    bool flip_v = true;
    std::optional<exporter::GeometrySplitMode> split_mode_opt;
    std::optional<exporter::TextureExportMode> texture_mode_opt;
    int tile_chunks = 0; // 0 = single file

    mesher::MeshOptions mopt{};
    mopt.face_culling = true;
    mopt.treat_outside_bounds_as_air = true;
    mopt.biome_blend_radius = 2;
    mopt.deduplicate_double_sided_faces = true;

    exporter::SchemExportOptions sopt{};

    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_export_help();
            return 0;
        } else if (arg == "--out" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--out path cannot be empty");
                return 1;
            }
            out_path = io::path_from_utf8(v);
        } else if (arg == "--jar" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--jar path cannot be empty");
                return 1;
            }
            client_jar = io::path_from_utf8(v);
        } else if (arg == "--mod" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--mod path cannot be empty");
                return 1;
            }
            mod_jars.emplace_back(io::path_from_utf8(v));
        } else if (arg == "--mods-dir" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--mods-dir path cannot be empty");
                return 1;
            }
            mod_dirs.emplace_back(io::path_from_utf8(v));
        } else if (arg == "--rp" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--rp path cannot be empty");
                return 1;
            }
            resource_packs.emplace_back(io::path_from_utf8(v));
        } else if (arg == "--plugins-dir" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--plugins-dir path cannot be empty");
                return 1;
            }
            plugin_dirs.emplace_back(io::path_from_utf8(v));
        } else if (arg == "--plugin" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--plugin path cannot be empty");
                return 1;
            }
            plugin_files.emplace_back(io::path_from_utf8(v));
        } else if (arg == "--dim" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--dim value cannot be empty");
                return 1;
            }
            dimension_id = std::string(v);
        } else if (arg == "--scale" && i + 1 < argc) {
            if (!parse_f32(argv[++i], scale) || !std::isfinite(scale) || scale < 1e-4f || scale > 1e4f) {
                spdlog::error("Invalid --scale value (expected finite value in 1e-4..1e4)");
                return 1;
            }
        } else if (arg == "--gutter" && i + 1 < argc) {
            std::int32_t g = 4;
            if (!parse_i32(argv[++i], g) || g < 0 || g > 8) {
                spdlog::error("Invalid --gutter value (0..8)");
                return 1;
            }
            atlas_gutter_px = g;
        } else if (arg == "--split" && i + 1 < argc) {
            auto parsed = parse_split_mode(argv[++i]);
            if (!parsed) {
                spdlog::error("Invalid --split mode (expected monolithic|material|block)");
                return 1;
            }
            split_mode_opt = *parsed;
        } else if (arg == "--up-axis" && i + 1 < argc) {
            const std::string ax = to_lower_ascii(argv[++i]);
            if (ax == "y" || ax == "y-up" || ax == "yup") {
                up_axis_z = false;
            } else if (ax == "z" || ax == "z-up" || ax == "zup") {
                up_axis_z = true;
            } else {
                spdlog::error("Invalid --up-axis value (expected y or z)");
                return 1;
            }
        } else if (arg == "--z-up") {
            up_axis_z = true;
        } else if ((arg == "--rotate" || arg == "--rotate-y") && i + 1 < argc) {
            auto turns = parse_rotate_y_turns(argv[++i]);
            if (!turns) {
                spdlog::error("Invalid --rotate value (expected 0, 90, 180, or 270)");
                return 1;
            }
            rotate_y_turns = *turns;
        } else if (arg == "--textures" && i + 1 < argc) {
            auto tm = parse_texture_mode(argv[++i]);
            if (!tm) {
                spdlog::error("Invalid --textures mode (expected atlas|individual|solid)");
                return 1;
            }
            texture_mode_opt = *tm;
        } else if (arg == "--no-textures") {
            texture_mode_opt = exporter::TextureExportMode::SolidColors;
        } else if (arg == "--external-atlas" || arg == "--external-textures") {
            embed_textures = false;
        } else if (arg == "--no-flip-v") {
            flip_v = false;
        } else if (arg == "--no-double-sided") {
            double_sided_transparent = false;
        } else if (arg == "--tile-chunks" && i + 1 < argc) {
            std::int32_t tc = 0;
            if (!parse_i32(argv[++i], tc) || tc < 4 || tc > 64) {
                spdlog::error("Invalid --tile-chunks value (4..64)");
                return 1;
            }
            tile_chunks = tc;
        } else if (arg == "--blend" && i + 1 < argc) {
            std::int32_t b = 2;
            if (!parse_i32(argv[++i], b) || b < 0 || b > 7) {
                spdlog::error("Invalid --blend value (0..7)");
                return 1;
            }
            mopt.biome_blend_radius = b;
        } else if (arg == "--min" && i + 3 < argc) {
            if (!parse_i32(argv[i + 1], min_pos.x) ||
                !parse_i32(argv[i + 2], min_pos.y) ||
                !parse_i32(argv[i + 3], min_pos.z)) {
                spdlog::error("Invalid --min coordinates");
                return 1;
            }
            i += 3;
            has_min = true;
        } else if (arg == "--max" && i + 3 < argc) {
            if (!parse_i32(argv[i + 1], max_pos.x) ||
                !parse_i32(argv[i + 2], max_pos.y) ||
                !parse_i32(argv[i + 3], max_pos.z)) {
                spdlog::error("Invalid --max coordinates");
                return 1;
            }
            i += 3;
            has_max = true;
        } else if (arg == "--center") {
            mopt.center_xz_origin = true;
        } else if (arg == "--no-cull") {
            mopt.face_culling = false;
        } else if (arg == "--cull-caves") {
            mopt.cull_caves = true;
        } else if (arg == "--cull-void-bottom") {
            mopt.cull_void_bottom = true;
        } else if (arg == "--cutaway") {
            mopt.treat_outside_bounds_as_air = true;
        } else if (arg == "--no-cutaway") {
            mopt.treat_outside_bounds_as_air = false;
        } else if (arg == "--surface-only") {
            mopt.surface_only = true;
        } else if (arg == "--surface-margin" && i + 1 < argc) {
            std::int32_t m = 8;
            if (!parse_i32(argv[++i], m) || m < 1 || m > 384) {
                spdlog::error("Invalid --surface-margin value (1..384)");
                return 1;
            }
            mopt.surface_margin_below = m;
        } else if (arg == "--surface-skip-nether-ceiling") {
            mopt.surface_skip_nether_ceiling = true;
        } else if (arg == "--y-cut" && i + 1 < argc) {
            std::int32_t yc = 320;
            if (!parse_i32(argv[++i], yc)) {
                spdlog::error("Invalid --y-cut value");
                return 1;
            }
            mopt.custom_y_cut_enabled = true;
            mopt.custom_y_cut_max = yc;
        } else if (arg == "--solid-leaves") {
            mopt.solid_leaves = true;
        } else if (arg == "--no-fluids") {
            mopt.include_fluids = false;
        } else if (arg == "--no-entities") {
            mopt.include_entities = false;
        } else if (arg == "--no-display-entities") {
            mopt.include_display_entities = false;
        } else if (arg == "--separate-display-entities") {
            mopt.separate_display_entities = true;
        } else if (arg == "--no-barriers") {
            mopt.show_barrier_blocks = false;
        } else if (arg == "--hide-plants") {
            mopt.hide_plants = true;
        } else if (arg == "--hide-stone") {
            mopt.hide_stone_and_deepslate = true;
        } else if (arg == "--exclude-block" && i + 1 < argc) {
            mopt.excluded_block_ids.insert(argv[++i]);
        } else if (arg == "--only-block" && i + 1 < argc) {
            mopt.only_block_substring = argv[++i];
        } else if (arg == "--missing-blocks" && i + 1 < argc) {
            const std::string mv = to_lower_ascii(argv[++i]);
            if (mv == "include") {
                mopt.missing_block_mode = mesher::MissingBlockMode::Include;
                mopt.emit_missing_cubes = true;
            } else if (mv == "separate") {
                mopt.missing_block_mode = mesher::MissingBlockMode::SeparateNode;
                mopt.emit_missing_cubes = true;
            } else if (mv == "exclude") {
                mopt.missing_block_mode = mesher::MissingBlockMode::Exclude;
                mopt.emit_missing_cubes = false;
            } else {
                spdlog::error("Invalid --missing-blocks mode (expected include|separate|exclude)");
                return 1;
            }
        } else if (arg == "--highlight-missing") {
            mopt.highlight_missing_blocks = true;
        } else if (arg == "--no-colorize-missing") {
            mopt.colorize_missing_blocks = false;
        } else if (arg == "--no-dedup-faces") {
            mopt.deduplicate_double_sided_faces = false;
        } else if (arg == "--animatable" && i + 1 < argc) {
            if (!parse_animatable_spec(argv[++i], mopt.animatable_split)) {
                spdlog::error("Invalid --animatable category list");
                return 1;
            }
        } else if (arg == "--animatable-id-filter" && i + 1 < argc) {
            mopt.animatable_split.id_substring = argv[++i];
        } else if (arg == "--animatable-max" && i + 1 < argc) {
            std::int32_t mx = 4096;
            if (!parse_i32(argv[++i], mx) || mx < 1 || mx > 65536) {
                spdlog::error("Invalid --animatable-max value (1..65536)");
                return 1;
            }
            mopt.animatable_split.max_separated_objects = static_cast<std::size_t>(mx);
        } else if (arg == "--vanilla-only") {
            sopt.vanilla_only = true;
        } else if (arg == "--no-block-entities") {
            sopt.include_block_entities = false;
        } else if (arg == "--schem-name" && i + 1 < argc) {
            sopt.schematic_name = argv[++i];
        } else {
            spdlog::error("Unknown or incomplete option: {}", arg);
            print_export_help();
            return 1;
        }
    }

    if (out_path.empty() || !has_min || !has_max) {
        spdlog::error("Required flags missing: --out, --min X Y Z, and --max X Y Z");
        print_export_help();
        return 1;
    }

    if (is_path_inside_dir(out_path, world_dir)) {
        spdlog::error("Refusing to write export inside source world directory: {}", io::path_to_utf8(out_path));
        return 1;
    }
    {
        std::error_code oec;
        if (std::filesystem::is_directory(out_path, oec) && !oec) {
            spdlog::error("Export output path is an existing directory: {}", io::path_to_utf8(out_path));
            return 1;
        }
    }

    const world::BlockPos lo{
        std::min(min_pos.x, max_pos.x),
        std::min(min_pos.y, max_pos.y),
        std::min(min_pos.z, max_pos.z),
    };
    const world::BlockPos hi{
        std::max(min_pos.x, max_pos.x),
        std::max(min_pos.y, max_pos.y),
        std::max(min_pos.z, max_pos.z),
    };

    if (lo.x < -world::kMinecraftPackedPosLimit || hi.x >= world::kMinecraftPackedPosLimit ||
        lo.z < -world::kMinecraftPackedPosLimit || hi.z >= world::kMinecraftPackedPosLimit ||
        lo.y < -2048 || hi.y > 2048) {
        spdlog::error("Export bounds out of safe Minecraft coordinate range (XZ in [{}, {}], Y in [-2048, 2048])",
                      -world::kMinecraftPackedPosLimit, world::kMinecraftPackedPosLimit - 1);
        return 1;
    }

    const std::string ext = to_lower_ascii(io::path_to_utf8(out_path.extension()));
    const auto t0 = std::chrono::steady_clock::now();

    world::WorldSessionOptions wopt;
    wopt.read_only = true;
    auto ws_res = world::WorldSession::open(world_dir, dimension_id, wopt);
    if (!ws_res) {
        spdlog::error("Failed to open world: {}", ws_res.error().message);
        return 1;
    }
    auto& ws = *ws_res.value();

    // Voxel export (.schem v2) does not require textures/models
    if (ext == ".schem") {
        if (sopt.schematic_name.empty() || sopt.schematic_name == "MMEP Export") {
            sopt.schematic_name = io::path_to_utf8(out_path.stem());
        }
        auto res = exporter::export_world_box_to_schem_v2(ws, lo, hi, out_path, sopt);
        if (!res) {
            spdlog::error("Schem export failed: {}", res.error().message);
            return 1;
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        const auto& st = res.value();
        nlohmann::json j = {
            {"format", "sponge_schem_v2"},
            {"out", io::path_to_utf8(out_path)},
            {"dimensions", {st.width, st.height, st.length}},
            {"DataVersion", st.data_version},
            {"palette_size", st.palette_size},
            {"block_entities", st.block_entities_exported},
            {"skipped_modded_blocks", st.skipped_modded_blocks},
            {"file_bytes", st.file_bytes},
            {"elapsed_ms", ms}
        };
        std::cout << dump_json_safe(j) << '\n';
        return 0;
    }

    if (ext != ".obj" && ext != ".glb") {
        spdlog::error("Unsupported output extension '{}'. Use .obj, .glb, or .schem", ext);
        return 1;
    }

    const bool is_obj = (ext == ".obj");
    const exporter::GeometrySplitMode split_mode = split_mode_opt.value_or(exporter::GeometrySplitMode::Monolithic);
    const exporter::TextureExportMode tex_mode = texture_mode_opt.value_or(
        is_obj ? exporter::TextureExportMode::IndividualPngs : exporter::TextureExportMode::Atlas);

    // Mount Asset VFS (Vanilla -> Mods -> ResourcePacks)
    assets::AssetVfs vfs;
    vfs.set_target_pack_format(infer_pack_format_from_data_version(ws.world_data_version()));
    std::size_t mounted_mods = 0;

    if (!client_jar.empty()) {
        auto r = vfs.add_path_source({"vanilla", "Vanilla", assets::SourceLayer::VanillaBase, client_jar, true, 0});
        if (!r) {
            spdlog::error("Failed mounting client.jar: {}", r.error().message);
            return 1;
        }
    }

    int mod_order = 0;
    for (const auto& mdir : mod_dirs) {
        std::error_code ec;
        if (!std::filesystem::is_directory(mdir, ec) || ec) {
            spdlog::error("Mods directory not found: {}", io::path_to_utf8(mdir));
            return 1;
        }
        std::vector<std::filesystem::path> found;
        for (auto it = std::filesystem::directory_iterator(
                 mdir, std::filesystem::directory_options::skip_permission_denied, ec);
             !ec && it != std::filesystem::directory_iterator();
             it.increment(ec)) {
            std::error_code fe_ec;
            if (it->is_regular_file(fe_ec) && !fe_ec &&
                to_lower_ascii(io::path_to_utf8(it->path().filename())).ends_with(".jar")) {
                found.push_back(it->path());
            }
        }
        std::sort(found.begin(), found.end());
        for (const auto& jar : found) {
            auto r = vfs.add_path_source(
                {"mod_" + std::to_string(mod_order), io::path_to_utf8(jar.filename()),
                 assets::SourceLayer::Mod, jar, true, mod_order});
            if (r) {
                ++mounted_mods;
                ++mod_order;
            }
        }
    }

    for (const auto& jar : mod_jars) {
        auto r = vfs.add_path_source(
            {"mod_" + std::to_string(mod_order), io::path_to_utf8(jar.filename()),
             assets::SourceLayer::Mod, jar, true, mod_order});
        if (!r) {
            spdlog::error("Failed mounting mod JAR: {}", r.error().message);
            return 1;
        }
        ++mounted_mods;
        ++mod_order;
    }

    int rp_order = 0;
    for (const auto& rp : resource_packs) {
        auto r = vfs.add_path_source(
            {"rp_" + std::to_string(rp_order), io::path_to_utf8(rp.filename()),
             assets::SourceLayer::ResourcePack, rp, true, rp_order});
        if (!r) {
            spdlog::error("Failed mounting resource pack: {}", r.error().message);
            return 1;
        }
        ++rp_order;
    }

    assets::ModelResolver models(vfs);
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);
    assets::ModAdapterRegistry adapters;
    adapters.load_builtin_defaults();
    (void)adapters.load_from_vfs(vfs);

    std::shared_ptr<const mod_codecs::ModCodecRegistry> custom_codecs;
    if (!plugin_dirs.empty() || !plugin_files.empty()) {
        auto lua_reg = std::make_shared<mod_codecs::LuaPluginRegistry>();
        for (const auto& pdir : plugin_dirs) {
            std::error_code pec;
            if (!std::filesystem::is_directory(pdir, pec) || pec) {
                spdlog::error("Lua plugins directory not found: {}", io::path_to_utf8(pdir));
                return 1;
            }
            (void)lua_reg->load_from_directory(pdir);
        }
        for (const auto& pfile : plugin_files) {
            auto lr = lua_reg->load_from_file(pfile, true);
            if (!lr) {
                spdlog::error("Failed loading Lua plugin {}: {}", io::path_to_utf8(pfile), lr.error().message);
                return 1;
            }
        }
        custom_codecs = mod_codecs::build_codec_registry_with_lua(std::move(lua_reg));
    }

    mopt.adapters = &adapters;
    mopt.mod_codecs = custom_codecs.get();
    mopt.world_min_y = ws.min_valid_y();
    mopt.split_by_block_type = (split_mode == exporter::GeometrySplitMode::SplitByBlockType);

    exporter::GlbExportOptions gopt{};
    gopt.scale = scale;
    gopt.atlas_gutter_px = atlas_gutter_px;
    gopt.embed_textures = embed_textures;
    gopt.double_sided_transparent = double_sided_transparent;
    gopt.rotate_y_turns = rotate_y_turns;
    gopt.up_axis_z = up_axis_z;
    gopt.split_mode = split_mode;
    gopt.texture_mode = tex_mode;

    exporter::ObjExportOptions oopt{};
    oopt.scale = scale;
    oopt.export_textures = (tex_mode != exporter::TextureExportMode::SolidColors);
    oopt.flip_v = flip_v;
    oopt.split_groups_by_material = (split_mode == exporter::GeometrySplitMode::SplitByMaterial);
    oopt.rotate_y_turns = rotate_y_turns;
    oopt.up_axis_z = up_axis_z;
    oopt.split_mode = split_mode;
    oopt.texture_mode = tex_mode;
    oopt.atlas_gutter_px = atlas_gutter_px;

    // Optional seamless tiled export (--tile-chunks N)
    if (tile_chunks > 0) {
        const std::int64_t tile_blocks = static_cast<std::int64_t>(tile_chunks) * 16LL;
        const std::int64_t span_x = static_cast<std::int64_t>(hi.x) - static_cast<std::int64_t>(lo.x) + 1LL;
        const std::int64_t span_z = static_cast<std::int64_t>(hi.z) - static_cast<std::int64_t>(lo.z) + 1LL;
        const std::int64_t tx_cnt = std::max<std::int64_t>(1LL, (span_x + tile_blocks - 1LL) / tile_blocks);
        const std::int64_t tz_cnt = std::max<std::int64_t>(1LL, (span_z + tile_blocks - 1LL) / tile_blocks);
        constexpr std::int64_t kMaxExportTiles = 65536LL;
        if (tx_cnt > kMaxExportTiles || tz_cnt > kMaxExportTiles || tx_cnt * tz_cnt > kMaxExportTiles) {
            spdlog::error("Tiled export grid ({}x{} tiles) exceeds safe limit ({})",
                          tx_cnt, tz_cnt, kMaxExportTiles);
            return 1;
        }
        const auto parent_dir = out_path.has_parent_path() ? out_path.parent_path() : std::filesystem::path(".");
        const std::string stem = io::path_to_utf8(out_path.stem());

        const double origin_x = mopt.center_xz_origin
            ? (static_cast<double>(static_cast<std::int64_t>(lo.x) + static_cast<std::int64_t>(hi.x) + 1LL) * 0.5)
            : static_cast<double>(lo.x);
        const double origin_y = static_cast<double>(lo.y);
        const double origin_z = mopt.center_xz_origin
            ? (static_cast<double>(static_cast<std::int64_t>(lo.z) + static_cast<std::int64_t>(hi.z) + 1LL) * 0.5)
            : static_cast<double>(lo.z);

        nlohmann::json tiles_arr = nlohmann::json::array();
        std::size_t total_tris = 0;
        std::size_t total_verts = 0;
        std::size_t total_objs = 0;

        for (std::int64_t tz = 0; tz < tz_cnt; ++tz) {
            for (std::int64_t tx = 0; tx < tx_cnt; ++tx) {
                const std::int64_t tlx = static_cast<std::int64_t>(lo.x) + tx * tile_blocks;
                const std::int64_t tlz = static_cast<std::int64_t>(lo.z) + tz * tile_blocks;
                const std::int64_t thx = std::min<std::int64_t>(hi.x, tlx + tile_blocks - 1LL);
                const std::int64_t thz = std::min<std::int64_t>(hi.z, tlz + tile_blocks - 1LL);
                const world::BlockPos t_lo{static_cast<std::int32_t>(tlx), lo.y, static_cast<std::int32_t>(tlz)};
                const world::BlockPos t_hi{static_cast<std::int32_t>(thx), hi.y, static_cast<std::int32_t>(thz)};
                mesher::MeshOptions tile_mopt = mopt;
                tile_mopt.center_xz_origin = false;
                tile_mopt.has_cutaway_bounds = true;
                tile_mopt.cutaway_min = lo;
                tile_mopt.cutaway_max = hi;

                auto mres = mesher::mesh_world_box(ws, models, textures, biomes, t_lo, t_hi, tile_mopt);
                if (!mres) {
                    spdlog::error("Tile meshing failed: {}", mres.error().message);
                    return 1;
                }
                if (mres.value().stats.total_triangles == 0) {
                    continue;
                }
                const auto tile_path = parent_dir / io::path_from_utf8(
                    stem + "_x" + std::to_string(tx) + "_z" + std::to_string(tz) + ext);
                const float dx = static_cast<float>(static_cast<double>(t_lo.x) - origin_x);
                const float dy = static_cast<float>(static_cast<double>(t_lo.y) - origin_y);
                const float dz = static_cast<float>(static_cast<double>(t_lo.z) - origin_z);

                if (is_obj) {
                    auto tile_oopt = oopt;
                    tile_oopt.world_offset = {dx, dy, dz};
                    auto r = exporter::export_mesh_to_obj(mres.value(), textures, tile_path, tile_oopt);
                    if (!r) {
                        spdlog::error("Tile OBJ export failed: {}", r.error().message);
                        return 1;
                    }
                    total_tris += r.value().triangles_written;
                    total_verts += r.value().vertices_written;
                    total_objs += r.value().objects_written;
                } else {
                    auto tile_gopt = gopt;
                    tile_gopt.root_translation = {dx, dy, dz};
                    auto r = exporter::export_mesh_to_glb(mres.value(), textures, tile_path, tile_gopt);
                    if (!r) {
                        spdlog::error("Tile GLB export failed: {}", r.error().message);
                        return 1;
                    }
                    total_tris += r.value().triangles_written;
                    total_verts += r.value().vertices_written;
                    total_objs += r.value().objects_written;
                }
                tiles_arr.push_back(io::path_to_utf8(tile_path));
            }
        }

        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        nlohmann::json summary = {
            {"format", is_obj ? "obj" : "glb"},
            {"tiled", true},
            {"tile_chunks", tile_chunks},
            {"tiles_grid", {tx_cnt, tz_cnt}},
            {"tiles", std::move(tiles_arr)},
            {"split_mode", std::string(exporter::geometry_split_mode_name(split_mode))},
            {"up_axis", up_axis_z ? "Z" : "Y"},
            {"rotate_y_deg", rotate_y_turns * 90},
            {"texture_mode", std::string(exporter::texture_export_mode_name(tex_mode))},
            {"mounted_mods", mounted_mods},
            {"mounted_resource_packs", rp_order},
            {"vertices", total_verts},
            {"triangles", total_tris},
            {"objects", total_objs},
            {"elapsed_ms", ms}
        };
        std::cout << dump_json_safe(summary) << '\n';
        return 0;
    }

    auto mesh_res = mesher::mesh_world_box(ws, models, textures, biomes, lo, hi, mopt);
    if (!mesh_res) {
        spdlog::error("Meshing failed: {}", mesh_res.error().message);
        return 1;
    }
    const auto& mesh = mesh_res.value();

    nlohmann::json summary = {
        {"out", io::path_to_utf8(out_path)},
        {"split_mode", std::string(exporter::geometry_split_mode_name(split_mode))},
        {"up_axis", up_axis_z ? "Z" : "Y"},
        {"rotate_y_deg", rotate_y_turns * 90},
        {"texture_mode", std::string(exporter::texture_export_mode_name(tex_mode))},
        {"mounted_mods", mounted_mods},
        {"mounted_resource_packs", rp_order},
        {"blocks_visited", mesh.stats.blocks_visited},
        {"non_air_blocks", mesh.stats.non_air_blocks},
        {"missing_model_blocks", mesh.stats.missing_model_blocks},
        {"faces_emitted", mesh.stats.faces_emitted},
        {"faces_culled", mesh.stats.faces_culled},
        {"separated_objects", mesh.separated_objects.size()}
    };
    if (!mesh.stats.missing_block_counts.empty()) {
        std::vector<std::pair<std::string, std::size_t>> mlist(
            mesh.stats.missing_block_counts.begin(), mesh.stats.missing_block_counts.end());
        std::sort(mlist.begin(), mlist.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        nlohmann::json top = nlohmann::json::object();
        for (std::size_t k = 0; k < std::min<std::size_t>(mlist.size(), 10); ++k) {
            top[mlist[k].first] = mlist[k].second;
        }
        summary["top_missing_blocks"] = std::move(top);
    }

    if (is_obj) {
        auto res = exporter::export_mesh_to_obj(mesh, textures, out_path, oopt);
        if (!res) {
            spdlog::error("OBJ export failed: {}", res.error().message);
            return 1;
        }
        summary["format"] = "obj";
        summary["vertices"] = res.value().vertices_written;
        summary["quads"] = res.value().quads_written;
        summary["triangles"] = res.value().triangles_written;
        summary["materials"] = res.value().materials_written;
        summary["objects"] = res.value().objects_written;
        summary["textures_exported"] = res.value().textures_exported;
        if (res.value().atlas_width > 0 && res.value().atlas_height > 0) {
            summary["atlas_size"] = {res.value().atlas_width, res.value().atlas_height};
        }
    } else {
        auto res = exporter::export_mesh_to_glb(mesh, textures, out_path, gopt);
        if (!res) {
            spdlog::error("GLB export failed: {}", res.error().message);
            return 1;
        }
        summary["format"] = "glb";
        summary["vertices"] = res.value().vertices_written;
        summary["triangles"] = res.value().triangles_written;
        summary["materials"] = res.value().materials_written;
        summary["objects"] = res.value().objects_written;
        summary["textures_packed"] = res.value().textures_packed;
        summary["atlas_size"] = {res.value().atlas_width, res.value().atlas_height};
        summary["glb_bytes"] = res.value().glb_bytes;
    }

    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    summary["elapsed_ms"] = ms;
    std::cout << dump_json_safe(summary) << '\n';
    return 0;
}

} // namespace mmep::cli
