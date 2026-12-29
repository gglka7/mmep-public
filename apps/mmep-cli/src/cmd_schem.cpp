// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_schem.hpp"
#include "cli_utils.hpp"
#include "mmep/export/structure_importer.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/world/clipboard.hpp"
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <charconv>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

namespace mmep::cli {
namespace {

bool parse_int(std::string_view sv, int& out) noexcept {
    const auto res = std::from_chars(sv.data(), sv.data() + sv.size(), out);
    return res.ec == std::errc{} && res.ptr == sv.data() + sv.size();
}

} // namespace

int cmd_schem_info(int argc, char** argv) {
    if (argc >= 3 && (std::string_view(argv[2]) == "--help" || std::string_view(argv[2]) == "-h")) {
        std::cout << "Usage: mmep-cli schem-info <file.schem|litematic|nbt>\n";
        return 0;
    }
    if (argc != 3 || std::string_view(argv[2]).empty()) {
        spdlog::error("Usage: mmep-cli schem-info <file.schem|litematic|nbt>");
        return 1;
    }

    const std::filesystem::path schem_path = io::path_from_utf8(argv[2]);
    auto imp = mmep::exporter::import_any_structure_file(schem_path);
    if (!imp) {
        spdlog::error("schem-info failed: {}", imp.error().message);
        return 1;
    }

    const auto& clip = imp.value().clipboard;
    nlohmann::json out = {
        {"file", io::path_to_utf8(schem_path.filename())},
        {"format", mmep::exporter::structure_format_name(imp.value().format)},
        {"format_version", imp.value().format_version},
        {"regions", imp.value().region_count},
        {"name", clip.name},
        {"author", imp.value().author},
        {"DataVersion", clip.data_version},
        {"width", clip.width},
        {"height", clip.height},
        {"length", clip.length},
        {"volume", clip.volume()},
        {"non_air_blocks", clip.non_air_count()},
        {"palette_size", clip.palette.size()},
        {"block_entities", clip.block_entities.size()},
        {"has_biomes", !clip.biomes.empty()},
        {"source_offset", {clip.source_offset.x, clip.source_offset.y, clip.source_offset.z}}
    };

    std::cout << dump_json_safe(out) << '\n';
    return 0;
}

int cmd_paste_schem(int argc, char** argv) {
    auto print_help = []() {
        std::cout
            << "Usage: mmep-cli paste-schem <world_dir> <file.schem|litematic|nbt> "
            << "--x <X> --y <Y> --z <Z> [--dimension|--dim <id>] [--rotate 0|90|180|270] "
            << "[--flip-x] [--flip-z] [--include-air] [--no-block-entities] [--paste-biomes]\n";
    };
    for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--help" || std::string_view(argv[i]) == "-h") {
            print_help();
            return 0;
        }
    }
    if (argc < 4 || std::string_view(argv[2]).empty() || std::string_view(argv[3]).empty()) {
        print_help();
        return 1;
    }

    const std::filesystem::path world_dir = io::path_from_utf8(argv[2]);
    const std::filesystem::path schem_path = io::path_from_utf8(argv[3]);
    std::string dimension = "minecraft:overworld";
    int x = 0;
    int y = 64;
    int z = 0;
    bool has_x = false;
    bool has_y = false;
    bool has_z = false;
    int rotate_deg = 0;
    bool flip_x = false;
    bool flip_z = false;
    mmep::world::PasteOptions paste_opts{};

    for (int i = 4; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto take_val = [&](std::string_view prefix) -> std::optional<std::string_view> {
            if (arg.starts_with(prefix) && arg.size() > prefix.size() && arg[prefix.size()] == '=') {
                return arg.substr(prefix.size() + 1);
            }
            if (arg == prefix && i + 1 < argc) {
                return std::string_view(argv[++i]);
            }
            return std::nullopt;
        };

        if (auto v = take_val("--x")) {
            if (!parse_int(*v, x)) {
                spdlog::error("Invalid integer for --x: '{}'", *v);
                return 1;
            }
            has_x = true;
        } else if (auto v = take_val("--y")) {
            if (!parse_int(*v, y)) {
                spdlog::error("Invalid integer for --y: '{}'", *v);
                return 1;
            }
            has_y = true;
        } else if (auto v = take_val("--z")) {
            if (!parse_int(*v, z)) {
                spdlog::error("Invalid integer for --z: '{}'", *v);
                return 1;
            }
            has_z = true;
        } else if (auto v = take_val("--rotate")) {
            if (!parse_int(*v, rotate_deg)) {
                spdlog::error("Invalid integer for --rotate: '{}'", *v);
                return 1;
            }
        } else if (auto v = take_val("--dimension")) {
            if (v->empty()) {
                spdlog::error("--dimension value cannot be empty");
                return 1;
            }
            dimension = std::string(*v);
        } else if (auto v = take_val("--dim")) {
            if (v->empty()) {
                spdlog::error("--dim value cannot be empty");
                return 1;
            }
            dimension = std::string(*v);
        } else if (arg == "--flip-x") {
            flip_x = true;
        } else if (arg == "--flip-z") {
            flip_z = true;
        } else if (arg == "--include-air") {
            paste_opts.skip_air = false;
        } else if (arg == "--no-block-entities") {
            paste_opts.include_block_entities = false;
        } else if (arg == "--paste-biomes") {
            paste_opts.paste_biomes = true;
        } else {
            spdlog::error("Unknown option or missing value for paste-schem: '{}'", arg);
            return 1;
        }
    }

    if (!has_x || !has_y || !has_z) {
        spdlog::error("paste-schem requires --x, --y, and --z anchor coordinates");
        return 1;
    }
    if (x < -world::kMinecraftPackedPosLimit || x >= world::kMinecraftPackedPosLimit ||
        z < -world::kMinecraftPackedPosLimit || z >= world::kMinecraftPackedPosLimit ||
        y < -2048 || y > 2048) {
        spdlog::error("Anchor coordinates out of safe Minecraft range (XZ in [{}, {}], Y in [-2048, 2048])",
                      -world::kMinecraftPackedPosLimit, world::kMinecraftPackedPosLimit - 1);
        return 1;
    }

    auto imp = mmep::exporter::import_any_structure_file(schem_path);
    if (!imp) {
        spdlog::error("Failed loading structure/schematic: {}", imp.error().message);
        return 1;
    }

    auto clip = std::move(imp.value().clipboard);
    if (rotate_deg != 0) {
        if (rotate_deg % 90 != 0) {
            spdlog::error("--rotate must be a multiple of 90 degrees");
            return 1;
        }
        clip.rotate_y_90(rotate_deg / 90);
    }
    if (flip_x || flip_z) {
        clip.flip(flip_x, flip_z);
    }

    mmep::world::WorldSessionOptions ws_opts{};
    ws_opts.read_only = false;
    ws_opts.create_region_backup_on_save = true;
    auto ws_res = mmep::world::WorldSession::open(world_dir, dimension, ws_opts);
    if (!ws_res) {
        spdlog::error("Failed opening world: {}", ws_res.error().message);
        return 1;
    }
    auto& ws = *ws_res.value();

    auto paste_res = mmep::world::paste_clipboard_into_session(
        ws, clip, mmep::world::BlockPos{x, y, z}, paste_opts);
    if (!paste_res) {
        spdlog::error("Paste failed: {}", paste_res.error().message);
        return 1;
    }

    auto save_res = ws.save_dirty_chunks();
    if (!save_res) {
        spdlog::error("Save failed: {}", save_res.error().message);
        return 1;
    }

    const auto& ps = paste_res.value();
    const auto& ss = save_res.value();
    nlohmann::json out = {
        {"schematic", clip.name},
        {"dimensions", {clip.width, clip.height, clip.length}},
        {"anchor", {x, y, z}},
        {"rotate_deg", rotate_deg},
        {"flip_x", flip_x},
        {"flip_z", flip_z},
        {"blocks_pasted", ps.blocks_pasted},
        {"block_entities_pasted", ps.block_entities_pasted},
        {"chunks_touched", ps.chunks_touched},
        {"chunks_skipped", ps.chunks_skipped},
        {"regions_written", ss.regions_written},
        {"chunks_written", ss.chunks_written}
    };
    std::cout << dump_json_safe(out) << '\n';
    return 0;
}

} // namespace mmep::cli
