// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_export.hpp"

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
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::cli {
namespace {

std::string to_lower_ascii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool parse_i32(const char* s, std::int32_t& out) {
    try {
        std::size_t idx = 0;
        const std::string str(s);
        out = std::stoi(str, &idx);
        return idx == str.size();
    } catch (...) {
        return false;
    }
}

bool parse_f32(const char* s, float& out) {
    try {
        std::size_t idx = 0;
        const std::string str(s);
        out = std::stof(str, &idx);
        return idx == str.size() && std::isfinite(out);
    } catch (...) {
        return false;
    }
}

void print_export_help() {
    std::cout
        << "Usage:\n"
        << "  mmep-cli export <world_dir> --out <file.obj|file.glb|file.schem>\n"
        << "    --min <x> <y> <z> --max <x> <y> <z>\n"
        << "    [--jar <client.jar>] [--mod <mod.jar> ...] [--mods-dir <dir>]\n"
        << "    [--rp <pack.zip|dir> ...] [--dim <minecraft:overworld>]\n"
        << "    [--scale <1.0>] [--blend <2>] [--center] [--no-cull]\n"
        << "    [--no-textures] [--external-atlas] [--cull-caves] [--vanilla-only]\n";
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
    std::string dimension_id = "minecraft:overworld";

    world::BlockPos min_pos{0, 60, 0};
    world::BlockPos max_pos{31, 120, 31};
    bool has_min = false;
    bool has_max = false;

    float scale = 1.0f;
    int biome_blend = 2;
    bool center_origin = false;
    bool face_culling = true;
    bool cull_caves = false;
    bool export_textures = true;
    bool embed_textures = true;
    bool vanilla_only = false;

    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--out" && i + 1 < argc) {
            out_path = io::path_from_utf8(argv[++i]);
        } else if (arg == "--jar" && i + 1 < argc) {
            client_jar = io::path_from_utf8(argv[++i]);
        } else if (arg == "--mod" && i + 1 < argc) {
            mod_jars.emplace_back(io::path_from_utf8(argv[++i]));
        } else if (arg == "--mods-dir" && i + 1 < argc) {
            mod_dirs.emplace_back(io::path_from_utf8(argv[++i]));
        } else if (arg == "--rp" && i + 1 < argc) {
            resource_packs.emplace_back(io::path_from_utf8(argv[++i]));
        } else if (arg == "--dim" && i + 1 < argc) {
            dimension_id = argv[++i];
        } else if (arg == "--scale" && i + 1 < argc) {
            if (!parse_f32(argv[++i], scale) || !std::isfinite(scale) || scale <= 0.0f) {
                spdlog::error("Invalid --scale value (must be finite and > 0)");
                return 1;
            }
        } else if (arg == "--blend" && i + 1 < argc) {
            std::int32_t b = 2;
            if (!parse_i32(argv[++i], b) || b < 0 || b > 7) {
                spdlog::error("Invalid --blend value (0..7)");
                return 1;
            }
            biome_blend = b;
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
            center_origin = true;
        } else if (arg == "--no-cull") {
            face_culling = false;
        } else if (arg == "--cull-caves") {
            cull_caves = true;
        } else if (arg == "--no-textures") {
            export_textures = false;
        } else if (arg == "--external-atlas") {
            embed_textures = false;
        } else if (arg == "--vanilla-only") {
            vanilla_only = true;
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
        exporter::SchemExportOptions sopt;
        sopt.vanilla_only = vanilla_only;
        sopt.schematic_name = io::path_to_utf8(out_path.stem());
        auto res = exporter::export_world_box_to_schem_v2(ws, min_pos, max_pos, out_path, sopt);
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
        std::cout << j.dump(2) << '\n';
        return 0;
    }

    if (ext != ".obj" && ext != ".glb") {
        spdlog::error("Unsupported output extension '{}'. Use .obj, .glb, or .schem", ext);
        return 1;
    }

    // Mount Asset VFS (Vanilla -> Mods -> ResourcePacks)
    assets::AssetVfs vfs;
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
    (void)adapters.load_from_vfs(vfs);

    mesher::MeshOptions mopt;
    mopt.face_culling = face_culling;
    mopt.cull_caves = cull_caves;
    mopt.center_xz_origin = center_origin;
    mopt.biome_blend_radius = biome_blend;
    mopt.deduplicate_double_sided_faces = true;
    mopt.adapters = &adapters;

    auto mesh_res = mesher::mesh_world_box(ws, models, textures, biomes, min_pos, max_pos, mopt);
    if (!mesh_res) {
        spdlog::error("Meshing failed: {}", mesh_res.error().message);
        return 1;
    }
    const auto& mesh = mesh_res.value();

    nlohmann::json summary = {
        {"out", io::path_to_utf8(out_path)},
        {"mounted_mods", mounted_mods},
        {"mounted_resource_packs", rp_order},
        {"blocks_visited", mesh.stats.blocks_visited},
        {"non_air_blocks", mesh.stats.non_air_blocks},
        {"missing_model_blocks", mesh.stats.missing_model_blocks},
        {"faces_emitted", mesh.stats.faces_emitted},
        {"faces_culled", mesh.stats.faces_culled}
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

    if (ext == ".obj") {
        exporter::ObjExportOptions oopt;
        oopt.scale = scale;
        oopt.export_textures = export_textures;
        auto res = exporter::export_mesh_to_obj(mesh, textures, out_path, oopt);
        if (!res) {
            spdlog::error("OBJ export failed: {}", res.error().message);
            return 1;
        }
        summary["format"] = "obj";
        summary["vertices"] = res.value().vertices_written;
        summary["triangles"] = res.value().triangles_written;
        summary["materials"] = res.value().materials_written;
        summary["textures_exported"] = res.value().textures_exported;
    } else {
        exporter::GlbExportOptions gopt;
        gopt.scale = scale;
        gopt.embed_textures = embed_textures;
        gopt.atlas_gutter_px = 4;
        auto res = exporter::export_mesh_to_glb(mesh, textures, out_path, gopt);
        if (!res) {
            spdlog::error("GLB export failed: {}", res.error().message);
            return 1;
        }
        summary["format"] = "glb";
        summary["vertices"] = res.value().vertices_written;
        summary["triangles"] = res.value().triangles_written;
        summary["materials"] = res.value().materials_written;
        summary["textures_packed"] = res.value().textures_packed;
        summary["atlas_size"] = {res.value().atlas_width, res.value().atlas_height};
        summary["glb_bytes"] = res.value().glb_bytes;
    }

    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    summary["elapsed_ms"] = ms;
    std::cout << summary.dump(2) << '\n';
    return 0;
}

} // namespace mmep::cli
