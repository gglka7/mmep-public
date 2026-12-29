// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_check_mods.hpp"
#include "cli_utils.hpp"

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/mod_adapter.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/mod_codecs/mod_codec.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mmep::cli {
namespace {

bool parse_i32(const char* s, std::int32_t& out) {
    return s != nullptr && parse_i32_exact(s, out);
}

std::string extract_namespace(std::string_view block_id) {
    const std::size_t colon = block_id.find(':');
    if (colon == std::string_view::npos || colon == 0) {
        return "minecraft";
    }
    return to_lower_ascii(block_id.substr(0, colon));
}

std::string extract_path(std::string_view block_id) {
    const std::size_t colon = block_id.find(':');
    if (colon == std::string_view::npos) {
        return to_lower_ascii(block_id);
    }
    return to_lower_ascii(block_id.substr(colon + 1));
}

bool is_builtin_rendered_block(std::string_view block_id) noexcept {
    // Fluids, barriers, and built-in entity/BER blocks rendered procedurally by MMEP mesher
    if (block_id == "minecraft:water" || block_id == "minecraft:lava" ||
        block_id == "minecraft:bubble_column" || block_id == "minecraft:barrier" ||
        block_id == "minecraft:moving_piston" || block_id == "minecraft:light" ||
        block_id == "minecraft:structure_void" || block_id == "minecraft:air" ||
        block_id == "minecraft:cave_air" || block_id == "minecraft:void_air") {
        return true;
    }
    const std::size_t colon = block_id.find(':');
    const std::string_view path = (colon == std::string_view::npos) ? block_id : block_id.substr(colon + 1);
    const bool is_vanilla = (colon == std::string_view::npos || block_id.substr(0, colon) == "minecraft");
    if (is_vanilla) {
        if (path == "chest" || path == "trapped_chest" || path == "ender_chest" ||
            path == "conduit" || path == "decorated_pot" || path == "bell" ||
            path == "end_portal" || path == "end_gateway" || path == "nether_portal" ||
            path.ends_with("_bed") || path.ends_with("_banner") || path.ends_with("_wall_banner") ||
            path.ends_with("_shulker_box") || path == "shulker_box" ||
            path.ends_with("_sign") || path.ends_with("_wall_sign") ||
            path.ends_with("_hanging_sign") || path.ends_with("_wall_hanging_sign") ||
            path.ends_with("_head") || path.ends_with("_wall_head") ||
            path.ends_with("_skull") || path.ends_with("_wall_skull")) {
            return true;
        }
    } else {
        // Namespace-aware modded signs (handled procedurally by MMEP mesher)
        if (path.ends_with("_sign") || path.ends_with("_wall_sign") ||
            path.ends_with("_hanging_sign") || path.ends_with("_wall_hanging_sign")) {
            return true;
        }
    }
    return false;
}

void print_check_mods_help() {
    std::cout
        << "Usage:\n"
        << "  mmep-cli check-mods <world_dir> [--mods-dir <dir> ...] [--mod <mod.jar> ...]\n"
        << "    [--jar <client.jar>] [--rp <pack.zip|dir> ...]\n"
        << "    [--dim <id|all>] [--max-chunks <4096>] [--min <x> <y> <z> --max <x> <y> <z>]\n"
        << "    [--include-vanilla]\n"
        << "  Scans level.dat & chunk palettes (strictly read-only) and prints a fast JSON report\n"
        << "  of missing mods and unresolved blocks.\n";
}

} // namespace

int cmd_check_mods(int argc, char** argv) {
    if (argc < 3) {
        print_check_mods_help();
        return 1;
    }
    if (std::string_view(argv[2]) == "--help" || std::string_view(argv[2]) == "-h") {
        print_check_mods_help();
        return 0;
    }

    const std::filesystem::path world_dir = io::path_from_utf8(argv[2]);
    std::filesystem::path client_jar;
    std::vector<std::filesystem::path> mod_dirs;
    std::vector<std::filesystem::path> mod_jars;
    std::vector<std::filesystem::path> resource_packs;
    std::string target_dim = "all";
    std::int32_t max_chunks = 4096; // 0 = unlimited
    bool has_box = false;
    bool has_min = false;
    bool has_max = false;
    world::BlockPos min_pos{0, -64, 0};
    world::BlockPos max_pos{0, 319, 0};
    bool include_vanilla = false;

    for (int i = 3; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_check_mods_help();
            return 0;
        } else if (arg == "--mods-dir" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--mods-dir path cannot be empty");
                return 1;
            }
            mod_dirs.emplace_back(io::path_from_utf8(v));
        } else if (arg == "--mod" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--mod path cannot be empty");
                return 1;
            }
            mod_jars.emplace_back(io::path_from_utf8(v));
        } else if (arg == "--jar" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--jar path cannot be empty");
                return 1;
            }
            client_jar = io::path_from_utf8(v);
        } else if (arg == "--rp" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--rp path cannot be empty");
                return 1;
            }
            resource_packs.emplace_back(io::path_from_utf8(v));
        } else if (arg == "--dim" && i + 1 < argc) {
            const std::string_view v(argv[++i]);
            if (v.empty()) {
                spdlog::error("--dim value cannot be empty");
                return 1;
            }
            target_dim = std::string(v);
        } else if (arg == "--max-chunks" && i + 1 < argc) {
            if (!parse_i32(argv[++i], max_chunks) || max_chunks < 0) {
                spdlog::error("Invalid --max-chunks value (must be >= 0)");
                return 1;
            }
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
        } else if (arg == "--include-vanilla") {
            include_vanilla = true;
        } else {
            spdlog::error("Unknown or incomplete option: {}", arg);
            print_check_mods_help();
            return 1;
        }
    }

    if (has_min != has_max) {
        spdlog::error("Both --min and --max must be specified together");
        return 1;
    }
    has_box = has_min && has_max;
    const std::int32_t box_x0 = has_box ? std::min(min_pos.x, max_pos.x) : 0;
    const std::int32_t box_x1 = has_box ? std::max(min_pos.x, max_pos.x) : 0;
    const std::int32_t box_y0 = has_box ? std::min(min_pos.y, max_pos.y) : 0;
    const std::int32_t box_y1 = has_box ? std::max(min_pos.y, max_pos.y) : 0;
    const std::int32_t box_z0 = has_box ? std::min(min_pos.z, max_pos.z) : 0;
    const std::int32_t box_z1 = has_box ? std::max(min_pos.z, max_pos.z) : 0;
    if (has_box &&
        (box_x0 < -world::kMinecraftPackedPosLimit || box_x1 >= world::kMinecraftPackedPosLimit ||
         box_z0 < -world::kMinecraftPackedPosLimit || box_z1 >= world::kMinecraftPackedPosLimit ||
         box_y0 < -2048 || box_y1 > 2048)) {
        spdlog::error("Box bounds out of safe Minecraft coordinate range (XZ in [{}, {}], Y in [-2048, 2048])",
                      -world::kMinecraftPackedPosLimit, world::kMinecraftPackedPosLimit - 1);
        return 1;
    }

    std::error_code ec;
    if (!std::filesystem::is_directory(world_dir, ec) || ec) {
        spdlog::error("World directory not found: {}", io::path_to_utf8(world_dir));
        return 1;
    }

    const auto t0 = std::chrono::steady_clock::now();

    // 1. Inspect world summary & dimensions first so we validate the world and configure pack_format.
    const world::WorldSummary summary = world::inspect_world_summary(world_dir);
    const auto all_dims = world::discover_dimensions(world_dir);
    if (!summary.has_level_dat && all_dims.empty()) {
        spdlog::error("Directory does not look like a Minecraft world (missing level.dat and region directories): {}",
                      io::path_to_utf8(world_dir));
        return 1;
    }

    // 2. Mount Asset VFS (Vanilla -> Mods -> ResourcePacks)
    assets::AssetVfs vfs;
    vfs.set_target_pack_format(infer_pack_format_from_data_version(summary.data_version));
    bool vanilla_jar_mounted = false;
    if (!client_jar.empty()) {
        auto r = vfs.add_path_source({"vanilla", "Vanilla", assets::SourceLayer::VanillaBase, client_jar, true, 0});
        if (!r) {
            spdlog::error("Failed mounting --jar: {}", r.error().message);
            return 1;
        }
        vanilla_jar_mounted = true;
    }

    std::size_t mounted_mod_jars = 0;
    int mod_order = 0;
    for (const auto& mdir : mod_dirs) {
        std::error_code dec;
        if (!std::filesystem::is_directory(mdir, dec) || dec) {
            spdlog::error("Mods directory not found: {}", io::path_to_utf8(mdir));
            return 1;
        }
        std::vector<std::filesystem::path> found;
        for (auto it = std::filesystem::directory_iterator(
                 mdir, std::filesystem::directory_options::skip_permission_denied, dec);
             !dec && it != std::filesystem::directory_iterator();
             it.increment(dec)) {
            std::error_code fec;
            if (!it->is_regular_file(fec) || fec) continue;
            const std::string fname = to_lower_ascii(io::path_to_utf8(it->path().filename()));
            if (fname.ends_with(".jar")) {
                found.push_back(it->path());
            }
        }
        std::sort(found.begin(), found.end());
        for (const auto& jar : found) {
            if (vfs.add_path_source(
                    {"mod_" + std::to_string(mod_order), io::path_to_utf8(jar.filename()),
                     assets::SourceLayer::Mod, jar, true, mod_order}).ok()) {
                ++mounted_mod_jars;
                ++mod_order;
            }
        }
    }
    for (const auto& jar : mod_jars) {
        auto r = vfs.add_path_source(
            {"mod_" + std::to_string(mod_order), io::path_to_utf8(jar.filename()),
             assets::SourceLayer::Mod, jar, true, mod_order});
        if (!r) {
            spdlog::error("Failed mounting --mod: {}", r.error().message);
            return 1;
        }
        ++mounted_mod_jars;
        ++mod_order;
    }

    int rp_order = 0;
    for (const auto& rp : resource_packs) {
        auto r = vfs.add_path_source(
            {"rp_" + std::to_string(rp_order), io::path_to_utf8(rp.filename()),
             assets::SourceLayer::ResourcePack, rp, true, rp_order});
        if (!r) {
            spdlog::error("Failed mounting --rp: {}", r.error().message);
            return 1;
        }
        ++rp_order;
    }

    // Collect all mounted namespaces from VFS assets/<ns>/...
    std::set<std::string> mounted_namespaces;
    for (const auto& p : vfs.list_paths("assets/", "")) {
        const std::size_t slash = p.find('/', 7);
        if (slash != std::string::npos && slash > 7) {
            mounted_namespaces.insert(to_lower_ascii(p.substr(7, slash - 7)));
        }
    }

    assets::ModelResolver models(vfs);
    assets::ModAdapterRegistry adapters;
    adapters.load_builtin_defaults();
    (void)adapters.load_from_vfs(vfs);
    const auto& codecs = mod_codecs::default_mod_codec_registry();

    // 3. Fast read-only scan of chunk palettes across selected dimension(s)
    std::vector<world::DimensionInfo> scan_dims;
    for (const auto& d : all_dims) {
        if (target_dim == "all" || d.id == target_dim) {
            scan_dims.push_back(d);
        }
    }
    if (scan_dims.empty() && target_dim != "all") {
        spdlog::error("Dimension '{}' not found in world", target_dim);
        return 1;
    }

    // Read legacy 1.12 FML block ID map using an actually present dimension
    std::unordered_map<std::uint16_t, std::string> legacy_fml_ids;
    if (!scan_dims.empty() || !all_dims.empty()) {
        const std::string& fml_dim = !scan_dims.empty() ? scan_dims.front().id : all_dims.front().id;
        world::WorldSessionOptions wopt{};
        wopt.read_only = true;
        if (auto ws = world::WorldSession::open(world_dir, fml_dim, wopt)) {
            legacy_fml_ids = ws.value()->legacy_fml_block_ids();
        }
    }

    const std::int64_t box_cx0 = has_box ? static_cast<std::int64_t>(world::block_to_chunk(box_x0)) : 0LL;
    const std::int64_t box_cx1 = has_box ? static_cast<std::int64_t>(world::block_to_chunk(box_x1)) : 0LL;
    const std::int64_t box_cz0 = has_box ? static_cast<std::int64_t>(world::block_to_chunk(box_z0)) : 0LL;
    const std::int64_t box_cz1 = has_box ? static_cast<std::int64_t>(world::block_to_chunk(box_z1)) : 0LL;

    struct BlockSeenInfo {
        std::size_t chunks_seen = 0;
        std::map<std::string, std::string> sample_props;
    };
    std::map<std::string, BlockSeenInfo> seen_blocks;

    world::BlockStateInterner b_int;
    world::BiomeInterner bm_int;
    nbt::ParseOptions nbt_opts{};
    nbt_opts.max_decompressed_bytes = 16ULL * 1024ULL * 1024ULL;
    nbt_opts.max_total_alloc_bytes = 32ULL * 1024ULL * 1024ULL;
    nbt_opts.chunk_geometry_only = true;

    std::size_t chunks_total = 0;
    std::size_t chunks_scanned = 0;
    bool truncated = false;
    nlohmann::json scanned_dims_json = nlohmann::json::array();

    for (const auto& dim : scan_dims) {
        scanned_dims_json.push_back(dim.id);
        const auto region_files = world::list_region_files(dim.region_dir);
        for (const auto& rf : region_files) {
            const std::int64_t r_cx0 = static_cast<std::int64_t>(rf.pos.x) * 32LL;
            const std::int64_t r_cx1 = r_cx0 + 31LL;
            const std::int64_t r_cz0 = static_cast<std::int64_t>(rf.pos.z) * 32LL;
            const std::int64_t r_cz1 = r_cz0 + 31LL;
            if (has_box && (r_cx1 < box_cx0 || r_cx0 > box_cx1 || r_cz1 < box_cz0 || r_cz0 > box_cz1)) {
                continue;
            }
            auto keys_res = world::list_region_chunks(rf.path);
            if (!keys_res) continue;

            std::vector<world::RegionChunkKey> matched_keys;
            for (const auto& k : keys_res.value()) {
                if (has_box) {
                    const std::int64_t cx = r_cx0 + k.local_x;
                    const std::int64_t cz = r_cz0 + k.local_z;
                    if (cx < box_cx0 || cx > box_cx1 || cz < box_cz0 || cz > box_cz1) {
                        continue;
                    }
                }
                matched_keys.push_back(k);
            }
            if (matched_keys.empty()) {
                continue;
            }
            chunks_total += matched_keys.size();

            if (max_chunks > 0 && chunks_scanned >= static_cast<std::size_t>(max_chunks)) {
                truncated = true;
                continue;
            }

            world::RegionFileReader reader;
            if (!reader.open(rf.path, rf.pos)) continue;

            for (const auto& k : matched_keys) {
                if (max_chunks > 0 && chunks_scanned >= static_cast<std::size_t>(max_chunks)) {
                    truncated = true;
                    break;
                }
                auto raw = reader.read_chunk(k.local_x, k.local_z);
                if (!raw || !raw.value().has_value()) continue;
                auto parsed = nbt::parse_nbt_raw(raw.value()->uncompressed_nbt, nbt_opts);
                if (!parsed) continue;
                auto decoded = world::decode_chunk_nbt(
                    parsed.value(),
                    b_int,
                    bm_int,
                    raw.value()->compression_id,
                    legacy_fml_ids.empty() ? nullptr : &legacy_fml_ids);
                if (!decoded) continue;

                ++chunks_scanned;
                const std::int64_t chunk_x = r_cx0 + k.local_x;
                const std::int64_t chunk_z = r_cz0 + k.local_z;
                const std::int64_t chunk_wx0 = chunk_x * 16LL;
                const std::int64_t chunk_wz0 = chunk_z * 16LL;
                const int lx_lo = has_box ? static_cast<int>(std::max<std::int64_t>(0LL, box_x0 - chunk_wx0)) : 0;
                const int lx_hi = has_box ? static_cast<int>(std::min<std::int64_t>(15LL, box_x1 - chunk_wx0)) : 15;
                const int lz_lo = has_box ? static_cast<int>(std::max<std::int64_t>(0LL, box_z0 - chunk_wz0)) : 0;
                const int lz_hi = has_box ? static_cast<int>(std::min<std::int64_t>(15LL, box_z1 - chunk_wz0)) : 15;
                if (lx_lo > lx_hi || lz_lo > lz_hi) continue;
                const bool full_xz = (!has_box || (lx_lo == 0 && lx_hi == 15 && lz_lo == 0 && lz_hi == 15));

                std::set<std::string> chunk_unique_ids;
                auto record_state = [&](world::RuntimeStateId sid) {
                    if (sid == world::kAirStateId) return;
                    const auto& st = b_int.get(sid);
                    if (st.is_air() || st.id.empty()) return;
                    if (chunk_unique_ids.insert(st.id).second) {
                        auto& info = seen_blocks[st.id];
                        ++info.chunks_seen;
                        if (info.sample_props.empty() && !st.properties.empty()) {
                            info.sample_props = st.properties;
                        }
                    }
                };

                for (const auto& [sy, sec] : decoded.value().sections) {
                    if (!sec) continue;
                    const std::int64_t sec_y0 = static_cast<std::int64_t>(sy) * 16LL;
                    const std::int64_t sec_y1 = sec_y0 + 15LL;
                    if (has_box && (sec_y1 < box_y0 || sec_y0 > box_y1)) {
                        continue;
                    }
                    const int ly_lo = has_box ? static_cast<int>(std::max<std::int64_t>(0LL, box_y0 - sec_y0)) : 0;
                    const int ly_hi = has_box ? static_cast<int>(std::min<std::int64_t>(15LL, box_y1 - sec_y0)) : 15;
                    const bool full_sec = full_xz && (!has_box || (ly_lo == 0 && ly_hi == 15));
                    if (full_sec) {
                        for (const auto sid : sec->block_palette()) {
                            record_state(sid);
                        }
                    } else {
                        for (int ly = ly_lo; ly <= ly_hi; ++ly) {
                            for (int lz = lz_lo; lz <= lz_hi; ++lz) {
                                for (int lx = lx_lo; lx <= lx_hi; ++lx) {
                                    record_state(sec->get_block(lx, ly, lz));
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // 4. Resolve each unique block ID against VFS, adapters, built-in codecs, and built-in mesher blocks
    auto is_block_resolved = [&](const std::string& block_id, const std::map<std::string, std::string>& props) -> bool {
        if (is_builtin_rendered_block(block_id) || adapters.is_hidden_technical_block(block_id)) {
            return true;
        }
        if (adapters.find_geometry_template(block_id) != nullptr) {
            return true;
        }
        if (codecs.find_codec(block_id, nullptr, nullptr, &adapters) != nullptr) {
            return true;
        }
        if (const auto colon = block_id.find(':'); colon != std::string::npos && colon > 0 && colon + 1 < block_id.size()) {
            const std::string ath_path = "assets/" + block_id.substr(0, colon) +
                                         "/athena/blockstates/" + block_id.substr(colon + 1) + ".json";
            if (vfs.exists(ath_path)) {
                return true;
            }
        }

        std::string check_id = block_id;
        std::map<std::string, std::string> check_props = props;
        if (const auto* alias = adapters.find_block_alias(block_id)) {
            check_id = alias->target_block_id;
            for (const auto& [k, v] : alias->property_overrides) {
                check_props[k] = v;
            }
        }

        const auto app = models.resolve(check_id, check_props, 0);
        if (!app.is_missing_fallback && !app.parts.empty()) {
            return true;
        }

        // When --jar is omitted, mod models inheriting minecraft:block/cube_all cannot resolve their
        // vanilla parent; treat a mod block as present if its own blockstate or block model exists in VFS.
        if (!vanilla_jar_mounted) {
            const std::string ns = extract_namespace(check_id);
            const std::string path = extract_path(check_id);
            if (ns != "minecraft" && !path.empty()) {
                if (vfs.exists("assets/" + ns + "/blockstates/" + path + ".json") ||
                    vfs.exists("assets/" + ns + "/models/block/" + path + ".json")) {
                    return true;
                }
            }
        }
        return false;
    };

    struct ModSummary {
        std::string mod_namespace;
        bool declared_in_level_dat = false;
        bool mounted_in_vfs = false;
        std::size_t total_block_ids = 0;
        std::size_t missing_block_ids = 0;
        std::size_t missing_chunks_seen = 0;
        std::vector<std::string> sample_missing_blocks;
    };

    std::map<std::string, ModSummary> mods_by_ns;
    for (const auto& raw_decl : summary.declared_mod_ids) {
        const std::string ns = to_lower_ascii(raw_decl);
        if (ns.empty() || ns == "minecraft" || ns == "vanilla" || ns == "realms" || ns == "legacy") {
            continue;
        }
        auto& ms = mods_by_ns[ns];
        ms.mod_namespace = ns;
        ms.declared_in_level_dat = true;
    }

    struct MissingBlockEntry {
        std::string block_id;
        std::string mod_namespace;
        std::size_t chunks_seen = 0;
    };
    std::vector<MissingBlockEntry> missing_blocks;
    std::size_t total_unique_blocks = 0;
    std::size_t missing_vanilla_blocks = 0;

    for (const auto& [block_id, info] : seen_blocks) {
        if (is_builtin_rendered_block(block_id) || adapters.is_hidden_technical_block(block_id)) {
            continue;
        }
        ++total_unique_blocks;
        const std::string ns = extract_namespace(block_id);
        const bool is_vanilla_ns = (ns == "minecraft" || ns == "vanilla" || ns == "realms" || ns == "legacy");
        if (!is_vanilla_ns) {
            auto& ms = mods_by_ns[ns];
            ms.mod_namespace = ns;
            ++ms.total_block_ids;
        }

        // Skip vanilla model checks when --jar was not mounted (unless --include-vanilla was explicitly requested)
        if (is_vanilla_ns && !vanilla_jar_mounted && !include_vanilla) {
            continue;
        }

        if (!is_block_resolved(block_id, info.sample_props)) {
            if (is_vanilla_ns) {
                ++missing_vanilla_blocks;
            } else {
                auto& ms = mods_by_ns[ns];
                ++ms.missing_block_ids;
                ms.missing_chunks_seen += info.chunks_seen;
                if (ms.sample_missing_blocks.size() < 10) {
                    ms.sample_missing_blocks.push_back(block_id);
                }
            }
            missing_blocks.push_back(MissingBlockEntry{block_id, ns, info.chunks_seen});
        }
    }

    std::vector<ModSummary> missing_mods_list;
    std::vector<std::string> ok_mods;
    for (auto& [ns, ms] : mods_by_ns) {
        ms.mounted_in_vfs = mounted_namespaces.contains(ns);
        if (!ms.mounted_in_vfs || ms.missing_block_ids > 0) {
            missing_mods_list.push_back(ms);
        } else {
            ok_mods.push_back(ns);
        }
    }

    std::sort(missing_mods_list.begin(), missing_mods_list.end(), [](const ModSummary& a, const ModSummary& b) {
        const bool a_dp = (a.total_block_ids == 0 && a.missing_block_ids == 0 && a.declared_in_level_dat);
        const bool b_dp = (b.total_block_ids == 0 && b.missing_block_ids == 0 && b.declared_in_level_dat);
        if (a_dp != b_dp) return !a_dp && b_dp;
        if (a.missing_block_ids != b.missing_block_ids) return a.missing_block_ids > b.missing_block_ids;
        if (a.mounted_in_vfs != b.mounted_in_vfs) return !a.mounted_in_vfs && b.mounted_in_vfs;
        if (a.total_block_ids != b.total_block_ids) return a.total_block_ids > b.total_block_ids;
        return a.mod_namespace < b.mod_namespace;
    });

    std::sort(missing_blocks.begin(), missing_blocks.end(), [](const MissingBlockEntry& a, const MissingBlockEntry& b) {
        if (a.chunks_seen != b.chunks_seen) return a.chunks_seen > b.chunks_seen;
        return a.block_id < b.block_id;
    });

    nlohmann::json missing_mods_json = nlohmann::json::array();
    std::size_t actionable_missing_mods = 0;
    for (const auto& m : missing_mods_list) {
        const char* status = "missing_mod";
        if (m.total_block_ids == 0 && m.missing_block_ids == 0 && m.declared_in_level_dat) {
            status = "datapack_or_server_only";
        } else if (m.mounted_in_vfs && m.missing_block_ids > 0) {
            status = "incomplete_assets";
            ++actionable_missing_mods;
        } else {
            ++actionable_missing_mods;
        }
        missing_mods_json.push_back({
            {"namespace", m.mod_namespace},
            {"status", status},
            {"declared_in_level_dat", m.declared_in_level_dat},
            {"mounted_in_vfs", m.mounted_in_vfs},
            {"total_block_ids", m.total_block_ids},
            {"missing_block_ids", m.missing_block_ids},
            {"sample_missing_blocks", m.sample_missing_blocks}
        });
    }

    nlohmann::json missing_blocks_json = nlohmann::json::array();
    for (const auto& mb : missing_blocks) {
        missing_blocks_json.push_back({
            {"block_id", mb.block_id},
            {"namespace", mb.mod_namespace},
            {"chunks_seen", mb.chunks_seen}
        });
    }

    std::vector<std::string> mounted_ns_vec(mounted_namespaces.begin(), mounted_namespaces.end());
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    nlohmann::json report = {
        {"world_dir", summary.folder_name},
        {"level_name", summary.level_name},
        {"mc_version", summary.mc_version_label},
        {"vanilla_jar_mounted", vanilla_jar_mounted},
        {"mounted_mod_jars", mounted_mod_jars},
        {"mounted_resource_packs", rp_order},
        {"mounted_namespaces", std::move(mounted_ns_vec)},
        {"declared_mods", summary.declared_mod_ids},
        {"scanned_dimensions", std::move(scanned_dims_json)},
        {"chunks_total", chunks_total},
        {"chunks_scanned", chunks_scanned},
        {"truncated", truncated},
        {"unique_blocks_scanned", total_unique_blocks},
        {"ok_mods", std::move(ok_mods)},
        {"missing_mods_count", actionable_missing_mods},
        {"missing_mods", std::move(missing_mods_json)},
        {"missing_vanilla_blocks_count", missing_vanilla_blocks},
        {"missing_blocks_count", missing_blocks.size()},
        {"missing_blocks", std::move(missing_blocks_json)},
        {"elapsed_ms", elapsed_ms}
    };

    std::cout << dump_json_safe(report) << '\n';
    return 0;
}

} // namespace mmep::cli
