// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/world_metadata.hpp"

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace mmep::world {
namespace {

std::string to_lower_ascii_str(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string format_uuid_from_int_array(const std::vector<std::int32_t>& arr) {
    if (arr.size() < 4) {
        return {};
    }
    const auto a = static_cast<std::uint32_t>(arr[0]);
    const auto b = static_cast<std::uint32_t>(arr[1]);
    const auto c = static_cast<std::uint32_t>(arr[2]);
    const auto d = static_cast<std::uint32_t>(arr[3]);
    char buf[40];
    std::snprintf(
        buf,
        sizeof(buf),
        "%08x-%04x-%04x-%04x-%04x%08x",
        a,
        (b >> 16U) & 0xFFFFU,
        b & 0xFFFFU,
        (c >> 16U) & 0xFFFFU,
        c & 0xFFFFU,
        d);
    return buf;
}

std::string normalize_player_dimension(const nbt::NbtCompound& comp) {
    if (const auto* dim_str = comp.get_string("Dimension"); dim_str != nullptr && !dim_str->empty()) {
        if (dim_str->find(':') == std::string::npos) {
            return "minecraft:" + *dim_str;
        }
        return *dim_str;
    }
    if (auto dim_int = comp.get_int("Dimension")) {
        if (*dim_int == -1) return "minecraft:the_nether";
        if (*dim_int == 1)  return "minecraft:the_end";
        return "minecraft:overworld";
    }
    return "minecraft:overworld";
}

bool parse_player_compound(
    const nbt::NbtCompound& comp,
    WorldPlayerInfo& out,
    const std::unordered_map<std::string, std::string>& uuid_to_name) {
    const auto* pos = comp.get_list("Pos");
    if (pos == nullptr || pos->size() < 3) {
        return false;
    }
    auto read_num = [](const nbt::NbtTag& t) -> std::optional<double> {
        if (auto d = t.as_double()) return *d;
        if (auto f = t.as_float())  return static_cast<double>(*f);
        if (auto i = t.as_int())    return static_cast<double>(*i);
        return std::nullopt;
    };
    const auto px = read_num(pos->items[0]);
    const auto py = read_num(pos->items[1]);
    const auto pz = read_num(pos->items[2]);
    if (!px || !py || !pz) {
        return false;
    }
    out.x = *px;
    out.y = *py;
    out.z = *pz;

    if (const auto* rot = comp.get_list("Rotation"); rot != nullptr && rot->size() >= 2) {
        if (auto yaw = read_num(rot->items[0])) out.yaw_deg = static_cast<float>(*yaw);
        if (auto pitch = read_num(rot->items[1])) out.pitch_deg = static_cast<float>(*pitch);
    }

    out.dimension = normalize_player_dimension(comp);
    if (auto gt = comp.get_int("playerGameType")) {
        out.game_type = *gt;
    }

    if (out.uuid.empty()) {
        if (const auto* uuid_tag = comp.get("UUID")) {
            if (const auto* arr = uuid_tag->as_int_array()) {
                out.uuid = format_uuid_from_int_array(*arr);
            } else if (const auto* str = uuid_tag->as_string()) {
                out.uuid = *str;
            }
        }
    }

    // Приоритет имени: usercache.json -> bukkit.lastKnownName -> короткий UUID
    const std::string low_uuid = to_lower_ascii_str(out.uuid);
    if (!low_uuid.empty()) {
        if (auto it = uuid_to_name.find(low_uuid); it != uuid_to_name.end()) {
            out.name = it->second;
        }
    }
    if (out.name.empty()) {
        if (const auto* bukkit = comp.get_compound("bukkit")) {
            if (const auto* lkn = bukkit->get_string("lastKnownName"); lkn != nullptr && !lkn->empty()) {
                out.name = *lkn;
            }
        }
    }
    if (out.name.empty()) {
        if (out.is_singleplayer) {
            out.name = "Игрок (одиночная)";
        } else if (out.uuid.size() >= 8) {
            out.name = "Игрок " + out.uuid.substr(0, 8);
        } else {
            out.name = "Игрок";
        }
    }
    return true;
}

void load_usercache_file(
    const std::filesystem::path& path,
    std::unordered_map<std::string, std::string>& out_map) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return;
    }
    try {
        const auto j = nlohmann::json::parse(in, nullptr, false);
        if (!j.is_array()) {
            return;
        }
        for (const auto& item : j) {
            if (!item.is_object()) continue;
            if (!item.contains("uuid") || !item["uuid"].is_string()) continue;
            if (!item.contains("name") || !item["name"].is_string()) continue;
            const std::string u = to_lower_ascii_str(item["uuid"].get<std::string>());
            const std::string n = item["name"].get<std::string>();
            if (!u.empty() && !n.empty()) {
                out_map[u] = n;
            }
        }
    } catch (...) {
        // Ignore malformed usercache.json
    }
}

} // namespace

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

WorldBorderInfo read_world_border(const std::filesystem::path& world_dir) {
    WorldBorderInfo info{};
    const auto level_dat = world_dir / "level.dat";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(level_dat, ec) || ec) {
        return info;
    }
    auto parsed = nbt::read_nbt_file(level_dat);
    if (!parsed) {
        return info;
    }
    const auto* root = parsed.value().tag.as_compound();
    if (root == nullptr) {
        return info;
    }
    const auto* data = root->get_compound("Data");
    if (data == nullptr) {
        return info;
    }

    auto read_double_or_float = [](const nbt::NbtCompound& c, std::string_view key) -> std::optional<double> {
        if (const auto* t = c.get(key)) {
            if (auto d = t->as_double()) return *d;
            if (auto f = t->as_float())  return static_cast<double>(*f);
            if (auto i = t->as_int())    return static_cast<double>(*i);
            if (auto l = t->as_long())   return static_cast<double>(*l);
        }
        return std::nullopt;
    };

    // 1. Современный формат 1.21.9+ / 26.x: Data/world_border
    if (const auto* wb = data->get_compound("world_border")) {
        if (auto v = read_double_or_float(*wb, "center_x"))        { info.center_x = *v; info.present_in_level_dat = true; }
        if (auto v = read_double_or_float(*wb, "center_z"))        { info.center_z = *v; info.present_in_level_dat = true; }
        if (auto v = read_double_or_float(*wb, "size"))            { info.size = *v; info.present_in_level_dat = true; }
        if (auto v = read_double_or_float(*wb, "damage_per_block")) info.damage_per_block = *v;
        if (auto v = read_double_or_float(*wb, "safe_zone"))        info.safe_zone = *v;
        if (auto v = read_double_or_float(*wb, "warning_blocks"))   info.warning_blocks = *v;
        if (auto v = read_double_or_float(*wb, "warning_time"))     info.warning_time = *v;
    }

    // 2. Классический формат 1.8 – 1.21.8: Data/Border*
    if (!info.present_in_level_dat) {
        if (auto v = read_double_or_float(*data, "BorderCenterX"))        { info.center_x = *v; info.present_in_level_dat = true; }
        if (auto v = read_double_or_float(*data, "BorderCenterZ"))        { info.center_z = *v; info.present_in_level_dat = true; }
        if (auto v = read_double_or_float(*data, "BorderSize"))           { info.size = *v; info.present_in_level_dat = true; }
        if (auto v = read_double_or_float(*data, "BorderDamagePerBlock")) info.damage_per_block = *v;
        if (auto v = read_double_or_float(*data, "BorderSafeZone"))       info.safe_zone = *v;
        if (auto v = read_double_or_float(*data, "BorderWarningBlocks"))  info.warning_blocks = *v;
        if (auto v = read_double_or_float(*data, "BorderWarningTime"))    info.warning_time = *v;
    }

    info.center_x = std::clamp(
        info.center_x,
        static_cast<double>(-kMinecraftWorldBorderDefaultHalf),
        static_cast<double>(kMinecraftWorldBorderDefaultHalf));
    info.center_z = std::clamp(
        info.center_z,
        static_cast<double>(-kMinecraftWorldBorderDefaultHalf),
        static_cast<double>(kMinecraftWorldBorderDefaultHalf));
    info.size = std::clamp(info.size, 1.0, kMinecraftWorldBorderDefaultSize);
    return info;
}

io::Result<bool> write_world_border(
    const std::filesystem::path& world_dir,
    const WorldBorderInfo& raw_border) {
    const auto level_dat = world_dir / "level.dat";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(level_dat, ec) || ec) {
        return io::make_error("level.dat not found in " + io::path_to_utf8(world_dir));
    }

    auto parsed = nbt::read_nbt_file(level_dat);
    if (!parsed) {
        return parsed.error();
    }
    auto* root = parsed.value().tag.as_compound();
    if (root == nullptr) {
        return io::make_error("Invalid level.dat root compound");
    }
    auto* data_tag = root->get("Data");
    auto* data = (data_tag != nullptr) ? data_tag->as_compound() : nullptr;
    if (data == nullptr) {
        return io::make_error("level.dat missing Data compound");
    }

    WorldBorderInfo b = raw_border;
    b.center_x = std::clamp(
        b.center_x,
        static_cast<double>(-kMinecraftWorldBorderDefaultHalf),
        static_cast<double>(kMinecraftWorldBorderDefaultHalf));
    b.center_z = std::clamp(
        b.center_z,
        static_cast<double>(-kMinecraftWorldBorderDefaultHalf),
        static_cast<double>(kMinecraftWorldBorderDefaultHalf));
    b.size = std::clamp(b.size, 1.0, kMinecraftWorldBorderDefaultSize);
    b.damage_per_block = std::max(0.0, b.damage_per_block);
    b.safe_zone = std::max(0.0, b.safe_zone);
    b.warning_blocks = std::max(0.0, b.warning_blocks);
    b.warning_time = std::max(0.0, b.warning_time);

    // Обновляем классические поля Data/Border*
    data->set("BorderCenterX", nbt::NbtTag(b.center_x));
    data->set("BorderCenterZ", nbt::NbtTag(b.center_z));
    data->set("BorderSize", nbt::NbtTag(b.size));
    data->set("BorderSizeLerpTarget", nbt::NbtTag(b.size));
    data->set("BorderSizeLerpTime", nbt::NbtTag(static_cast<std::int64_t>(0)));
    data->set("BorderDamagePerBlock", nbt::NbtTag(b.damage_per_block));
    data->set("BorderSafeZone", nbt::NbtTag(b.safe_zone));
    data->set("BorderWarningBlocks", nbt::NbtTag(b.warning_blocks));
    data->set("BorderWarningTime", nbt::NbtTag(b.warning_time));

    // Если в мире 1.21.9+/26.x уже есть compound world_border — синхронно обновляем и его
    if (auto* wb_tag = data->get("world_border"); wb_tag != nullptr) {
        if (auto* wb = wb_tag->as_compound(); wb != nullptr) {
            wb->set("center_x", nbt::NbtTag(b.center_x));
            wb->set("center_z", nbt::NbtTag(b.center_z));
            wb->set("size", nbt::NbtTag(b.size));
            wb->set("lerp_target", nbt::NbtTag(b.size));
            wb->set("lerp_time", nbt::NbtTag(static_cast<std::int64_t>(0)));
            wb->set("damage_per_block", nbt::NbtTag(b.damage_per_block));
            wb->set("safe_zone", nbt::NbtTag(b.safe_zone));
            wb->set("warning_blocks", nbt::NbtTag(b.warning_blocks));
            wb->set("warning_time", nbt::NbtTag(b.warning_time));
        }
    }

    auto raw_nbt = nbt::serialize_nbt(parsed.value());
    if (!raw_nbt) {
        return raw_nbt.error();
    }
    auto gz = io::gzip_compress(raw_nbt.value());
    if (!gz) {
        return gz.error();
    }
    auto wr = io::write_file_atomic_durable(level_dat, gz.value());
    if (!wr) {
        return wr.error();
    }
    return true;
}

std::vector<WorldPlayerInfo> scan_world_players(const std::filesystem::path& world_dir) {
    std::vector<WorldPlayerInfo> players;
    std::error_code ec;
    if (!std::filesystem::is_directory(world_dir, ec) || ec) {
        return players;
    }

    // 1. Загружаем имена игроков из usercache.json (рядом с папкой мира на серверах Paper/Spigot/Vanilla и внутри мира)
    std::unordered_map<std::string, std::string> uuid_to_name;
    if (world_dir.has_parent_path()) {
        load_usercache_file(world_dir.parent_path() / "usercache.json", uuid_to_name);
    }
    load_usercache_file(world_dir / "usercache.json", uuid_to_name);

    std::unordered_map<std::string, std::size_t> seen_uuid_index;

    // 2. Одиночный игрок из level.dat/Data/Player
    const auto level_dat = world_dir / "level.dat";
    if (std::filesystem::is_regular_file(level_dat, ec) && !ec) {
        if (auto parsed = nbt::read_nbt_file(level_dat)) {
            if (const auto* root = parsed.value().tag.as_compound()) {
                if (const auto* data = root->get_compound("Data")) {
                    if (const auto* sp = data->get_compound("Player")) {
                        WorldPlayerInfo p{};
                        p.is_singleplayer = true;
                        if (parse_player_compound(*sp, p, uuid_to_name)) {
                            const std::string key = to_lower_ascii_str(p.uuid);
                            if (!key.empty()) {
                                seen_uuid_index[key] = players.size();
                            }
                            players.push_back(std::move(p));
                        }
                    }
                }
            }
        }
    }

    // 3. Серверные/мультиплеерные игроки из playerdata/*.dat (пропускаем *.dat_old)
    const auto pdata_dir = world_dir / "playerdata";
    if (std::filesystem::is_directory(pdata_dir, ec) && !ec) {
        constexpr std::size_t kMaxPlayersScan = 512;
        for (const auto& entry : std::filesystem::directory_iterator(pdata_dir, ec)) {
            if (ec || players.size() >= kMaxPlayersScan) {
                break;
            }
            std::error_code fec;
            if (!entry.is_regular_file(fec) || fec) {
                continue;
            }
            if (entry.path().extension() != ".dat") {
                continue;
            }
            const std::string stem = io::path_to_utf8(entry.path().stem());
            const std::string low_stem = to_lower_ascii_str(stem);
            if (seen_uuid_index.contains(low_stem)) {
                continue;
            }
            auto parsed = nbt::read_nbt_file(entry.path());
            if (!parsed) {
                continue;
            }
            const auto* root = parsed.value().tag.as_compound();
            if (root == nullptr) {
                continue;
            }
            WorldPlayerInfo p{};
            p.uuid = stem;
            p.is_singleplayer = false;
            if (!parse_player_compound(*root, p, uuid_to_name)) {
                continue;
            }
            const auto lwt = entry.last_write_time(fec);
            if (!fec) {
                const auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                    lwt - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
                p.last_modified_unix = std::chrono::duration_cast<std::chrono::seconds>(
                    sctp.time_since_epoch()).count();
            }
            const std::string final_key = to_lower_ascii_str(p.uuid);
            if (!final_key.empty() && seen_uuid_index.contains(final_key)) {
                continue;
            }
            if (!final_key.empty()) {
                seen_uuid_index[final_key] = players.size();
            }
            players.push_back(std::move(p));
        }
    }

    // Сортируем: сначала одиночный игрок, затем по имени
    std::sort(players.begin(), players.end(), [](const WorldPlayerInfo& a, const WorldPlayerInfo& b) {
        if (a.is_singleplayer != b.is_singleplayer) {
            return a.is_singleplayer;
        }
        return to_lower_ascii_str(a.name) < to_lower_ascii_str(b.name);
    });
    return players;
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
