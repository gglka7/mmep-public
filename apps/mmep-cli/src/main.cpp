// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cli_utils.hpp"
#include "cmd_bench.hpp"
#include "cmd_check_mods.hpp"
#include "cmd_export.hpp"
#include "cmd_gen_world.hpp"
#include "cmd_inspect_mod.hpp"
#include "cmd_inspect_world.hpp"
#include "cmd_map.hpp"
#include "cmd_modrinth.hpp"
#include "cmd_schem.hpp"
#include "cmd_versions.hpp"
#include "mmep/assets/instance_scanner.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/jar_classifier.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/region_file.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

void print_usage() {
    std::cout
        << "MMEP CLI v0.0.1\n"
        << "Usage:\n"
        << "  mmep-cli version\n"
        << "  mmep-cli inspect-jar <path-to-jar-or-zip>\n"
        << "  mmep-cli inspect-mod <mod.jar|dir> [--filter <substr>] [--limit N] [--json]\n"
        << "  mmep-cli inspect-nbt <path-to-dat-schem-litematic> [max_depth]\n"
        << "  mmep-cli inspect-mca <path-to-region.mca> [local_cx local_cz]\n"
        << "  mmep-cli inspect-world <path-to-world-dir>\n"
        << "  mmep-cli check-mods <world_dir> [--mods-dir <dir> ...] [--mod <mod.jar> ...] [--jar <client.jar>] [options]\n"
        << "  mmep-cli scan-instances [path-to-instance-dir]\n"
        << "  mmep-cli export <world_dir> --out <file.obj|glb|schem> --min X Y Z --max X Y Z [options]\n"
        << "  mmep-cli render-map <world_dir> --out <map.png> [--dim <id>] [--jar <client.jar>] [--max-dim N] [options]\n"
        << "  mmep-cli schem-info <file.schem|litematic|nbt>\n"
        << "  mmep-cli paste-schem <world_dir> <file.schem|litematic|nbt> --x X --y Y --z Z [--dimension|--dim <id>] [--rotate 0|90|180|270] [--flip-x] [--flip-z] [--include-air] [--no-block-entities] [--paste-biomes]\n"
        << "  mmep-cli versions [--search <q>] [--snapshots] [--all] [--limit N]\n"
        << "  mmep-cli install-version <id> [--data-dir <dir>]\n"
        << "  mmep-cli modrinth-search <query> [--type mod|resourcepack|modpack|any] [--mc <ver>] [--loader <loader>] [--limit N]\n"
        << "  mmep-cli modrinth-download <slug-or-id> [--out-dir <dir>] [--mc <ver>] [--loader <loader>]\n"
        << "  mmep-cli install-mrpack <file.mrpack> [--out-dir <dir>]\n"
        << "  mmep-cli bench [--chunks N] [--threads T]\n"
        << "  mmep-cli gen-bench-world <out_dir> [--preset standard|debug-grid|megaworld|modern-26|april-fools|legacy-1.16|legacy-1.12|book-ban] [--chunks N] [--regions R] [--seed S]\n";
}

int cmd_inspect_jar(const std::filesystem::path& path) {
    auto inspection = mmep::io::inspect_jar_file(path);
    if (!inspection) {
        spdlog::error("inspect-jar failed: {}", inspection.error().message);
        return 1;
    }
    auto sha1 = mmep::io::sha1_file_hex(path);
    auto sha512 = mmep::io::sha512_file_hex(path);

    const auto& info = inspection.value();
    nlohmann::json out = {
        {"path", mmep::io::path_to_utf8(path.filename())},
        {"kind", mmep::io::jar_kind_to_string(info.kind)},
        {"entry_count", info.entry_count},
        {"has_client_assets", info.has_client_assets},
        {"has_legacy_terrain_atlas", info.has_legacy_terrain_atlas},
        {"has_mojang_license_file", info.has_mojang_license_file},
        {"has_pack_mcmeta", info.has_pack_mcmeta}
    };
    if (info.minecraft_version) out["minecraft_version"] = *info.minecraft_version;
    if (info.world_version)     out["world_version"] = *info.world_version;
    if (info.series_id)         out["series_id"] = *info.series_id;
    if (info.mod_id)            out["mod_id"] = *info.mod_id;
    if (info.display_name)      out["display_name"] = *info.display_name;
    if (info.mod_version)       out["mod_version"] = *info.mod_version;
    if (sha1)                   out["sha1"] = sha1.value();
    if (sha512)                 out["sha512"] = sha512.value();

    std::cout << mmep::cli::dump_json_safe(out) << '\n';
    return 0;
}

int cmd_inspect_nbt(const std::filesystem::path& path, std::uint32_t max_depth) {
    mmep::nbt::CompressionKind comp = mmep::nbt::CompressionKind::Uncompressed;
    auto parsed = mmep::nbt::read_nbt_file(path, &comp);
    if (!parsed) {
        spdlog::error("inspect-nbt failed: {}", parsed.error().message);
        return 1;
    }
    auto json_str = mmep::nbt::summarize_to_json(parsed.value(), max_depth);
    if (!json_str) {
        spdlog::error("summarize failed: {}", json_str.error().message);
        return 1;
    }
    auto j = nlohmann::json::parse(json_str.value(), nullptr, false);
    if (!j.is_object()) {
        spdlog::error("inspect-nbt failed: invalid JSON summary");
        return 1;
    }
    j["file"] = mmep::io::path_to_utf8(path.filename());
    j["compression"] = mmep::nbt::compression_kind_name(comp);
    std::cout << mmep::cli::dump_json_safe(j) << '\n';
    return 0;
}

int cmd_inspect_mca(const std::filesystem::path& path, int target_cx, int target_cz) {
    const auto rpos = mmep::world::parse_region_filename(path).value_or(mmep::world::RegionPos{0, 0});
    auto keys = mmep::world::list_region_chunks(path);
    if (!keys) {
        spdlog::error("inspect-mca failed: {}", keys.error().message);
        return 1;
    }

    nlohmann::json out = {
        {"file", mmep::io::path_to_utf8(path.filename())},
        {"region_x", rpos.x},
        {"region_z", rpos.z},
        {"present_chunks", keys.value().size()}
    };

    int cx = target_cx;
    int cz = target_cz;
    if ((cx < 0 || cz < 0) && !keys.value().empty()) {
        cx = keys.value().front().local_x;
        cz = keys.value().front().local_z;
    }

    if (cx >= 0 && cz >= 0) {
        auto raw = mmep::world::read_region_chunk(path, rpos, cx, cz);
        if (!raw) {
            out["sample_error"] = raw.error().message;
        } else if (raw.value().has_value()) {
            const auto& payload = *raw.value();
            auto parsed = mmep::nbt::parse_nbt_raw(payload.uncompressed_nbt);
            if (!parsed) {
                out["sample_error"] = parsed.error().message;
            } else {
                mmep::world::BlockStateInterner b_int;
                mmep::world::BiomeInterner bm_int;
                auto chunk = mmep::world::decode_chunk_nbt(
                    parsed.value(), b_int, bm_int, payload.compression_id);
                if (!chunk) {
                    out["sample_error"] = chunk.error().message;
                } else {
                    const auto& c = chunk.value();
                    out["sample_chunk"] = {
                        {"local_x", cx},
                        {"local_z", cz},
                        {"world_x", c.pos.x},
                        {"world_z", c.pos.z},
                        {"DataVersion", c.data_version},
                        {"compression_id", c.source_compression_id},
                        {"sections", c.sections.size()},
                        {"block_entities", c.block_entities.size()},
                        {"unique_block_states", b_int.size()},
                        {"unique_biomes", bm_int.size()},
                        {"palette_schema", c.palette_schema == mmep::world::PaletteSchema::ModernIdProperties ? "26.3+_id" : "legacy_Name"},
                        {"biome_resolution", c.default_biome_resolution == mmep::world::BiomeResolution::PerBlock16x16x16 ? "1x1x1" : "4x4x4"},
                        {"read_only_warning", c.read_only_warning},
                        {"approx_ram_bytes", c.approximate_memory_bytes()}
                    };
                }
            }
        }
    }

    std::cout << mmep::cli::dump_json_safe(out) << '\n';
    return 0;
}

nlohmann::json instance_to_json(const mmep::assets::DiscoveredInstance& inst) {
    nlohmann::json j = {
        {"launcher", mmep::assets::launcher_kind_name(inst.launcher)},
        {"name", inst.name},
        {"mods_count", inst.mods.size()},
        {"resource_packs_count", inst.resource_packs.size()},
        {"worlds_count", inst.worlds.size()}
    };
    if (inst.minecraft_version) j["minecraft_version"] = *inst.minecraft_version;
    if (inst.mod_loader)        j["mod_loader"] = *inst.mod_loader;
    j["has_vanilla_jar"] = inst.vanilla_client_jar.has_value();
    return j;
}

int cmd_scan_instances(int argc, char** argv) {
    for (int i = 2; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--help" || a == "-h") {
            std::cout << "Usage: mmep-cli scan-instances [path-to-instance-dir]\n";
            return 0;
        }
    }
    if (argc > 3) {
        spdlog::error("Usage: mmep-cli scan-instances [path-to-instance-dir]");
        return 1;
    }
    if (argc == 3) {
        if (std::string_view(argv[2]).empty()) {
            spdlog::error("scan-instances path cannot be empty");
            return 1;
        }
        auto res = mmep::assets::scan_instance_directory(mmep::io::path_from_utf8(argv[2]));
        if (!res) {
            spdlog::error("scan-instances failed: {}", res.error().message);
            return 1;
        }
        std::cout << mmep::cli::dump_json_safe(instance_to_json(res.value())) << '\n';
        return 0;
    }
    const auto found = mmep::assets::discover_local_instances();
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& inst : found) {
        arr.push_back(instance_to_json(inst));
    }
    std::cout << mmep::cli::dump_json_safe(arr) << '\n';
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
    mmep::io::init_console_utf8();
    const std::vector<std::string> utf8_args = mmep::io::get_cli_args_utf8(argc, argv);
    std::vector<char*> utf8_argv;
    utf8_argv.reserve(utf8_args.size() + 1);
    for (const auto& s : utf8_args) {
        utf8_argv.push_back(const_cast<char*>(s.c_str()));
    }
    utf8_argv.push_back(nullptr);
    argc = static_cast<int>(utf8_args.size());
    argv = utf8_argv.data();

    if (argc <= 1 || std::string_view(argv[1]) == "version") {
        nlohmann::json info = {
            {"name", "MMEP"},
            {"version", "0.0.1"},
            {"io_backends", "libdeflate + lz4 + miniz"},
            {"nbt_ready", true},
            {"world_tier1_ready", true}
        };
        std::cout << mmep::cli::dump_json_safe(info) << '\n';
        return 0;
    }

    const std::string_view cmd = argv[1];
    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        print_usage();
        return 0;
    }
    if (cmd == "inspect-mod") {
        return mmep::cli::cmd_inspect_mod(argc, argv);
    }
    if (cmd == "inspect-jar") {
        if (argc >= 3 && (std::string_view(argv[2]) == "--help" || std::string_view(argv[2]) == "-h")) {
            std::cout << "Usage: mmep-cli inspect-jar <path-to-jar-or-zip>\n";
            return 0;
        }
        if (argc != 3 || std::string_view(argv[2]).empty()) {
            spdlog::error("Usage: mmep-cli inspect-jar <path-to-jar-or-zip>");
            return 1;
        }
        return cmd_inspect_jar(mmep::io::path_from_utf8(argv[2]));
    }
    if (cmd == "versions") {
        return mmep::cli::cmd_versions(argc, argv);
    }
    if (cmd == "install-version") {
        return mmep::cli::cmd_install_version(argc, argv);
    }
    if (cmd == "modrinth-search") {
        return mmep::cli::cmd_modrinth_search(argc, argv);
    }
    if (cmd == "modrinth-download") {
        return mmep::cli::cmd_modrinth_download(argc, argv);
    }
    if (cmd == "install-mrpack") {
        return mmep::cli::cmd_install_mrpack(argc, argv);
    }
    if (cmd == "bench") {
        return mmep::cli::cmd_bench(argc, argv);
    }
    if (cmd == "gen-bench-world") {
        return mmep::cli::cmd_gen_bench_world(argc, argv);
    }
    if (cmd == "export") {
        return mmep::cli::cmd_export(argc, argv);
    }
    if (cmd == "check-mods") {
        return mmep::cli::cmd_check_mods(argc, argv);
    }
    if (cmd == "render-map") {
        return mmep::cli::cmd_render_map(argc, argv);
    }
    if (cmd == "schem-info") {
        return mmep::cli::cmd_schem_info(argc, argv);
    }
    if (cmd == "paste-schem") {
        return mmep::cli::cmd_paste_schem(argc, argv);
    }
    if (cmd == "scan-instances") {
        return cmd_scan_instances(argc, argv);
    }
    if (cmd == "inspect-world") {
        if (argc >= 3 && (std::string_view(argv[2]) == "--help" || std::string_view(argv[2]) == "-h")) {
            std::cout << "Usage: mmep-cli inspect-world <path-to-world-dir>\n";
            return 0;
        }
        if (argc != 3 || std::string_view(argv[2]).empty()) {
            spdlog::error("Usage: mmep-cli inspect-world <path-to-world-dir>");
            return 1;
        }
        return mmep::cli::cmd_inspect_world(mmep::io::path_from_utf8(argv[2]));
    }
    if (cmd == "inspect-nbt") {
        if (argc >= 3 && (std::string_view(argv[2]) == "--help" || std::string_view(argv[2]) == "-h")) {
            std::cout << "Usage: mmep-cli inspect-nbt <path-to-dat-schem-litematic> [max_depth]\n";
            return 0;
        }
        if (argc < 3 || argc > 4 || std::string_view(argv[2]).empty()) {
            spdlog::error("Usage: mmep-cli inspect-nbt <path-to-dat-schem-litematic> [max_depth]");
            return 1;
        }
        std::uint32_t depth = 6;
        if (argc == 4) {
            if (!mmep::cli::parse_u32_exact(argv[3], depth) || depth > 512U) {
                spdlog::error("Invalid max_depth value (expected 0..512): {}", argv[3]);
                return 1;
            }
        }
        return cmd_inspect_nbt(mmep::io::path_from_utf8(argv[2]), depth);
    }
    if (cmd == "inspect-mca") {
        if (argc >= 3 && (std::string_view(argv[2]) == "--help" || std::string_view(argv[2]) == "-h")) {
            std::cout << "Usage: mmep-cli inspect-mca <file.mca> [<local_cx 0..31> <local_cz 0..31>]\n";
            return 0;
        }
        if (argc < 3 || argc == 4 || argc > 5 || std::string_view(argv[2]).empty()) {
            spdlog::error("Usage: mmep-cli inspect-mca <file.mca> [<local_cx 0..31> <local_cz 0..31>]");
            return 1;
        }
        std::int32_t cx = -1;
        std::int32_t cz = -1;
        if (argc == 5) {
            if (!mmep::cli::parse_i32_exact(argv[3], cx) || !mmep::cli::parse_i32_exact(argv[4], cz) ||
                cx < 0 || cx >= 32 || cz < 0 || cz >= 32) {
                spdlog::error("Invalid local chunk coordinates (expected 0..31): {} {}", argv[3], argv[4]);
                return 1;
            }
        }
        return cmd_inspect_mca(mmep::io::path_from_utf8(argv[2]), cx, cz);
    }

    print_usage();
    return 1;
    } catch (const std::exception& e) {
        spdlog::error("Unhandled CLI exception: {}", e.what());
        return 1;
    } catch (...) {
        spdlog::error("Unknown unhandled CLI exception");
        return 1;
    }
}
