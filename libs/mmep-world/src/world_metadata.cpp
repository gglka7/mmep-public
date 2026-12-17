// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/world_metadata.hpp"

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <sstream>

namespace mmep::world {

std::string data_version_to_mc_label(std::int32_t dv) {
    if (dv <= 0) {
        return "Неизвестно / старый формат";
    }
    if (dv >= 5000) return "26.4+ (Snapshot)";
    if (dv >= 4850) return "26.2 – 26.3";
    if (dv >= 4650) return "26.1";
    if (dv >= 4435) return "1.21.6 – 1.21.11";
    if (dv >= 4325) return "1.21.5";
    if (dv >= 4189) return "1.21.4";
    if (dv >= 4080) return "1.21.2 – 1.21.3";
    if (dv >= 3953) return "1.21 – 1.21.1";
    if (dv >= 3837) return "1.20.5 – 1.20.6";
    if (dv >= 3698) return "1.20.3 – 1.20.4";
    if (dv >= 3578) return "1.20.2";
    if (dv >= 3463) return "1.20 – 1.20.1";
    if (dv >= 3337) return "1.19.4";
    if (dv >= 3218) return "1.19.3";
    if (dv >= 3105) return "1.19 – 1.19.2";
    if (dv >= 2975) return "1.18.2";
    if (dv >= 2860) return "1.18 – 1.18.1";
    if (dv >= 2724) return "1.17.x";
    if (dv >= 2566) return "1.16.x";
    if (dv >= 2225) return "1.15.x";
    if (dv >= 1952) return "1.14.x";
    if (dv >= 1519) return "1.13.x";
    if (dv >= 1139) return "1.12.x";
    if (dv >= 819)  return "1.11.x";
    if (dv >= 510)  return "1.10.x";
    if (dv >= 169)  return "1.9.x";
    return "1.2 – 1.8.9 (Anvil)";
}

WorldSummary inspect_world_summary(
    const std::filesystem::path& world_dir,
    std::string_view active_dimension_id,
    std::size_t known_chunk_count) {
    WorldSummary s{};
    s.folder_name = io::path_to_utf8(world_dir.filename());
    s.chunk_count = known_chunk_count;

    std::error_code ec;
    const auto dims = discover_dimensions(world_dir);
    s.dimension_count = dims.size();

    // Подсчёт .mca файлов активного измерения и общего размера папки мира на диске
    for (const auto& d : dims) {
        if (d.id == active_dimension_id || (active_dimension_id.empty() && d.id == "minecraft:overworld")) {
            if (std::filesystem::is_directory(d.region_dir, ec) && !ec) {
                for (const auto& entry : std::filesystem::directory_iterator(d.region_dir, ec)) {
                    if (ec) {
                        break;
                    }
                    if (entry.is_regular_file(ec) && !ec && entry.path().extension() == ".mca") {
                        ++s.region_file_count;
                    }
                }
            }
            break;
        }
    }

    // Ограниченный быстрый проход по размеру файлов мира (без проваливания в симлинки)
    std::size_t visited_files = 0;
    constexpr std::size_t kMaxWalkFiles = 8192;
    if (std::filesystem::is_directory(world_dir, ec) && !ec) {
        for (auto it = std::filesystem::recursive_directory_iterator(
                 world_dir, std::filesystem::directory_options::skip_permission_denied, ec);
             !ec && it != std::filesystem::recursive_directory_iterator();
             it.increment(ec)) {
            if (++visited_files > kMaxWalkFiles) {
                break;
            }
            std::error_code fec;
            if (it->is_regular_file(fec) && !fec) {
                const auto fsz = it->file_size(fec);
                if (!fec) {
                    s.disk_size_bytes += fsz;
                }
            }
        }
    }

    const auto level_dat = world_dir / "level.dat";
    if (std::filesystem::is_regular_file(level_dat, ec) && !ec) {
        s.has_level_dat = true;
        if (auto parsed = nbt::read_nbt_file(level_dat)) {
            if (const auto* root = parsed.value().tag.as_compound()) {
                if (const auto* data = root->get_compound("Data")) {
                    s.data_version = data->get_int("DataVersion").value_or(0);
                    if (s.data_version == 0 && data->get_int("version").value_or(0) == 19133) {
                        s.mc_version_label = "1.2 – 1.8.9 (Anvil)";
                    }
                    if (const auto* lv = data->get_string("LevelName")) {
                        s.level_name = *lv;
                    }
                    if (const auto* ver_comp = data->get_compound("Version")) {
                        if (const auto* vname = ver_comp->get_string("Name"); vname != nullptr && !vname->empty()) {
                            s.mc_version_label = *vname;
                        }
                    }
                    if (auto gt = data->get_int("GameType")) {
                        switch (*gt) {
                            case 0: s.game_type_label = "Выживание"; break;
                            case 1: s.game_type_label = "Творческий"; break;
                            case 2: s.game_type_label = "Приключение"; break;
                            case 3: s.game_type_label = "Наблюдатель"; break;
                            default: s.game_type_label = "Режим " + std::to_string(*gt); break;
                        }
                    }
                    if (auto hc = data->get_byte("hardcore")) {
                        s.hardcore = (*hc != 0);
                    }
                    if (auto ac = data->get_byte("allowCommands")) {
                        s.allow_commands = (*ac != 0);
                    }
                    if (auto lp = data->get_long("LastPlayed")) {
                        s.last_played_ms = *lp;
                    }
                }
            }
        }
    }

    if (s.mc_version_label.empty()) {
        s.mc_version_label = data_version_to_mc_label(s.data_version);
    }
    if (s.level_name.empty()) {
        s.level_name = s.folder_name;
    }
    return s;
}

io::Result<std::string> serialize_mmep_metadata(const MmepProjectMetadata& meta) {
    try {
        nlohmann::json j = nlohmann::json::object();
        j["format"] = "mmep_project";
        j["format_version"] = meta.format_version;
        j["mmep_version"] = meta.mmep_version;
        j["world_name"] = meta.world_name;
        j["world_path"] = meta.world_path;
        j["dimension_id"] = meta.dimension_id;
        j["data_version"] = meta.data_version;
        j["created_unix"] = meta.created_unix;
        j["updated_unix"] = meta.updated_unix;
        j["total_edits"] = meta.total_edits;
        j["safe_copy_mode"] = meta.safe_copy_mode;

        nlohmann::json mods = nlohmann::json::array();
        for (const auto& m : meta.local_mods) {
            mods.push_back({{"path", m.path}, {"enabled", m.enabled}});
        }
        j["local_mods"] = std::move(mods);

        nlohmann::json rps = nlohmann::json::array();
        for (const auto& rp : meta.local_resource_packs) {
            rps.push_back({{"path", rp.path}, {"enabled", rp.enabled}});
        }
        j["local_resource_packs"] = std::move(rps);

        nlohmann::json hist = nlohmann::json::array();
        const std::size_t start_idx =
            (meta.history.size() > 500) ? (meta.history.size() - 500) : 0;
        for (std::size_t i = start_idx; i < meta.history.size(); ++i) {
            const auto& h = meta.history[i];
            hist.push_back({
                {"timestamp_unix", h.timestamp_unix},
                {"action", h.action},
                {"detail", h.detail},
                {"layer_name", h.layer_name},
                {"blocks_changed", h.blocks_changed},
                {"chunks_touched", h.chunks_touched},
            });
        }
        j["history"] = std::move(hist);
        return j.dump(2);
    } catch (const std::exception& e) {
        return io::make_error(std::string("Failed serializing .mmep metadata: ") + e.what());
    }
}

io::Result<MmepProjectMetadata> parse_mmep_metadata(std::string_view json_text) {
    try {
        nlohmann::json j = nlohmann::json::parse(json_text);
        if (!j.is_object()) {
            return io::make_error("Invalid .mmep project JSON root");
        }
        MmepProjectMetadata meta{};
        meta.format_version = j.value("format_version", 1);
        meta.mmep_version = j.value("mmep_version", std::string("0.0.1"));
        meta.world_name = j.value("world_name", std::string{});
        meta.world_path = j.value("world_path", std::string{});
        meta.dimension_id = j.value("dimension_id", std::string("minecraft:overworld"));
        meta.data_version = j.value("data_version", 0);
        meta.created_unix = j.value("created_unix", std::int64_t{0});
        meta.updated_unix = j.value("updated_unix", std::int64_t{0});
        meta.total_edits = j.value("total_edits", std::uint64_t{0});
        meta.safe_copy_mode = j.value("safe_copy_mode", true);

        auto read_assets = [&](const char* key, std::vector<MmepLocalAssetEntry>& dst) {
            if (!j.contains(key) || !j[key].is_array()) {
                return;
            }
            for (const auto& item : j[key]) {
                if (!item.is_object() || !item.contains("path") || !item["path"].is_string()) {
                    continue;
                }
                MmepLocalAssetEntry e{};
                e.path = item["path"].get<std::string>();
                e.enabled = item.value("enabled", true);
                if (!e.path.empty()) {
                    dst.push_back(std::move(e));
                }
            }
        };
        read_assets("local_mods", meta.local_mods);
        read_assets("local_resource_packs", meta.local_resource_packs);

        if (j.contains("history") && j["history"].is_array()) {
            for (const auto& item : j["history"]) {
                if (!item.is_object()) {
                    continue;
                }
                WorldHistoryEntry h{};
                h.timestamp_unix = item.value("timestamp_unix", std::int64_t{0});
                h.action = item.value("action", std::string{});
                h.detail = item.value("detail", std::string{});
                h.layer_name = item.value("layer_name", std::string{});
                h.blocks_changed = item.value("blocks_changed", std::size_t{0});
                h.chunks_touched = item.value("chunks_touched", std::size_t{0});
                meta.history.push_back(std::move(h));
            }
        }
        return meta;
    } catch (const std::exception& e) {
        return io::make_error(std::string("Failed parsing .mmep metadata: ") + e.what());
    }
}

io::Result<bool> save_mmep_project_file(
    const std::filesystem::path& mmep_path,
    const MmepProjectMetadata& meta) {
    auto serialized = serialize_mmep_metadata(meta);
    if (!serialized) {
        return serialized.error();
    }
    std::error_code ec;
    if (mmep_path.has_parent_path()) {
        std::filesystem::create_directories(mmep_path.parent_path(), ec);
    }
    const std::span<const std::uint8_t> bytes(
        reinterpret_cast<const std::uint8_t*>(serialized.value().data()),
        serialized.value().size());
    auto wr = io::write_file_atomic_durable(mmep_path, bytes);
    if (!wr) {
        return wr.error();
    }
    return true;
}

io::Result<MmepProjectMetadata> load_mmep_project_file(
    const std::filesystem::path& mmep_path) {
    std::ifstream in(mmep_path, std::ios::binary);
    if (!in) {
        return io::make_error("Cannot open .mmep file: " + io::path_to_utf8(mmep_path));
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return parse_mmep_metadata(ss.str());
}

} // namespace mmep::world
