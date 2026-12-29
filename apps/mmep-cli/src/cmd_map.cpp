// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_map.hpp"
#include "cli_utils.hpp"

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
    return s != nullptr && parse_i32_exact(s, out);
}

void print_render_map_help() {
    std::cout
        << "Usage:\n"
        << "  mmep-cli render-map <world_dir> --out <map.png>\n"
        << "    [--dim <minecraft:overworld>] [--jar <client.jar>]\n"
        << "    [--mod <mod.jar> ...] [--mods-dir <dir> ...] [--rp <pack.zip|dir> ...]\n"
        << "    [--max-dim <64..16384>] [--max-chunks <1..512>] [--no-adaptive]\n"
        << "    [--focus-chunk <cx> <cz>] [--radius-chunks <1..512>]\n";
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
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--out path cannot be empty");
                return 1;
            }
            out_path = io::path_from_utf8(v);
        } else if (arg == "--dim" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--dim value cannot be empty");
                return 1;
            }
            dimension_id = std::string(v);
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
        } else if (arg == "--max-dim" && i + 1 < argc) {
            std::int32_t v = 4096;
            if (!parse_i32_map(argv[++i], v) || v < 64 || v > 16384) {
                spdlog::error("Invalid --max-dim (expected 64..16384)");
                return 1;
            }
            map_opts.max_texture_dim = v;
        } else if (arg == "--max-chunks" && i + 1 < argc) {
            std::int32_t v = 128;
            if (!parse_i32_map(argv[++i], v) || v < 1 || v > 512) {
                spdlog::error("Invalid --max-chunks (expected 1..512)");
                return 1;
            }
            map_opts.max_chunks_per_axis = v;
        } else if (arg == "--no-adaptive") {
            map_opts.fit_all_chunks_adaptive = false;
        } else if (arg == "--focus-chunk" && i + 2 < argc) {
            std::int32_t cx = 0;
            std::int32_t cz = 0;
            constexpr std::int32_t kMaxSafeChunkCoord = world::kMinecraftPackedPosLimit / 16;
            if (!parse_i32_map(argv[i + 1], cx) || !parse_i32_map(argv[i + 2], cz) ||
                cx < -kMaxSafeChunkCoord || cx >= kMaxSafeChunkCoord ||
                cz < -kMaxSafeChunkCoord || cz >= kMaxSafeChunkCoord) {
                spdlog::error("Invalid --focus-chunk coordinates (expected in [{}, {}])",
                              -kMaxSafeChunkCoord, kMaxSafeChunkCoord - 1);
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
    if (to_lower_ascii(io::path_to_utf8(out_path.extension())) != ".png") {
        spdlog::error("render-map output file must have .png extension: {}", io::path_to_utf8(out_path));
        return 1;
    }
    if (is_path_inside_dir(out_path, world_dir)) {
        spdlog::error("Refusing to write map image inside source world directory: {}", io::path_to_utf8(out_path));
        return 1;
    }
    {
        std::error_code oec;
        if (std::filesystem::is_directory(out_path, oec) && !oec) {
            spdlog::error("render-map output path is an existing directory: {}", io::path_to_utf8(out_path));
            return 1;
        }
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
            const std::int64_t cx = static_cast<std::int64_t>(rf.pos.x) * 32LL + k.local_x;
            const std::int64_t cz = static_cast<std::int64_t>(rf.pos.z) * 32LL + k.local_z;
            if (cx < std::numeric_limits<std::int32_t>::min() || cx > std::numeric_limits<std::int32_t>::max() ||
                cz < std::numeric_limits<std::int32_t>::min() || cz > std::numeric_limits<std::int32_t>::max()) {
                continue;
            }
            existing_chunks.push_back(world::ChunkPos{
                static_cast<std::int32_t>(cx),
                static_cast<std::int32_t>(cz),
            });
        }
    }
    if (existing_chunks.empty()) {
        spdlog::error("No chunks found in dimension '{}' ({})",
                      dimension_id,
                      io::path_to_utf8(session.dimension().region_dir));
        return 1;
    }

    // Mount optional vanilla client.jar, mods-dir, explicit mods, and resource packs into AssetVfs
    assets::AssetVfs vfs;
    vfs.set_target_pack_format(infer_pack_format_from_data_version(session.world_data_version()));
    int order = 0;
    if (!client_jar.empty()) {
        assets::SourceDescriptor desc{"vanilla", "Vanilla", assets::SourceLayer::VanillaBase, client_jar, true, order++};
        if (auto r = vfs.add_path_source(desc); !r) {
            spdlog::error("Failed mounting --jar: {}", r.error().message);
            return 1;
        }
    }
    std::size_t mod_idx = 0;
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
            std::error_code fec;
            if (it->is_regular_file(fec) && !fec &&
                to_lower_ascii(io::path_to_utf8(it->path().filename())).ends_with(".jar")) {
                found.push_back(it->path());
            }
        }
        std::sort(found.begin(), found.end());
        for (const auto& jar : found) {
            assets::SourceDescriptor desc{
                "mod_" + std::to_string(mod_idx++),
                io::path_to_utf8(jar.filename()),
                assets::SourceLayer::Mod,
                jar,
                true,
                order++};
            (void)vfs.add_path_source(desc);
        }
    }
    for (const auto& jar : mod_jars) {
        assets::SourceDescriptor desc{
            "mod_" + std::to_string(mod_idx++),
            io::path_to_utf8(jar.filename()),
            assets::SourceLayer::Mod,
            jar,
            true,
            order++};
        if (auto r = vfs.add_path_source(desc); !r) {
            spdlog::error("Failed mounting --mod: {}", r.error().message);
            return 1;
        }
    }
    for (std::size_t i = 0; i < resource_packs.size(); ++i) {
        assets::SourceDescriptor desc{
            "rp_" + std::to_string(i),
            io::path_to_utf8(resource_packs[i].filename()),
            assets::SourceLayer::ResourcePack,
            resource_packs[i],
            true,
            order++};
        if (auto r = vfs.add_path_source(desc); !r) {
            spdlog::error("Failed mounting --rp: {}", r.error().message);
            return 1;
        }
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
    std::cout << dump_json_safe(report) << '\n';
    return 0;
}

} // namespace mmep::cli
