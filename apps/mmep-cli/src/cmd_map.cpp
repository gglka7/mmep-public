// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_map.hpp"

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/png_encode.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/render/world_map_2d.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::cli {
namespace {

bool parse_i32_map(const char* s, std::int32_t& out) {
    try {
        std::size_t idx = 0;
        const std::string str(s);
        out = std::stoi(str, &idx);
        return idx == str.size();
    } catch (...) {
        return false;
    }
}

void print_render_map_help() {
    std::cout
        << "Usage:\n"
        << "  mmep-cli render-map <world_dir> --out <map.png>\n"
        << "    [--dim <minecraft:overworld>] [--jar <client.jar>]\n"
        << "    [--mod <mod.jar> ...] [--mods-dir <dir>] [--rp <pack.zip|dir> ...]\n"
        << "    [--max-dim <4096>] [--max-chunks <128>] [--no-adaptive]\n"
        << "    [--focus-chunk <cx> <cz>] [--radius-chunks <R>]\n";
}

} // namespace

int cmd_render_map(int argc, char** argv) {
    if (argc < 3) {
        print_render_map_help();
        return 1;
    }
    if (std::string_view(argv[2]) == "--help" || std::string_view(argv[2]) == "-h") {
        print_render_map_help();
        return 0;
    }

    const std::filesystem::path world_dir = io::path_from_utf8(argv[2]);
    std::filesystem::path out_path;
    std::filesystem::path client_jar;
    std::vector<std::filesystem::path> mod_jars;
    std::vector<std::filesystem::path> mod_dirs;
    std::vector<std::filesystem::path> resource_packs;
    std::string dimension_id = "minecraft:overworld";

    render::Map2DBuildOptions map_opts{};
    map_opts.max_chunks_per_axis = 128;
    map_opts.max_texture_dim = 4096;
    map_opts.fit_all_chunks_adaptive = true;

    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--out" && i + 1 < argc) {
            out_path = io::path_from_utf8(argv[++i]);
        } else if (arg == "--dim" && i + 1 < argc) {
            dimension_id = argv[++i];
        } else if (arg == "--jar" && i + 1 < argc) {
            client_jar = io::path_from_utf8(argv[++i]);
        } else if (arg == "--mod" && i + 1 < argc) {
            mod_jars.emplace_back(io::path_from_utf8(argv[++i]));
        } else if (arg == "--mods-dir" && i + 1 < argc) {
            mod_dirs.emplace_back(io::path_from_utf8(argv[++i]));
        } else if (arg == "--rp" && i + 1 < argc) {
            resource_packs.emplace_back(io::path_from_utf8(argv[++i]));
        } else if (arg == "--max-dim" && i + 1 < argc) {
            std::int32_t v = 4096;
            if (!parse_i32_map(argv[++i], v) || v < 64 || v > 16384) {
                spdlog::error("Invalid --max-dim (expected 64..16384)");
                return 1;
            }
            map_opts.max_texture_dim = v;
        } else if (arg == "--max-chunks" && i + 1 < argc) {
            std::int32_t v = 128;
            if (!parse_i32_map(argv[++i], v) || v < 1 || v > 1024) {
                spdlog::error("Invalid --max-chunks (expected 1..1024)");
                return 1;
            }
            map_opts.max_chunks_per_axis = v;
        } else if (arg == "--no-adaptive") {
            map_opts.fit_all_chunks_adaptive = false;
        } else if (arg == "--focus-chunk" && i + 2 < argc) {
            std::int32_t cx = 0;
            std::int32_t cz = 0;
            if (!parse_i32_map(argv[i + 1], cx) || !parse_i32_map(argv[i + 2], cz)) {
                spdlog::error("Invalid --focus-chunk coordinates");
                return 1;
            }
            map_opts.focus_chunk = world::ChunkPos{cx, cz};
            i += 2;
        } else if (arg == "--radius-chunks" && i + 1 < argc) {
            std::int32_t r = 0;
            if (!parse_i32_map(argv[++i], r) || r < 1 || r > 512) {
                spdlog::error("Invalid --radius-chunks (expected 1..512)");
                return 1;
            }
            map_opts.max_radius_chunks = r;
        } else if (arg == "--help" || arg == "-h") {
            print_render_map_help();
            return 0;
        } else {
            spdlog::error("Unknown or incomplete argument: {}", arg);
            print_render_map_help();
            return 1;
        }
    }

    if (out_path.empty()) {
        spdlog::error("Missing required --out <map.png>");
        print_render_map_help();
        return 1;
    }

    const auto t0 = std::chrono::steady_clock::now();

    // Always open strictly read-only so render-map never touches or locks a live world.
    world::WorldSessionOptions ws_opts{};
    ws_opts.read_only = true;
    auto session_res = world::WorldSession::open(world_dir, dimension_id, ws_opts);
    if (!session_res) {
        spdlog::error("Failed opening world: {}", session_res.error().message);
        return 1;
    }
    auto& session = *session_res.value();

    // Collect existing chunk coordinates directly from .mca headers
    std::vector<world::ChunkPos> existing_chunks;
    const auto region_files = world::list_region_files(session.dimension().region_dir);
    for (const auto& rf : region_files) {
        auto keys = world::list_region_chunks(rf.path);
        if (!keys) continue;
        for (const auto& k : keys.value()) {
            existing_chunks.push_back(world::ChunkPos{
                rf.pos.x * 32 + k.local_x,
                rf.pos.z * 32 + k.local_z,
            });
        }
    }
    if (existing_chunks.empty()) {
        spdlog::error("No chunks found in dimension '{}' ({})",
                      dimension_id,
                      io::path_to_utf8(session.dimension().region_dir));
        return 1;
    }

    // Mount optional vanilla client.jar, mods, and resource packs into AssetVfs
    assets::AssetVfs vfs;
    int order = 0;
    if (!client_jar.empty()) {
        assets::SourceDescriptor desc{"vanilla", "Vanilla", assets::SourceLayer::VanillaBase, client_jar, true, order++};
        if (auto r = vfs.add_path_source(desc); !r) {
            spdlog::warn("Failed mounting --jar: {}", r.error().message);
        }
    }
    for (const auto& mdir : mod_dirs) {
        std::error_code ec;
        if (!std::filesystem::is_directory(mdir, ec) || ec) continue;
        std::vector<std::filesystem::path> found;
        for (const auto& entry : std::filesystem::directory_iterator(mdir, ec)) {
            if (ec) break;
            std::error_code fec;
            if (entry.is_regular_file(fec) && !fec && entry.path().extension() == ".jar") {
                found.push_back(entry.path());
            }
        }
        std::sort(found.begin(), found.end());
        mod_jars.insert(mod_jars.end(), found.begin(), found.end());
    }
    for (std::size_t i = 0; i < mod_jars.size(); ++i) {
        assets::SourceDescriptor desc{
            "mod_" + std::to_string(i),
            io::path_to_utf8(mod_jars[i].filename()),
            assets::SourceLayer::Mod,
            mod_jars[i],
            true,
            order++};
        (void)vfs.add_path_source(desc);
    }
    for (std::size_t i = 0; i < resource_packs.size(); ++i) {
        assets::SourceDescriptor desc{
            "rp_" + std::to_string(i),
            io::path_to_utf8(resource_packs[i].filename()),
            assets::SourceLayer::ResourcePack,
            resource_packs[i],
            true,
            order++};
        (void)vfs.add_path_source(desc);
    }

    assets::ModelResolver models(vfs);
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);

    map_opts.nether_mode = (dimension_id == "minecraft:the_nether");
    if (!session.legacy_fml_block_ids().empty()) {
        map_opts.legacy_fml_block_ids =
            std::make_shared<std::unordered_map<std::uint16_t, std::string>>(session.legacy_fml_block_ids());
    }

    auto map_res = render::build_world_map_2d_from_regions(
        session.dimension().region_dir,
        existing_chunks,
        models,
        textures,
        biomes,
        map_opts);
    if (!map_res) {
        spdlog::error("render-map failed: {}", map_res.error().message);
        return 1;
    }
    const auto& img = map_res.value();
    if (img.empty()) {
        spdlog::error("render-map produced empty image");
        return 1;
    }

    auto wr = exporter::write_rgba_png_file(out_path, img.width, img.height, img.rgba);
    if (!wr) {
        spdlog::error("Failed writing PNG '{}': {}", io::path_to_utf8(out_path), wr.error().message);
        return 1;
    }

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    nlohmann::json report = {
        {"out", io::path_to_utf8(out_path)},
        {"dimension", dimension_id},
        {"width", img.width},
        {"height", img.height},
        {"blocks_per_pixel", img.blocks_per_pixel},
        {"chunks_rendered", img.chunks_rendered},
        {"chunks_total", img.chunks_total},
        {"min_chunk", {img.min_chunk_x, img.min_chunk_z}},
        {"max_chunk", {img.max_chunk_x, img.max_chunk_z}},
        {"min_surface_y", img.min_surface_y},
        {"max_surface_y", img.max_surface_y},
        {"elapsed_ms", elapsed_ms}
    };
    std::cout << report.dump(2) << '\n';
    return 0;
}

} // namespace mmep::cli
