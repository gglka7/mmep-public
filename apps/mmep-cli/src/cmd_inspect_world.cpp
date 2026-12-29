// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_inspect_world.hpp"
#include "cli_utils.hpp"

#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/session_lock.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

namespace mmep::cli {
namespace {

std::string_view account_kind_name(world::PlayerAccountKind kind) noexcept {
    switch (kind) {
        case world::PlayerAccountKind::Singleplayer: return "singleplayer";
        case world::PlayerAccountKind::Online:       return "online";
        case world::PlayerAccountKind::Offline:      return "offline";
        case world::PlayerAccountKind::Bedrock:      return "bedrock";
        case world::PlayerAccountKind::Unknown:      return "unknown";
    }
    return "unknown";
}

} // namespace

int cmd_inspect_world(const std::filesystem::path& world_dir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(world_dir, ec) || ec) {
        spdlog::error("World directory not found: {}", io::path_to_utf8(world_dir));
        return 1;
    }

    const bool locked = world::SessionLock::is_locked(world_dir);
    const auto modern_26_region = world_dir / "dimensions" / "minecraft" / "overworld" / "region";
    const bool is_26_layout = std::filesystem::is_directory(modern_26_region, ec) && !ec;
    ec.clear();

    // 1. Discover all dimensions (classic + 26.1+ + modded dimensions/<ns>/<name>)
    const auto dims = world::discover_dimensions(world_dir);
    std::size_t overworld_region_count = 0;
    nlohmann::json dims_json = nlohmann::json::array();
    for (const auto& d : dims) {
        const auto rfiles = world::list_region_files(d.region_dir);
        if (d.id == "minecraft:overworld") {
            overworld_region_count = rfiles.size();
        }
        std::error_code dec;
        const bool has_entities = !d.entities_dir.empty() && std::filesystem::is_directory(d.entities_dir, dec) && !dec;
        dec.clear();
        const bool has_poi = !d.poi_dir.empty() && std::filesystem::is_directory(d.poi_dir, dec) && !dec;
        dims_json.push_back({
            {"id", d.id},
            {"region_files", rfiles.size()},
            {"has_entities", has_entities},
            {"has_poi", has_poi}
        });
    }

    // 2. Summary & declared mods (strictly read-only)
    const world::WorldSummary summary = world::inspect_world_summary(world_dir);

    // 3. World Border (supports classic Border* and 1.21.9+/26.x world_border)
    const world::WorldBorderInfo wb = world::read_world_border(world_dir);
    nlohmann::json wb_json = {
        {"present_in_level_dat", wb.present_in_level_dat},
        {"center_x", wb.center_x},
        {"center_z", wb.center_z},
        {"size", wb.size},
        {"min_x", wb.min_x()},
        {"max_x", wb.max_x()},
        {"min_z", wb.min_z()},
        {"max_z", wb.max_z()},
        {"damage_per_block", wb.damage_per_block},
        {"safe_zone", wb.safe_zone},
        {"warning_blocks", wb.warning_blocks},
        {"warning_time", wb.warning_time}
    };

    // 4. Players with offline/online/singleplayer deduplication (strictly read-only)
    const bool server_world = world::is_server_world(world_dir);
    std::size_t playerdata_files_count = 0;
    for (const auto& pdir : {world_dir / "players" / "data", world_dir / "playerdata", world_dir / "players"}) {
        std::error_code pec;
        if (!std::filesystem::is_directory(pdir, pec) || pec) continue;
        for (auto it = std::filesystem::directory_iterator(
                 pdir, std::filesystem::directory_options::skip_permission_denied, pec);
             !pec && it != std::filesystem::directory_iterator();
             it.increment(pec)) {
            std::error_code fec;
            if (it->is_regular_file(fec) && !fec &&
                to_lower_ascii(io::path_to_utf8(it->path().extension())) == ".dat") {
                ++playerdata_files_count;
            }
        }
    }
    auto players = world::scan_world_players(world_dir);

    nlohmann::json players_json = nlohmann::json::array();
    for (const auto& p : players) {
        players_json.push_back({
            {"uuid", p.uuid},
            {"name", p.name},
            {"name_resolved", p.name_resolved},
            {"account_kind", std::string(account_kind_name(p.account_kind))},
            {"uuid_version", p.uuid_version},
            {"is_singleplayer", p.is_singleplayer},
            {"dimension", p.dimension},
            {"pos", {p.x, p.y, p.z}},
            {"game_type", p.game_type},
            {"last_modified_unix", p.last_modified_unix}
        });
    }

    nlohmann::json out = {
        {"world_dir", summary.folder_name},
        {"session_locked", locked},
        {"layout", is_26_layout ? "java_26.1+_dimensions" : "classic_anvil"},
        {"is_server_world", server_world},
        {"overworld_region_files", overworld_region_count},
        {"level_name", summary.level_name},
        {"mc_version", summary.mc_version_label},
        {"game_type", summary.game_type_label},
        {"hardcore", summary.hardcore},
        {"allow_commands", summary.allow_commands},
        {"has_level_dat", summary.has_level_dat},
        {"disk_size_bytes", summary.disk_size_bytes},
        {"last_played_ms", summary.last_played_ms},
        {"dimensions", std::move(dims_json)},
        {"world_border", std::move(wb_json)},
        {"declared_mods", summary.declared_mod_ids},
        {"playerdata_files_count", playerdata_files_count},
        {"players_count", players.size()},
        {"players", std::move(players_json)}
    };

    const auto level_dat = world_dir / "level.dat";
    ec.clear();
    if (std::filesystem::is_regular_file(level_dat, ec) && !ec) {
        if (auto nbt = nbt::read_nbt_file(level_dat)) {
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

    std::cout << dump_json_safe(out) << '\n';
    return 0;
}

} // namespace mmep::cli
