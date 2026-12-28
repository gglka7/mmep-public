// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_bench.hpp"
#include "cmd_export.hpp"
#include "cmd_gen_world.hpp"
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
#include "mmep/world/session_lock.hpp"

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
        << "  mmep-cli inspect-nbt <path-to-dat-schem-litematic> [max_depth]\n"
        << "  mmep-cli inspect-mca <path-to-region.mca> [local_cx local_cz]\n"
        << "  mmep-cli inspect-world <path-to-world-dir>\n"
        << "  mmep-cli scan-instances [path-to-instance-dir]\n"
        << "  mmep-cli export <world_dir> --out <file.obj|glb|schem> --min X Y Z --max X Y Z [options]\n"
        << "  mmep-cli render-map <world_dir> --out <map.png> [--dim <id>] [--jar <client.jar>] [--max-dim N] [options]\n"
        << "  mmep-cli schem-info <file.schem|litematic|nbt>\n"
        << "  mmep-cli paste-schem <world_dir> <file.schem|litematic|nbt> --x X --y Y --z Z [--rotate 0|90|180|270] [--flip-x] [--flip-z] [--include-air]\n"
        << "  mmep-cli versions [--search <q>] [--snapshots] [--all] [--limit N]\n"
        << "  mmep-cli install-version <id> [--data-dir <dir>]\n"
        << "  mmep-cli modrinth-search <query> [--type mod|resourcepack|modpack] [--mc <ver>] [--loader <loader>] [--limit N]\n"
        << "  mmep-cli modrinth-download <slug-or-id> [--out-dir <dir>] [--mc <ver>] [--loader <loader>]\n"
        << "  mmep-cli install-mrpack <file.mrpack> [--out-dir <dir>]\n"
        << "  mmep-cli bench [--chunks N] [--threads T]\n"
        << "  mmep-cli gen-bench-world <out_dir> [--preset standard|debug-grid|megaworld|modern-26|april-fools|legacy-1.16|legacy-1.12|book-ban] [--chunks N] [--regions R]\n";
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

    std::cout << out.dump(2) << '\n';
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
    std::cout << j.dump(2) << '\n';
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

    std::cout << out.dump(2) << '\n';
    return 0;
}

int cmd_inspect_world(const std::filesystem::path& world_dir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(world_dir, ec) || ec) {
        spdlog::error("World directory not found: {}", mmep::io::path_to_utf8(world_dir));
        return 1;
    }

    const bool locked = mmep::world::SessionLock::is_locked(world_dir);
    const auto modern_26_region = world_dir / "dimensions" / "minecraft" / "overworld" / "region";
    const auto classic_region = world_dir / "region";
    const bool is_26_layout = std::filesystem::is_directory(modern_26_region, ec) && !ec;
    ec.clear();
    const auto active_region_dir = is_26_layout ? modern_26_region : classic_region;

    std::size_t region_count = 0;
    if (std::filesystem::is_directory(active_region_dir, ec) && !ec) {
        for (auto it = std::filesystem::directory_iterator(
                 active_region_dir, std::filesystem::directory_options::skip_permission_denied, ec);
             !ec && it != std::filesystem::directory_iterator();
             it.increment(ec)) {
            std::error_code fe_ec;
            if (it->is_regular_file(fe_ec) && !fe_ec &&
                mmep::world::parse_region_filename(it->path()).has_value()) {
                ++region_count;
            }
        }
    }

    nlohmann::json out = {
        {"world_dir", mmep::io::path_to_utf8(world_dir.filename())},
        {"session_locked", locked},
        {"layout", is_26_layout ? "java_26.1+_dimensions" : "classic_anvil"},
        {"overworld_region_files", region_count}
    };

    const auto level_dat = world_dir / "level.dat";
    ec.clear();
    if (std::filesystem::is_regular_file(level_dat, ec) && !ec) {
        if (auto nbt = mmep::nbt::read_nbt_file(level_dat)) {
            if (const auto* root = nbt.value().tag.as_compound()) {
                if (const auto* data = root->get_compound("Data")) {
                    if (const auto* name = data->get_string("LevelName")) {
                        out["level_name"] = *name;
                    }
                    if (auto dv = data->get_int("DataVersion")) {
                        out["DataVersion"] = *dv;
                    }
                    if (const auto* ver = data->get_compound("Version")) {
                        if (const auto* vn = ver->get_string("Name")) {
                            out["version_name"] = *vn;
                        }
                    }
                    if (const auto* brands = data->get_list("ServerBrands")) {
                        nlohmann::json arr = nlohmann::json::array();
                        for (const auto& b : brands->items) {
                            if (const auto* s = b.as_string()) {
                                arr.push_back(*s);
                            }
                        }
                        out["server_brands"] = std::move(arr);
                    }
                }
            }
        }
    }

    std::cout << out.dump(2) << '\n';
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
    if (argc >= 3) {
        auto res = mmep::assets::scan_instance_directory(mmep::io::path_from_utf8(argv[2]));
        if (!res) {
            spdlog::error("scan-instances failed: {}", res.error().message);
            return 1;
        }
        std::cout << instance_to_json(res.value()).dump(2) << '\n';
        return 0;
    }
    const auto found = mmep::assets::discover_local_instances();
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& inst : found) {
        arr.push_back(instance_to_json(inst));
    }
    std::cout << arr.dump(2) << '\n';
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
        std::cout << info.dump(2) << '\n';
        return 0;
    }

    const std::string_view cmd = argv[1];
    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        print_usage();
        return 0;
    }
    if (cmd == "inspect-jar" && argc >= 3) {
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
    if (cmd == "inspect-world" && argc >= 3) {
        return cmd_inspect_world(mmep::io::path_from_utf8(argv[2]));
    }
    if (cmd == "inspect-nbt" && argc >= 3) {
        std::uint32_t depth = 6;
        if (argc >= 4) {
            std::string_view sv(argv[3]);
            const auto [ptr, fec] = std::from_chars(sv.data(), sv.data() + sv.size(), depth);
            if (fec != std::errc{} || ptr != sv.data() + sv.size()) {
                spdlog::error("Invalid max_depth value: {}", sv);
                return 1;
            }
        }
        return cmd_inspect_nbt(mmep::io::path_from_utf8(argv[2]), depth);
    }
    if (cmd == "inspect-mca" && argc >= 3) {
        int cx = -1;
        int cz = -1;
        if (argc == 4 || argc > 5) {
            spdlog::error("Usage: mmep-cli inspect-mca <file.mca> [<cx> <cz>]");
            return 1;
        }
        if (argc == 5) {
            std::string_view sx(argv[3]);
            std::string_view sz(argv[4]);
            const auto [px, ecx] = std::from_chars(sx.data(), sx.data() + sx.size(), cx);
            const auto [pz, ecz] = std::from_chars(sz.data(), sz.data() + sz.size(), cz);
            if (ecx != std::errc{} || px != sx.data() + sx.size() ||
                ecz != std::errc{} || pz != sz.data() + sz.size()) {
                spdlog::error("Invalid chunk coordinates: {} {}", sx, sz);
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
