// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/world_metadata.hpp"
#include "mmep/world/session_lock.hpp"

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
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

std::string normalize_uuid_key(std::string_view s) {
    std::string out;
    out.reserve(32);
    for (unsigned char c : s) {
        if (c == '-' || c == ' ' || c == '\t') {
            continue;
        }
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool is_strict_hex_uuid32(std::string_view s) noexcept {
    if (s.size() != 32) {
        return false;
    }
    for (unsigned char c : s) {
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!hex) return false;
    }
    return true;
}

bool is_floodgate_bedrock_uuid(std::string_view norm_uuid32) noexcept {
    if (!is_strict_hex_uuid32(norm_uuid32) || !norm_uuid32.starts_with("0000000000000000")) {
        return false;
    }
    // Geyser/Floodgate encodes the 64-bit Xbox Live XUID in the lower 64 bits.
    // Real Xbox Live XUIDs are >= 0x0009000000000000 (2533274790395904+), whereas legacy
    // pre-1.13/synthetic zero-prefixed UUIDs have small low values (0000..0001 etc.).
    std::uint64_t xuid = 0;
    for (std::size_t i = 16; i < 32; ++i) {
        const char c = norm_uuid32[i];
        const std::uint64_t nib = (c >= '0' && c <= '9')
            ? static_cast<std::uint64_t>(c - '0')
            : static_cast<std::uint64_t>(10 + (c - 'a'));
        xuid = (xuid << 4U) | nib;
    }
    return xuid >= 0x0009000000000000ULL;
}

PlayerAccountKind classify_player_account(std::string_view norm_uuid32, int uuid_ver, bool is_sp) noexcept {
    if (is_floodgate_bedrock_uuid(norm_uuid32)) {
        return PlayerAccountKind::Bedrock;
    }
    if (uuid_ver == 4) {
        return PlayerAccountKind::Online;
    }
    if (uuid_ver == 3) {
        return PlayerAccountKind::Offline;
    }
    if (is_sp) {
        return PlayerAccountKind::Singleplayer;
    }
    return PlayerAccountKind::Unknown;
}

int extract_uuid_version(std::string_view norm_uuid32) noexcept {
    if (norm_uuid32.size() < 13) {
        return 0;
    }
    const char c = norm_uuid32[12];
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    return 0;
}

// Clean-room RFC 1321 MD5 for Minecraft offline player UUID v3: MD5("OfflinePlayer:" + name).
std::array<std::uint8_t, 16> md5_bytes(std::string_view data) {
    static constexpr std::array<std::uint32_t, 64> kK = {
        0xd76aa478U, 0xe8c7b756U, 0x242070dbU, 0xc1bdceeeU, 0xf57c0fafU, 0x4787c62aU, 0xa8304613U, 0xfd469501U,
        0x698098d8U, 0x8b44f7afU, 0xffff5bb1U, 0x895cd7beU, 0x6b901122U, 0xfd987193U, 0xa679438eU, 0x49b40821U,
        0xf61e2562U, 0xc040b340U, 0x265e5a51U, 0xe9b6c7aaU, 0xd62f105dU, 0x02441453U, 0xd8a1e681U, 0xe7d3fbc8U,
        0x21e1cde6U, 0xc33707d6U, 0xf4d50d87U, 0x455a14edU, 0xa9e3e905U, 0xfcefa3f8U, 0x676f02d9U, 0x8d2a4c8aU,
        0xfffa3942U, 0x8771f681U, 0x6d9d6122U, 0xfde5380cU, 0xa4beea44U, 0x4bdecfa9U, 0xf6bb4b60U, 0xbebfbc70U,
        0x289b7ec6U, 0xeaa127faU, 0xd4ef3085U, 0x04881d05U, 0xd9d4d039U, 0xe6db99e5U, 0x1fa27cf8U, 0xc4ac5665U,
        0xf4292244U, 0x432aff97U, 0xab9423a7U, 0xfc93a039U, 0x655b59c3U, 0x8f0ccc92U, 0xffeff47dU, 0x85845dd1U,
        0x6fa87e4fU, 0xfe2ce6e0U, 0xa3014314U, 0x4e0811a1U, 0xf7537e82U, 0xbd3af235U, 0x2ad7d2bbU, 0xeb86d391U,
    };
    static constexpr std::array<unsigned, 64> kS = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
    };
    auto rotl = [](std::uint32_t x, unsigned c) noexcept -> std::uint32_t {
        return (x << c) | (x >> (32U - c));
    };

    const std::uint64_t bit_len = static_cast<std::uint64_t>(data.size()) * 8ULL;
    std::vector<std::uint8_t> msg(data.begin(), data.end());
    msg.push_back(0x80U);
    while ((msg.size() % 64ULL) != 56ULL) {
        msg.push_back(0x00U);
    }
    for (int i = 0; i < 8; ++i) {
        msg.push_back(static_cast<std::uint8_t>((bit_len >> (i * 8)) & 0xFFU));
    }

    std::uint32_t a0 = 0x67452301U;
    std::uint32_t b0 = 0xefcdab89U;
    std::uint32_t c0 = 0x98badcfeU;
    std::uint32_t d0 = 0x10325476U;

    for (std::size_t off = 0; off < msg.size(); off += 64) {
        std::uint32_t M[16]{};
        for (int j = 0; j < 16; ++j) {
            const std::size_t p = off + static_cast<std::size_t>(j * 4);
            M[j] = static_cast<std::uint32_t>(msg[p]) |
                   (static_cast<std::uint32_t>(msg[p + 1]) << 8U) |
                   (static_cast<std::uint32_t>(msg[p + 2]) << 16U) |
                   (static_cast<std::uint32_t>(msg[p + 3]) << 24U);
        }
        std::uint32_t A = a0, B = b0, C = c0, D = d0;
        for (unsigned i = 0; i < 64; ++i) {
            std::uint32_t F = 0;
            unsigned g = 0;
            if (i < 16) {
                F = (B & C) | ((~B) & D);
                g = i;
            } else if (i < 32) {
                F = (D & B) | ((~D) & C);
                g = (5U * i + 1U) % 16U;
            } else if (i < 48) {
                F = B ^ C ^ D;
                g = (3U * i + 5U) % 16U;
            } else {
                F = C ^ (B | (~D));
                g = (7U * i) % 16U;
            }
            const std::uint32_t tmp = D;
            D = C;
            C = B;
            B = B + rotl(A + F + kK[i] + M[g], kS[i]);
            A = tmp;
        }
        a0 += A;
        b0 += B;
        c0 += C;
        d0 += D;
    }

    std::array<std::uint8_t, 16> digest{};
    const std::uint32_t words[4] = {a0, b0, c0, d0};
    for (int i = 0; i < 4; ++i) {
        digest[static_cast<std::size_t>(i * 4 + 0)] = static_cast<std::uint8_t>(words[i] & 0xFFU);
        digest[static_cast<std::size_t>(i * 4 + 1)] = static_cast<std::uint8_t>((words[i] >> 8U) & 0xFFU);
        digest[static_cast<std::size_t>(i * 4 + 2)] = static_cast<std::uint8_t>((words[i] >> 16U) & 0xFFU);
        digest[static_cast<std::size_t>(i * 4 + 3)] = static_cast<std::uint8_t>((words[i] >> 24U) & 0xFFU);
    }
    return digest;
}

void load_essentials_userdata_dir(
    const std::filesystem::path& userdata_dir,
    std::unordered_map<std::string, std::string>& out_map) {
    std::error_code ec;
    if (!std::filesystem::is_directory(userdata_dir, ec) || ec) {
        return;
    }
    constexpr std::uintmax_t kMaxEssentialsYmlBytes = 262144ULL;
    constexpr std::size_t kMaxEssentialsReadBytes = 65536ULL;
    std::size_t scanned = 0;
    for (auto it = std::filesystem::directory_iterator(
             userdata_dir, std::filesystem::directory_options::skip_permission_denied, ec);
         !ec && it != std::filesystem::directory_iterator();
         it.increment(ec)) {
        if (++scanned > 16384) break;
        const auto& entry = *it;
        std::error_code fec;
        if (entry.is_symlink(fec) || fec || !entry.is_regular_file(fec) || fec ||
            entry.path().extension() != ".yml") {
            continue;
        }
        const auto fsz = entry.file_size(fec);
        if (fec || fsz == 0 || fsz > kMaxEssentialsYmlBytes) continue;
        const std::string uuid_key = normalize_uuid_key(io::path_to_utf8(entry.path().stem()));
        if (uuid_key.size() != 32 || out_map.contains(uuid_key)) continue;
        std::ifstream in(entry.path(), std::ios::binary);
        if (!in) continue;
        const std::size_t to_read = static_cast<std::size_t>(std::min<std::uintmax_t>(fsz, kMaxEssentialsReadBytes));
        std::string buf(to_read, '\0');
        in.read(buf.data(), static_cast<std::streamsize>(to_read));
        const std::streamsize got = in.gcount();
        if (got <= 0) continue;
        buf.resize(static_cast<std::size_t>(got));

        std::size_t pos = 0;
        int lines = 0;
        while (pos < buf.size() && ++lines <= 40) {
            std::size_t nl = buf.find('\n', pos);
            if (nl == std::string::npos) nl = buf.size();
            std::string_view sv(buf.data() + pos, nl - pos);
            pos = (nl < buf.size()) ? (nl + 1) : buf.size();
            while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
            std::string_view val;
            if (sv.starts_with("last-account-name:")) {
                val = sv.substr(18);
            } else if (sv.starts_with("lastAccountName:")) {
                val = sv.substr(16);
            } else {
                continue;
            }
            while (!val.empty() && (val.front() == ' ' || val.front() == '\t' || val.front() == '\'' || val.front() == '"')) {
                val.remove_prefix(1);
            }
            while (!val.empty() && (val.back() == '\r' || val.back() == '\n' || val.back() == ' ' || val.back() == '\t' || val.back() == '\'' || val.back() == '"')) {
                val.remove_suffix(1);
            }
            if (!val.empty() && val.size() <= 32) {
                out_map.emplace(uuid_key, std::string(val));
            }
            break;
        }
    }
}

std::string decode_base64_meta(std::string_view input) {
    static constexpr signed char kDec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    };
    std::string out;
    out.reserve((input.size() * 3) / 4);
    int val = 0;
    int valb = -8;
    for (unsigned char c : input) {
        if (c == '=') break;
        const int d = kDec[c];
        if (d < 0) continue;
        val = (val << 6) | d;
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

void load_skinrestorer_dir(
    const std::filesystem::path& sr_dir,
    std::unordered_map<std::string, std::string>& out_map) {
    std::error_code ec;
    if (!std::filesystem::is_directory(sr_dir, ec) || ec) {
        return;
    }
    std::size_t scanned = 0;
    for (const auto& entry : std::filesystem::directory_iterator(sr_dir, ec)) {
        if (ec || ++scanned > 16384) break;
        std::error_code fec;
        if (!entry.is_regular_file(fec) || fec) continue;
        const auto ext = entry.path().extension();
        if (ext != ".json" && ext != ".skin") continue;
        const auto fsz = entry.file_size(fec);
        if (fec || fsz == 0 || fsz > 262144ULL) continue;

        std::ifstream in(entry.path(), std::ios::binary);
        if (!in) continue;
        try {
            std::string b64_val;
            if (ext == ".json") {
                const auto j = nlohmann::json::parse(in, nullptr, false);
                if (!j.is_object()) continue;
                if (j.contains("value") && j["value"].is_object()) {
                    const auto& val_obj = j["value"];
                    if (val_obj.contains("value") && val_obj["value"].is_string()) {
                        b64_val = val_obj["value"].get<std::string>();
                    }
                } else if (j.contains("value") && j["value"].is_string()) {
                    b64_val = j["value"].get<std::string>();
                }
            } else {
                // SkinsRestorer .skin text file: first non-empty line is base64 texture property
                std::string line;
                while (std::getline(in, line)) {
                    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
                        line.pop_back();
                    }
                    if (!line.empty()) {
                        b64_val = line;
                        break;
                    }
                }
            }
            if (b64_val.empty()) continue;
            const std::string decoded = decode_base64_meta(b64_val);
            if (decoded.empty()) continue;
            const auto inner = nlohmann::json::parse(decoded, nullptr, false);
            if (!inner.is_object()) continue;
            const std::string pid = inner.value("profileId", std::string{});
            const std::string pname = inner.value("profileName", std::string{});
            if (pname.size() < 2 || pname.size() > 32) continue;
            // Строго по подписанному Mojang profileId -> profileName (не по имени файла, т.к.
            // игрок может носить чужой скин!). Также дополняем оффлайн UUID v3 для этого же ника.
            const std::string norm_pid = normalize_uuid_key(pid);
            if (norm_pid.size() == 32) {
                out_map.emplace(norm_pid, pname);
            }
            const std::string v3 = compute_offline_player_uuid_v3_nodash(pname);
            if (v3.size() == 32) {
                out_map.emplace(v3, pname);
            }
        } catch (...) {
            // Ignore malformed skinrestorer JSON/.skin
        }
    }
}

void load_scoreboard_offline_names(
    const std::filesystem::path& world_dir,
    std::unordered_map<std::string, std::string>& out_map) {
    // MC <= 1.21: data/scoreboard.dat; MC 26.1+: data/minecraft/scoreboard.dat
    std::filesystem::path sb_path = world_dir / "data" / "scoreboard.dat";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(sb_path, ec) || ec) {
        sb_path = world_dir / "data" / "minecraft" / "scoreboard.dat";
        if (!std::filesystem::is_regular_file(sb_path, ec) || ec) {
            return;
        }
    }
    const auto fsz = std::filesystem::file_size(sb_path, ec);
    if (ec || fsz == 0 || fsz > 64ULL * 1024ULL * 1024ULL) {
        return;
    }
    auto parsed = nbt::read_nbt_file(sb_path);
    if (!parsed) {
        return;
    }
    const auto* root = parsed.value().tag.as_compound();
    const auto* data = root ? root->get_compound("data") : nullptr;
    if (data == nullptr) {
        return;
    }
    auto register_candidate_name = [&](const std::string& cand) {
        if (cand.size() < 2 || cand.size() > 16) return;
        for (unsigned char c : cand) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '_';
            if (!ok) return;
        }
        const std::string v3 = compute_offline_player_uuid_v3_nodash(cand);
        out_map.emplace(v3, cand);
    };
    if (const auto* scores = data->get_list("PlayerScores")) {
        for (const auto& item : scores->items) {
            if (const auto* sc = item.as_compound()) {
                if (const auto* nm = sc->get_string("Name")) {
                    register_candidate_name(*nm);
                }
            }
        }
    }
    if (const auto* teams = data->get_list("Teams")) {
        for (const auto& item : teams->items) {
            if (const auto* tc = item.as_compound()) {
                if (const auto* players = tc->get_list("Players")) {
                    for (const auto& pe : players->items) {
                        if (const auto* nm = pe.as_string()) {
                            register_candidate_name(*nm);
                        }
                    }
                }
            }
        }
    }
}

std::string read_env_meta(const char* name) {
    return io::get_env_utf8(name);
}

std::string format_uuid_from_most_least(std::int64_t most, std::int64_t least) {
    const auto m = static_cast<std::uint64_t>(most);
    const auto l = static_cast<std::uint64_t>(least);
    char buf[40];
    std::snprintf(
        buf,
        sizeof(buf),
        "%08x-%04x-%04x-%04x-%012llx",
        static_cast<unsigned>((m >> 32U) & 0xFFFFFFFFU),
        static_cast<unsigned>((m >> 16U) & 0xFFFFU),
        static_cast<unsigned>(m & 0xFFFFU),
        static_cast<unsigned>((l >> 48U) & 0xFFFFU),
        static_cast<unsigned long long>(l & 0xFFFFFFFFFFFFULL));
    return buf;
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
        if (*dim_int == 0)  return "minecraft:overworld";
        if (*dim_int == 1)  return "minecraft:the_end";
        return "legacy:dim_" + std::to_string(*dim_int);
    }
    return "minecraft:overworld";
}

std::string format_dashed_uuid_from_norm(std::string_view norm32) {
    if (norm32.size() != 32) return std::string(norm32);
    return std::string(norm32.substr(0, 8)) + "-" + std::string(norm32.substr(8, 4)) + "-" +
           std::string(norm32.substr(12, 4)) + "-" + std::string(norm32.substr(16, 4)) + "-" +
           std::string(norm32.substr(20, 12));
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
    if (!px || !py || !pz || !std::isfinite(*px) || !std::isfinite(*py) || !std::isfinite(*pz)) {
        return false;
    }
    out.x = clamp_to_packed_pos_limit_d(*px);
    out.y = std::clamp(*py, -1000000.0, 1000000.0);
    out.z = clamp_to_packed_pos_limit_d(*pz);

    if (const auto* rot = comp.get_list("Rotation"); rot != nullptr && rot->size() >= 2) {
        if (auto yaw = read_num(rot->items[0]); yaw && std::isfinite(*yaw)) {
            out.yaw_deg = static_cast<float>(std::clamp(*yaw, -36000.0, 36000.0));
        }
        if (auto pitch = read_num(rot->items[1]); pitch && std::isfinite(*pitch)) {
            out.pitch_deg = static_cast<float>(std::clamp(*pitch, -90.0, 90.0));
        }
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
                const std::string cand = normalize_uuid_key(*str);
                if (is_strict_hex_uuid32(cand)) {
                    out.uuid = cand.substr(0, 8) + "-" + cand.substr(8, 4) + "-" +
                               cand.substr(12, 4) + "-" + cand.substr(16, 4) + "-" + cand.substr(20, 12);
                }
            }
        }
    }
    if (out.uuid.empty()) {
        const auto um = comp.get_long("UUIDMost");
        const auto ul = comp.get_long("UUIDLeast");
        if (um && ul && (*um != 0 || *ul != 0)) {
            out.uuid = format_uuid_from_most_least(*um, *ul);
        }
    }

    // Приоритет имени: строго по ТОЧНОМУ совпадению UUID (usercache/usernamecache/ops/whitelist/banned/Essentials/scoreboard)
    // -> bukkit.lastKnownName -> безопасный стандартный ярлык.
    // НИКОГДА не подставляем случайный ник активного лаунчера при отсутствии или несовпадении UUID!
    const std::string norm_uuid = normalize_uuid_key(out.uuid);
    out.uuid_version = extract_uuid_version(norm_uuid);
    out.account_kind = classify_player_account(norm_uuid, out.uuid_version, out.is_singleplayer);
    const bool had_preset_name = out.name_resolved && !out.name.empty();
    if (!had_preset_name) {
        out.name_resolved = false;
    }
    if (!norm_uuid.empty()) {
        if (auto it = uuid_to_name.find(norm_uuid); it != uuid_to_name.end()) {
            out.name = it->second;
            out.name_resolved = true;
        }
    }
    if (out.name.empty()) {
        if (const auto* bukkit = comp.get_compound("bukkit")) {
            if (const auto* lkn = bukkit->get_string("lastKnownName"); lkn != nullptr && !lkn->empty()) {
                out.name = *lkn;
                out.name_resolved = true;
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
    out.original_name = out.name;
    return true;
}

constexpr std::uintmax_t kMaxAccountJsonBytes = 16ULL * 1024ULL * 1024ULL; // 16 MiB cap

bool read_bounded_json_file(const std::filesystem::path& path, std::string& out_text) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return false;
    }
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec || sz == 0 || sz > kMaxAccountJsonBytes) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    out_text.resize(static_cast<std::size_t>(sz));
    in.read(out_text.data(), static_cast<std::streamsize>(sz));
    const std::streamsize got = in.gcount();
    if (got <= 0) {
        return false;
    }
    out_text.resize(static_cast<std::size_t>(got));
    return true;
}

void load_usercache_file(
    const std::filesystem::path& path,
    std::unordered_map<std::string, std::string>& out_map) {
    std::string raw;
    if (!read_bounded_json_file(path, raw)) {
        return;
    }
    try {
        const auto j = nlohmann::json::parse(raw, nullptr, false);
        if (j.is_array()) {
            // usercache.json / ops.json / whitelist.json: [{uuid, name}]
            for (const auto& item : j) {
                if (!item.is_object()) continue;
                if (!item.contains("uuid") || !item["uuid"].is_string()) continue;
                if (!item.contains("name") || !item["name"].is_string()) continue;
                const std::string u = normalize_uuid_key(item["uuid"].get<std::string>());
                const std::string n = item["name"].get<std::string>();
                if (!u.empty() && !n.empty()) {
                    // First/freshest authoritative entry wins (usercache.json is newest-first)
                    out_map.emplace(u, n);
                }
            }
        } else if (j.is_object()) {
            // usernamecache.json (Forge/NeoForge/Fabric): {"uuid": "name"}
            for (auto it = j.begin(); it != j.end(); ++it) {
                if (!it.value().is_string()) continue;
                const std::string u = normalize_uuid_key(it.key());
                const std::string n = it.value().get<std::string>();
                if (!u.empty() && !n.empty()) {
                    out_map.emplace(u, n);
                }
            }
        }
    } catch (...) {
        // Ignore malformed cache JSON
    }
}

void load_prism_accounts_file(
    const std::filesystem::path& path,
    std::unordered_map<std::string, std::string>& out_map) {
    std::string raw;
    if (!read_bounded_json_file(path, raw)) {
        return;
    }
    try {
        const auto j = nlohmann::json::parse(raw, nullptr, false);
        if (!j.is_object() || !j.contains("accounts") || !j["accounts"].is_array()) {
            return;
        }
        for (const auto& acc : j["accounts"]) {
            if (!acc.is_object() || !acc.contains("profile") || !acc["profile"].is_object()) {
                continue;
            }
            const auto& prof = acc["profile"];
            const std::string id = prof.value("id", std::string{});
            std::string name = prof.value("name", std::string{});
            if (name.empty() && acc.contains("ygg") && acc["ygg"].is_object()) {
                const auto& ygg = acc["ygg"];
                if (ygg.contains("extra") && ygg["extra"].is_object()) {
                    name = ygg["extra"].value("userName", std::string{});
                }
            }
            if (!id.empty() && !name.empty()) {
                out_map[normalize_uuid_key(id)] = name;
            }
        }
    } catch (...) {}
}

void load_official_launcher_accounts_file(
    const std::filesystem::path& path,
    std::unordered_map<std::string, std::string>& out_map) {
    std::string raw;
    if (!read_bounded_json_file(path, raw)) {
        return;
    }
    try {
        const auto j = nlohmann::json::parse(raw, nullptr, false);
        if (!j.is_object()) {
            return;
        }
        if (j.contains("accounts") && j["accounts"].is_object()) {
            for (auto it = j["accounts"].begin(); it != j["accounts"].end(); ++it) {
                if (!it.value().is_object()) continue;
                if (!it.value().contains("minecraftProfile") || !it.value()["minecraftProfile"].is_object()) continue;
                const auto& mp = it.value()["minecraftProfile"];
                const std::string id = mp.value("id", std::string{});
                const std::string name = mp.value("name", std::string{});
                if (!id.empty() && !name.empty()) {
                    out_map[normalize_uuid_key(id)] = name;
                }
            }
        }
    } catch (...) {}
}

void load_local_launcher_usernames(
    std::unordered_map<std::string, std::string>& out_map) {
#ifdef _WIN32
    if (const std::string appdata = read_env_meta("APPDATA"); !appdata.empty()) {
        const auto ad = io::path_from_utf8(appdata);
        load_prism_accounts_file(ad / "PrismLauncher" / "accounts.json", out_map);
        load_prism_accounts_file(ad / "PolyMC" / "accounts.json", out_map);
        load_official_launcher_accounts_file(ad / ".minecraft" / "launcher_accounts.json", out_map);
        load_usercache_file(ad / ".minecraft" / "usercache.json", out_map);
    }
#elif defined(__APPLE__)
    if (const std::string home = read_env_meta("HOME"); !home.empty()) {
        const auto app_sup = io::path_from_utf8(home) / "Library" / "Application Support";
        load_prism_accounts_file(app_sup / "PrismLauncher" / "accounts.json", out_map);
        load_prism_accounts_file(app_sup / "PolyMC" / "accounts.json", out_map);
        load_prism_accounts_file(app_sup / "MultiMC" / "accounts.json", out_map);
        load_official_launcher_accounts_file(app_sup / "minecraft" / "launcher_accounts.json", out_map);
        load_usercache_file(app_sup / "minecraft" / "usercache.json", out_map);
    }
#else
    if (const std::string home = read_env_meta("HOME"); !home.empty()) {
        const auto h = io::path_from_utf8(home);
        load_prism_accounts_file(
            h / ".var" / "app" / "org.prismlauncher.PrismLauncher" / "data" / "PrismLauncher" / "accounts.json",
            out_map);
        load_prism_accounts_file(h / ".local" / "share" / "PrismLauncher" / "accounts.json", out_map);
        load_prism_accounts_file(
            h / ".var" / "app" / "org.polymc.PolyMC" / "data" / "PolyMC" / "accounts.json",
            out_map);
        load_prism_accounts_file(h / ".local" / "share" / "PolyMC" / "accounts.json", out_map);
        load_prism_accounts_file(h / ".local" / "share" / "multimc" / "accounts.json", out_map);
        load_official_launcher_accounts_file(h / ".minecraft" / "launcher_accounts.json", out_map);
        load_usercache_file(h / ".minecraft" / "usercache.json", out_map);
    }
#endif
}

} // namespace

std::string data_version_to_mc_label(std::int32_t dv) {
    if (dv <= 0) {
        return "Неизвестно / старый формат";
    }
    if (dv >= 5141) return "26.4.1";
    if (dv >= 5136) return "26.4";
    if (dv >= 5119) return "26.4-snapshot";
    if (dv >= 5023) return "26.3";
    if (dv >= 4903) return "26.2";
    if (dv >= 4790) return "26.1.2";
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

std::filesystem::path normalize_world_dir_meta(std::filesystem::path p) {
    if (!p.empty() && p.is_relative()) {
        std::error_code ec;
        auto abs = std::filesystem::absolute(p, ec);
        if (!ec && !abs.empty()) {
            p = std::move(abs);
        }
    }
    p = p.lexically_normal();
    while (!p.empty() && !p.has_filename() && p.has_parent_path() && p.parent_path() != p) {
        p = p.parent_path();
    }
    return p;
}

WorldSummary inspect_world_summary(
    const std::filesystem::path& raw_world_dir,
    std::string_view active_dimension_id,
    std::size_t known_chunk_count) {
    const std::filesystem::path world_dir = normalize_world_dir_meta(raw_world_dir);
    WorldSummary s{};
    s.folder_name = io::path_to_utf8(world_dir.filename());
    s.chunk_count = known_chunk_count;

    std::error_code ec;
    const auto dims = discover_dimensions(world_dir);
    s.dimension_count = dims.size();

    // Подсчёт .mca файлов активного измерения и общего размера папки мира на диске
    for (const auto& d : dims) {
        if (d.id == active_dimension_id || (active_dimension_id.empty() && d.id == "minecraft:overworld")) {
            std::error_code rec;
            if (std::filesystem::is_directory(d.region_dir, rec) && !rec) {
                for (auto it = std::filesystem::directory_iterator(
                         d.region_dir, std::filesystem::directory_options::skip_permission_denied, rec);
                     !rec && it != std::filesystem::directory_iterator();
                     it.increment(rec)) {
                    std::error_code fec;
                    if (!it->is_symlink(fec) && !fec && it->is_regular_file(fec) && !fec &&
                        it->path().extension() == ".mca") {
                        ++s.region_file_count;
                    }
                }
            }
            break;
        }
    }

    // Ограниченный быстрый проход по размеру файлов мира (без проваливания в симлинки)
    std::size_t visited_files = 0;
    constexpr std::size_t kMaxWalkFiles = 65536;
    if (std::filesystem::is_directory(world_dir, ec) && !ec) {
        for (auto it = std::filesystem::recursive_directory_iterator(
                 world_dir, std::filesystem::directory_options::skip_permission_denied, ec);
             !ec && it != std::filesystem::recursive_directory_iterator();
             it.increment(ec)) {
            if (++visited_files > kMaxWalkFiles) {
                break;
            }
            std::error_code fec;
            if (!it->is_symlink(fec) && !fec && it->is_regular_file(fec) && !fec) {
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

                    // Извлекаем заявленные моды карты из DataPacks/Enabled и Forge FML/ModList (мгновенно без скана чанков)
                    std::set<std::string> mod_ids;
                    auto try_add_mod_id = [&](std::string_view raw_id) {
                        std::string id = to_lower_ascii_str(raw_id);
                        if (id.starts_with("mod:")) {
                            id = id.substr(4);
                        } else if (id.starts_with("fabric/")) {
                            id = id.substr(7);
                        }
                        if (id.empty() || id == "vanilla" || id == "minecraft" || id == "mcp" ||
                            id == "fml" || id == "forge" || id == "neoforge" || id == "fabric" ||
                            id == "fabricloader" || id == "java" || id == "quilt_loader" ||
                            id == "bundle" || id == "trade_rebalance" || id == "redstone_experiments" ||
                            id == "minecart_improvements" || id.starts_with("update_") ||
                            id.starts_with("file/") || id.starts_with("programer_art") ||
                            id.starts_with("programmer_art") || id.starts_with("high_contrast")) {
                            return;
                        }
                        // Отсекаем служебные подмодули fabric-api (fabric-*-v0/v1), чтобы не засорять список
                        if (id.starts_with("fabric-") && id.find("-v") != std::string::npos) {
                            return;
                        }
                        mod_ids.insert(std::move(id));
                    };

                    if (const auto* dp = data->get_compound("DataPacks")) {
                        if (const auto* en = dp->get_list("Enabled")) {
                            for (const auto& item : en->items) {
                                if (const auto* str = item.as_string()) {
                                    if (str->starts_with("mod:") || str->starts_with("fabric/")) {
                                        try_add_mod_id(*str);
                                    }
                                }
                            }
                        }
                    }
                    if (const auto* fml = root->get_compound("FML")) {
                        if (const auto* mlist = fml->get_list("ModList")) {
                            for (const auto& item : mlist->items) {
                                if (const auto* mc = item.as_compound()) {
                                    if (const auto* mid = mc->get_string("ModId")) {
                                        try_add_mod_id(*mid);
                                    }
                                }
                            }
                        }
                    }
                    s.declared_mod_ids.assign(mod_ids.begin(), mod_ids.end());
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

WorldBorderInfo read_world_border(const std::filesystem::path& raw_world_dir) {
    const std::filesystem::path world_dir = normalize_world_dir_meta(raw_world_dir);
    WorldBorderInfo info{};

    auto read_finite_num = [](const nbt::NbtCompound& c, std::string_view key) -> std::optional<double> {
        if (const auto* t = c.get(key)) {
            double v = 0.0;
            if (auto d = t->as_double())      v = *d;
            else if (auto f = t->as_float())  v = static_cast<double>(*f);
            else if (auto i = t->as_int())    v = static_cast<double>(*i);
            else if (auto l = t->as_long())   v = static_cast<double>(*l);
            else return std::nullopt;
            if (std::isfinite(v)) return v;
        }
        return std::nullopt;
    };

    auto apply_modern_wb_compound = [&](const nbt::NbtCompound& wb) {
        if (auto v = read_finite_num(wb, "center_x"))         { info.center_x = *v; info.present_in_level_dat = true; }
        if (auto v = read_finite_num(wb, "center_z"))         { info.center_z = *v; info.present_in_level_dat = true; }
        if (auto v = read_finite_num(wb, "size"))             { info.size = *v; info.present_in_level_dat = true; }
        if (auto v = read_finite_num(wb, "damage_per_block")) info.damage_per_block = *v;
        if (auto v = read_finite_num(wb, "safe_zone"))        info.safe_zone = *v;
        if (auto v = read_finite_num(wb, "warning_blocks"))   info.warning_blocks = *v;
        if (auto v = read_finite_num(wb, "warning_time"))     info.warning_time = *v;
    };

    // 0. MC 26.1+ standalone world_border.dat saved-data files
    std::error_code ec;
    for (const auto& wb_file : {
             world_dir / "dimensions" / "minecraft" / "overworld" / "data" / "minecraft" / "world_border.dat",
             world_dir / "data" / "minecraft" / "world_border.dat",
             world_dir / "data" / "world_border.dat"}) {
        if (!std::filesystem::is_regular_file(wb_file, ec) || ec) continue;
        if (auto parsed = nbt::read_nbt_file(wb_file)) {
            if (const auto* root = parsed.value().tag.as_compound()) {
                if (const auto* wb = root->get_compound("data")) {
                    apply_modern_wb_compound(*wb);
                    if (info.present_in_level_dat) break;
                }
            }
        }
    }

    const auto level_dat = world_dir / "level.dat";
    if (!info.present_in_level_dat && std::filesystem::is_regular_file(level_dat, ec) && !ec) {
        if (auto parsed = nbt::read_nbt_file(level_dat)) {
            if (const auto* root = parsed.value().tag.as_compound()) {
                if (const auto* data = root->get_compound("Data")) {
                    // 1. Современный формат 1.21.9+ / 26.x: Data/world_border
                    if (const auto* wb = data->get_compound("world_border")) {
                        apply_modern_wb_compound(*wb);
                    }
                    // 2. Классический формат 1.8 – 1.21.8: Data/Border*
                    if (!info.present_in_level_dat) {
                        if (auto v = read_finite_num(*data, "BorderCenterX"))        { info.center_x = *v; info.present_in_level_dat = true; }
                        if (auto v = read_finite_num(*data, "BorderCenterZ"))        { info.center_z = *v; info.present_in_level_dat = true; }
                        if (auto v = read_finite_num(*data, "BorderSize"))           { info.size = *v; info.present_in_level_dat = true; }
                        if (auto v = read_finite_num(*data, "BorderDamagePerBlock")) info.damage_per_block = *v;
                        if (auto v = read_finite_num(*data, "BorderSafeZone"))       info.safe_zone = *v;
                        if (auto v = read_finite_num(*data, "BorderWarningBlocks"))  info.warning_blocks = *v;
                        if (auto v = read_finite_num(*data, "BorderWarningTime"))    info.warning_time = *v;
                    }
                }
            }
        }
    }

    info.center_x = std::isfinite(info.center_x)
        ? std::clamp(info.center_x,
                     static_cast<double>(-kMinecraftWorldBorderDefaultHalf),
                     static_cast<double>(kMinecraftWorldBorderDefaultHalf))
        : 0.0;
    info.center_z = std::isfinite(info.center_z)
        ? std::clamp(info.center_z,
                     static_cast<double>(-kMinecraftWorldBorderDefaultHalf),
                     static_cast<double>(kMinecraftWorldBorderDefaultHalf))
        : 0.0;
    info.size = std::isfinite(info.size)
        ? std::clamp(info.size, 1.0, kMinecraftWorldBorderDefaultSize)
        : kMinecraftWorldBorderDefaultSize;
    info.damage_per_block = std::isfinite(info.damage_per_block) ? std::max(0.0, info.damage_per_block) : 0.2;
    info.safe_zone = std::isfinite(info.safe_zone) ? std::max(0.0, info.safe_zone) : 5.0;
    info.warning_blocks = std::isfinite(info.warning_blocks) ? std::max(0.0, info.warning_blocks) : 5.0;
    info.warning_time = std::isfinite(info.warning_time) ? std::max(0.0, info.warning_time) : 15.0;
    return info;
}

io::Result<bool> write_world_border(
    const std::filesystem::path& raw_world_dir,
    const WorldBorderInfo& raw_border,
    bool acquire_session_lock) {
    const std::filesystem::path world_dir = normalize_world_dir_meta(raw_world_dir);
    if (!std::isfinite(raw_border.center_x) ||
        !std::isfinite(raw_border.center_z) ||
        !std::isfinite(raw_border.size) ||
        !std::isfinite(raw_border.damage_per_block) ||
        !std::isfinite(raw_border.safe_zone) ||
        !std::isfinite(raw_border.warning_blocks) ||
        !std::isfinite(raw_border.warning_time)) {
        return io::make_error("WorldBorder contains non-finite (NaN/Inf) value");
    }

    const auto level_dat = world_dir / "level.dat";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(level_dat, ec) || ec) {
        return io::make_error("level.dat not found in " + io::path_to_utf8(world_dir));
    }

    std::optional<SessionLock> border_lock;
    if (acquire_session_lock) {
        auto lock = SessionLock::acquire(world_dir);
        if (!lock) {
            return lock.error();
        }
        border_lock = std::move(lock.value());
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

    auto populate_modern_wb = [&](nbt::NbtCompound& wb) {
        wb.set("center_x", nbt::NbtTag(b.center_x));
        wb.set("center_z", nbt::NbtTag(b.center_z));
        wb.set("size", nbt::NbtTag(b.size));
        wb.set("lerp_target", nbt::NbtTag(b.size));
        wb.set("lerp_time", nbt::NbtTag(static_cast<std::int64_t>(0)));
        wb.set("damage_per_block", nbt::NbtTag(b.damage_per_block));
        wb.set("safe_zone", nbt::NbtTag(b.safe_zone));
        wb.set("warning_blocks", nbt::NbtTag(b.warning_blocks));
        wb.set("warning_time", nbt::NbtTag(b.warning_time));
    };

    const std::int32_t data_ver = data->get_int("DataVersion").value_or(0);
    // В мирах 1.21.9+/26.x (DataVersion >= 4535) обновляем или создаём Data/world_border
    if (auto* wb_tag = data->get("world_border"); wb_tag != nullptr && wb_tag->as_compound() != nullptr) {
        populate_modern_wb(*wb_tag->as_compound());
    } else if (data_ver >= 4535) {
        nbt::NbtCompound wb{};
        populate_modern_wb(wb);
        data->set("world_border", nbt::NbtTag(std::move(wb)));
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

    // MC 26.1+ (DataVersion >= 4650): также синхронно обновляем существующий world_border.dat
    for (const auto& wb_file : {
             world_dir / "dimensions" / "minecraft" / "overworld" / "data" / "minecraft" / "world_border.dat",
             world_dir / "data" / "minecraft" / "world_border.dat",
             world_dir / "data" / "world_border.dat"}) {
        std::error_code wec;
        if (!std::filesystem::is_regular_file(wb_file, wec) || wec) continue;
        if (auto wb_parsed = nbt::read_nbt_file(wb_file)) {
            if (auto* wb_root = wb_parsed.value().tag.as_compound()) {
                if (auto* wb_data_tag = wb_root->get("data"); wb_data_tag != nullptr && wb_data_tag->as_compound() != nullptr) {
                    populate_modern_wb(*wb_data_tag->as_compound());
                    if (auto wb_raw = nbt::serialize_nbt(wb_parsed.value())) {
                        if (auto wb_gz = io::gzip_compress(wb_raw.value())) {
                            auto wb_wr = io::write_file_atomic_durable(wb_file, wb_gz.value());
                            if (!wb_wr) return wb_wr.error();
                        }
                    }
                }
            }
        }
    }
    return true;
}

std::string compute_offline_player_uuid_v3_nodash(std::string_view player_name) {
    std::string input;
    input.reserve(14 + player_name.size());
    input.append("OfflinePlayer:");
    input.append(player_name);
    auto digest = md5_bytes(input);
    // RFC 4122 UUID v3 (MD5) version & variant bits
    digest[6] = static_cast<std::uint8_t>((digest[6] & 0x0FU) | 0x30U);
    digest[8] = static_cast<std::uint8_t>((digest[8] & 0x3FU) | 0x80U);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(32, '0');
    for (std::size_t i = 0; i < 16; ++i) {
        out[i * 2 + 0] = kHex[(digest[i] >> 4U) & 0x0FU];
        out[i * 2 + 1] = kHex[digest[i] & 0x0FU];
    }
    return out;
}

namespace {

bool has_hard_server_markers(const std::filesystem::path& world_dir) {
    auto check_dir = [](const std::filesystem::path& dir) -> bool {
        std::error_code mec;
        static constexpr const char* kMarkers[] = {
            "server.properties",
            "usercache.json",
            "ops.json",
            "whitelist.json",
            "banned-players.json",
            "bukkit.yml",
            "spigot.yml",
            "purpur.yml",
            "config/paper-global.yml",
            "plugins",
        };
        for (const char* m : kMarkers) {
            if (std::filesystem::exists(dir / m, mec) && !mec) {
                return true;
            }
        }
        return false;
    };
    return check_dir(world_dir) ||
           (world_dir.has_parent_path() && check_dir(world_dir.parent_path()));
}

bool is_valid_legacy_username(std::string_view name) noexcept {
    if (name.empty() || name.size() > 16) return false;
    for (unsigned char c : name) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

std::string trim_ascii_ws(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

} // namespace

bool is_server_world(const std::filesystem::path& raw_world_dir) {
    const std::filesystem::path world_dir = normalize_world_dir_meta(raw_world_dir);
    std::error_code ec;
    if (!std::filesystem::is_directory(world_dir, ec) || ec) {
        return false;
    }
    // Contour 1: server marker files in parent directory (or inside world_dir itself)
    if (has_hard_server_markers(world_dir)) {
        return true;
    }

    // Contour 2: inside world_dir — >1 playerdata/*.dat (or 26.1+ players/data/*.dat, or pre-1.7.6 players/*.dat)
    // OR absence of level.dat/Data/Player & singleplayer_uuid with >=1 playerdata file
    std::size_t pdata_count = 0;
    for (const auto& pdata_dir : {world_dir / "playerdata", world_dir / "players" / "data", world_dir / "players"}) {
        std::error_code dec;
        if (std::filesystem::is_directory(pdata_dir, dec) && !dec) {
            for (auto it = std::filesystem::directory_iterator(
                     pdata_dir, std::filesystem::directory_options::skip_permission_denied, dec);
                 !dec && it != std::filesystem::directory_iterator();
                 it.increment(dec)) {
                std::error_code fec;
                if (!it->is_symlink(fec) && !fec && it->is_regular_file(fec) && !fec &&
                    it->path().extension() == ".dat") {
                    if (++pdata_count > 1) {
                        return true;
                    }
                }
            }
        }
    }
    if (pdata_count >= 1) {
        bool has_sp_player = false;
        const auto level_dat = world_dir / "level.dat";
        if (std::filesystem::is_regular_file(level_dat, ec) && !ec) {
            if (auto parsed = nbt::read_nbt_file(level_dat)) {
                if (const auto* root = parsed.value().tag.as_compound()) {
                    if (const auto* data = root->get_compound("Data")) {
                        has_sp_player = (data->get_compound("Player") != nullptr) ||
                                        (data->get("singleplayer_uuid") != nullptr);
                    }
                }
            }
        }
        if (!has_sp_player) {
            return true;
        }
    }
    return false;
}

std::vector<WorldPlayerInfo> scan_world_players(const std::filesystem::path& raw_world_dir) {
    const std::filesystem::path world_dir = normalize_world_dir_meta(raw_world_dir);
    std::vector<WorldPlayerInfo> players;
    std::error_code ec;
    if (!std::filesystem::is_directory(world_dir, ec) || ec) {
        return players;
    }

    const bool hard_server = has_hard_server_markers(world_dir);
    const bool server_world = is_server_world(world_dir);

    // 1. Загружаем имена игроков строго в порядке убывания авторитетности (first-wins в out_map.emplace):
    //    world_dir -> parent -> gparent -> local launcher (только не на сервере) -> scoreboard.dat.
    //    Внутри каждой папки: usercache.json -> usernamecache.json -> Essentials -> ops -> whitelist -> banned -> SkinsRestorer.
    std::unordered_map<std::string, std::string> uuid_to_name;
    auto load_server_caches_in = [&](const std::filesystem::path& dir) {
        load_usercache_file(dir / "usercache.json", uuid_to_name);
        load_usercache_file(dir / "usernamecache.json", uuid_to_name);
        load_essentials_userdata_dir(dir / "plugins" / "Essentials" / "userdata", uuid_to_name);
        load_usercache_file(dir / "ops.json", uuid_to_name);
        load_usercache_file(dir / "whitelist.json", uuid_to_name);
        load_usercache_file(dir / "banned-players.json", uuid_to_name);
        load_skinrestorer_dir(dir / "skinrestorer", uuid_to_name);
        load_skinrestorer_dir(dir / "plugins" / "SkinsRestorer" / "skins", uuid_to_name);
        load_skinrestorer_dir(dir / "config" / "skinrestorer", uuid_to_name);
    };
    load_server_caches_in(world_dir);
    if (world_dir.has_parent_path()) {
        const auto parent = world_dir.parent_path();
        load_server_caches_in(parent);
        if (parent.has_parent_path()) {
            const auto gparent = parent.parent_path();
            load_usercache_file(gparent / "usercache.json", uuid_to_name);
            load_usercache_file(gparent / "usernamecache.json", uuid_to_name);
            load_usercache_file(gparent / "banned-players.json", uuid_to_name);
        }
    }
    if (!server_world) {
        load_local_launcher_usernames(uuid_to_name);
    }
    load_scoreboard_offline_names(world_dir, uuid_to_name);

    // Sample clock epochs ONCE outside all loops to avoid per-file ±1s jitter and 64-bit ns overflow
    const auto ft_now = std::filesystem::file_time_type::clock::now();
    const auto sys_now_sec = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    auto file_time_to_unix_sec = [&](std::filesystem::file_time_type ft) noexcept -> std::int64_t {
        const auto delta_sec = std::chrono::duration_cast<std::chrono::seconds>(ft - ft_now).count();
        return sys_now_sec + delta_sec;
    };

    std::unordered_map<std::string, std::size_t> seen_uuid_index;

    // 2. Однократно читаем level.dat: singleplayer_uuid (MC 26.1+) и Data/Player (одиночный/LAN-хост <=1.21.11).
    std::string sp_uuid_norm;
    std::optional<WorldPlayerInfo> level_sp_player;
    bool sp_player_added = false;
    {
        const auto level_dat = world_dir / "level.dat";
        if (std::filesystem::is_regular_file(level_dat, ec) && !ec) {
            nbt::ParseOptions lvl_opts{};
            lvl_opts.max_decompressed_bytes = 32ULL * 1024ULL * 1024ULL;
            lvl_opts.max_total_alloc_bytes = 64ULL * 1024ULL * 1024ULL;
            if (auto parsed = nbt::read_nbt_file(level_dat, nullptr, lvl_opts)) {
                if (const auto* root = parsed.value().tag.as_compound()) {
                    if (const auto* data = root->get_compound("Data")) {
                        if (const auto* su = data->get("singleplayer_uuid")) {
                            if (const auto* arr = su->as_int_array()) {
                                sp_uuid_norm = normalize_uuid_key(format_uuid_from_int_array(*arr));
                            } else if (const auto* s = su->as_string()) {
                                sp_uuid_norm = normalize_uuid_key(*s);
                            }
                        }
                        if (const auto* sp = data->get_compound("Player")) {
                            WorldPlayerInfo p{};
                            p.is_singleplayer = true;
                            if (parse_player_compound(*sp, p, uuid_to_name)) {
                                if (auto lp = data->get_long("LastPlayed"); lp.has_value() && *lp > 0) {
                                    p.last_modified_unix = *lp / 1000LL;
                                } else {
                                    std::error_code tec;
                                    const auto lwt = std::filesystem::last_write_time(level_dat, tec);
                                    if (!tec) p.last_modified_unix = file_time_to_unix_sec(lwt);
                                }
                                level_sp_player = std::move(p);
                            }
                        }
                    }
                }
            }
        }
    }

    // Если нет жёстких серверных маркеров и это <=1.21.11 одиночный/LAN мир, добавляем хоста из level.dat первым
    if (level_sp_player.has_value() && !hard_server && sp_uuid_norm.empty()) {
        const std::string key = normalize_uuid_key(level_sp_player->uuid);
        if (!key.empty()) {
            seen_uuid_index[key] = players.size();
        }
        players.push_back(*level_sp_player);
        sp_player_added = true;
    }

    constexpr std::size_t kMaxPlayersScan = 65536;
    constexpr std::uint64_t kMaxPlayerDatBytes = 16ULL * 1024ULL * 1024ULL;
    nbt::ParseOptions p_nbt_opts{};
    p_nbt_opts.max_decompressed_bytes = static_cast<std::size_t>(kMaxPlayerDatBytes);
    p_nbt_opts.max_total_alloc_bytes = 32ULL * 1024ULL * 1024ULL;

    auto try_read_player_nbt = [&](const std::filesystem::path& p) -> io::Result<nbt::NamedTag> {
        std::error_code sz_ec;
        if (std::filesystem::is_symlink(p, sz_ec) || sz_ec || !std::filesystem::is_regular_file(p, sz_ec) || sz_ec) {
            return io::make_error("Non-regular or symlinked playerdata file");
        }
        const auto sz = std::filesystem::file_size(p, sz_ec);
        if (sz_ec || sz == 0 || sz > kMaxPlayerDatBytes) {
            return io::make_error("Empty or oversized playerdata file");
        }
        return nbt::read_nbt_file(p, nullptr, p_nbt_opts);
    };

    auto scan_playerdata_dir = [&](const std::filesystem::path& pdata_dir) {
        std::error_code dec;
        if (!std::filesystem::is_directory(pdata_dir, dec) || dec) {
            return;
        }
        // Two passes: primary `.dat` (with `.dat_old` fallback on corruption), then orphan `.dat_old`
        std::vector<std::filesystem::path> orphan_old_files;
        for (auto it = std::filesystem::directory_iterator(
                 pdata_dir, std::filesystem::directory_options::skip_permission_denied, dec);
             !dec && it != std::filesystem::directory_iterator();
             it.increment(dec)) {
            if (players.size() >= kMaxPlayersScan) break;
            const auto& entry = *it;
            std::error_code fec;
            if (entry.is_symlink(fec) || fec || !entry.is_regular_file(fec) || fec) {
                continue;
            }
            const std::string ext = io::path_to_utf8(entry.path().extension());
            if (ext == ".dat_old") {
                if (orphan_old_files.size() < kMaxPlayersScan) {
                    orphan_old_files.push_back(entry.path());
                }
                continue;
            }
            if (ext != ".dat") {
                continue;
            }
            const std::string stem = io::path_to_utf8(entry.path().stem());
            const std::string norm_stem = normalize_uuid_key(stem);
            if (!is_strict_hex_uuid32(norm_stem) || seen_uuid_index.contains(norm_stem)) {
                continue;
            }
            std::filesystem::path used_path = entry.path();
            auto parsed = try_read_player_nbt(used_path);
            if (!parsed) {
                auto old_path = entry.path();
                old_path += "_old";
                if (auto old_parsed = try_read_player_nbt(old_path)) {
                    parsed = std::move(old_parsed);
                    used_path = std::move(old_path);
                }
            }
            if (!parsed) continue;
            const auto* root = parsed.value().tag.as_compound();
            if (root == nullptr) continue;

            WorldPlayerInfo p{};
            p.uuid = format_dashed_uuid_from_norm(norm_stem);
            p.is_singleplayer = (!sp_uuid_norm.empty() && norm_stem == sp_uuid_norm);
            if (!parse_player_compound(*root, p, uuid_to_name)) continue;

            const auto lwt = std::filesystem::last_write_time(used_path, fec);
            if (!fec) {
                p.last_modified_unix = file_time_to_unix_sec(lwt);
            }
            const std::string final_key = normalize_uuid_key(p.uuid);
            if (!final_key.empty() && seen_uuid_index.contains(final_key)) continue;
            if (!final_key.empty()) seen_uuid_index[final_key] = players.size();
            players.push_back(std::move(p));
        }

        // Second pass: recover orphan `<uuid>.dat_old` when primary `<uuid>.dat` is missing
        for (const auto& old_path : orphan_old_files) {
            if (players.size() >= kMaxPlayersScan) break;
            const std::string stem = io::path_to_utf8(old_path.stem());
            const std::string norm_stem = normalize_uuid_key(stem);
            if (!is_strict_hex_uuid32(norm_stem) || seen_uuid_index.contains(norm_stem)) {
                continue;
            }
            auto parsed = try_read_player_nbt(old_path);
            if (!parsed) continue;
            const auto* root = parsed.value().tag.as_compound();
            if (root == nullptr) continue;

            WorldPlayerInfo p{};
            p.uuid = format_dashed_uuid_from_norm(norm_stem);
            p.is_singleplayer = (!sp_uuid_norm.empty() && norm_stem == sp_uuid_norm);
            if (!parse_player_compound(*root, p, uuid_to_name)) continue;

            std::error_code tec;
            const auto lwt = std::filesystem::last_write_time(old_path, tec);
            if (!tec) p.last_modified_unix = file_time_to_unix_sec(lwt);
            const std::string final_key = normalize_uuid_key(p.uuid);
            if (!final_key.empty() && seen_uuid_index.contains(final_key)) continue;
            if (!final_key.empty()) seen_uuid_index[final_key] = players.size();
            players.push_back(std::move(p));
        }
    };

    // MC 26.1+ players/data/ имеет приоритет, затем классический playerdata/
    scan_playerdata_dir(world_dir / "players" / "data");
    scan_playerdata_dir(world_dir / "playerdata");

    // Pre-1.7.6 legacy server players stored directly as `players/<username>.dat`
    {
        const auto legacy_players_dir = world_dir / "players";
        std::error_code ldec;
        if (std::filesystem::is_directory(legacy_players_dir, ldec) && !ldec) {
            for (auto it = std::filesystem::directory_iterator(
                     legacy_players_dir, std::filesystem::directory_options::skip_permission_denied, ldec);
                 !ldec && it != std::filesystem::directory_iterator();
                 it.increment(ldec)) {
                if (players.size() >= kMaxPlayersScan) break;
                const auto& entry = *it;
                std::error_code fec;
                if (entry.is_symlink(fec) || fec || !entry.is_regular_file(fec) || fec) {
                    continue;
                }
                if (io::path_to_utf8(entry.path().extension()) != ".dat") {
                    continue;
                }
                const std::string stem = io::path_to_utf8(entry.path().stem());
                if (!is_valid_legacy_username(stem)) {
                    continue;
                }
                auto parsed = try_read_player_nbt(entry.path());
                if (!parsed) continue;
                const auto* root = parsed.value().tag.as_compound();
                if (root == nullptr) continue;

                WorldPlayerInfo p{};
                p.name = stem;
                p.original_name = stem;
                p.name_resolved = true;
                if (!parse_player_compound(*root, p, uuid_to_name)) continue;
                if (p.uuid.empty()) {
                    p.uuid = format_dashed_uuid_from_norm(compute_offline_player_uuid_v3_nodash(stem));
                    p.uuid_version = 3;
                    p.account_kind = PlayerAccountKind::Offline;
                }
                const std::string final_key = normalize_uuid_key(p.uuid);
                if (!final_key.empty() && seen_uuid_index.contains(final_key)) {
                    continue;
                }
                const auto lwt = std::filesystem::last_write_time(entry.path(), fec);
                if (!fec) p.last_modified_unix = file_time_to_unix_sec(lwt);
                if (!final_key.empty()) seen_uuid_index[final_key] = players.size();
                players.push_back(std::move(p));
            }
        }
    }

    // 3. Fallback на level.dat/Data/Player (включая LAN-хостов при >=2 файлах в playerdata/)
    if (!sp_player_added && level_sp_player.has_value()) {
        const std::string key = normalize_uuid_key(level_sp_player->uuid);
        if ((!key.empty() && !seen_uuid_index.contains(key)) ||
            (key.empty() && players.empty())) {
            if (!key.empty()) {
                seen_uuid_index[key] = players.size();
            }
            players.push_back(std::move(*level_sp_player));
        }
    }

    deduplicate_world_players(players);
    return players;
}

void deduplicate_world_players(std::vector<WorldPlayerInfo>& players) {
    if (players.size() <= 1) {
        return;
    }

    // Group resolved non-Bedrock players deterministically by trimmed lowercase ASCII nickname.
    // Idempotent, order-independent, acyclic ranking, and never collapses two distinct Online (v4) accounts!
    std::unordered_map<std::string, std::vector<std::size_t>> groups;
    groups.reserve(players.size());
    for (std::size_t i = 0; i < players.size(); ++i) {
        const auto& p = players[i];
        if (!p.name_resolved || p.is_bedrock_floodgate()) {
            continue;
        }
        const std::string trimmed = trim_ascii_ws(!p.name.empty() ? p.name : p.original_name);
        if (trimmed.empty() || is_strict_hex_uuid32(normalize_uuid_key(trimmed))) {
            continue;
        }
        groups[to_lower_ascii_str(trimmed)].push_back(i);
    }

    // Strict weak ordering (acyclic): Online (v4) > singleplayer > newest mtime > canonical UUID.
    // A newer offline/pirate .dat must NEVER delete a player's licensed Mojang Online (v4) account!
    auto better = [&](std::size_t ia, std::size_t ib) -> bool {
        const auto& a = players[ia];
        const auto& b = players[ib];
        if (a.is_online_license() != b.is_online_license()) {
            return a.is_online_license();
        }
        if (a.is_singleplayer != b.is_singleplayer) {
            return a.is_singleplayer;
        }
        if (a.last_modified_unix != b.last_modified_unix) {
            return a.last_modified_unix > b.last_modified_unix;
        }
        return normalize_uuid_key(a.uuid) < normalize_uuid_key(b.uuid);
    };

    std::vector<bool> keep(players.size(), true);
    for (const auto& [name_key, idxs] : groups) {
        (void)name_key;
        if (idxs.size() <= 1) continue;
        std::vector<std::size_t> sp_ids;
        std::vector<std::size_t> online_ids;
        std::vector<std::size_t> offline_ids;
        for (const std::size_t idx : idxs) {
            const auto& p = players[idx];
            if (p.is_online_license()) {
                online_ids.push_back(idx);
            } else if (p.is_singleplayer) {
                sp_ids.push_back(idx);
            } else if (p.is_offline_pirate()) {
                offline_ids.push_back(idx);
            }
            // PlayerAccountKind::Unknown without is_singleplayer is never merged away
        }

        // Never transitively delete distinct Mojang Online (v4) accounts (e.g. historical username swap)
        if (online_ids.size() > 1) {
            continue;
        }

        std::vector<std::size_t> mergeable;
        mergeable.reserve(sp_ids.size() + online_ids.size() + offline_ids.size());
        mergeable.insert(mergeable.end(), sp_ids.begin(), sp_ids.end());
        mergeable.insert(mergeable.end(), online_ids.begin(), online_ids.end());
        mergeable.insert(mergeable.end(), offline_ids.begin(), offline_ids.end());
        if (mergeable.size() <= 1) continue;

        const std::size_t win = *std::min_element(mergeable.begin(), mergeable.end(), better);
        for (const std::size_t idx : mergeable) {
            if (idx == win) continue;
            if (players[idx].is_singleplayer) {
                players[win].is_singleplayer = true;
            }
            if (players[win].custom_alias.empty() && !players[idx].custom_alias.empty()) {
                players[win].custom_alias = players[idx].custom_alias;
            }
            keep[idx] = false;
        }
    }

    std::vector<WorldPlayerInfo> filtered;
    filtered.reserve(players.size());
    for (std::size_t i = 0; i < players.size(); ++i) {
        if (keep[i]) {
            filtered.push_back(std::move(players[i]));
        }
    }
    players = std::move(filtered);

    // Детерминированная сортировка: одиночный игрок -> известный ник -> алфавит -> свежий mtime -> UUID
    std::sort(players.begin(), players.end(), [](const WorldPlayerInfo& a, const WorldPlayerInfo& b) {
        if (a.is_singleplayer != b.is_singleplayer) {
            return a.is_singleplayer;
        }
        if (a.name_resolved != b.name_resolved) {
            return a.name_resolved;
        }
        const std::string na = to_lower_ascii_str(a.name);
        const std::string nb = to_lower_ascii_str(b.name);
        if (na != nb) {
            return na < nb;
        }
        if (a.last_modified_unix != b.last_modified_unix) {
            return a.last_modified_unix > b.last_modified_unix;
        }
        return normalize_uuid_key(a.uuid) < normalize_uuid_key(b.uuid);
    });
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

        if (meta.has_session_state) {
            auto fin_d = [](double v, double fb) noexcept -> double {
                return std::isfinite(v) ? v : fb;
            };
            auto fin_f = [](float v, float fb) noexcept -> float {
                return std::isfinite(v) ? v : fb;
            };
            j["format_version"] = std::max(2, meta.format_version);
            const auto& cam = meta.session_camera;
            j["session_camera"] = {
                {"viewport_mode", cam.viewport_mode},
                {"pos", {fin_d(cam.pos[0], 0.0), fin_d(cam.pos[1], 80.0), fin_d(cam.pos[2], 0.0)}},
                {"yaw_deg", fin_d(cam.yaw_deg, -135.0)},
                {"pitch_deg", fin_d(cam.pitch_deg, -35.264389682754654)},
                {"top_down_yaw_deg", fin_d(cam.top_down_yaw_deg, 0.0)},
                {"fov_y_deg", fin_f(cam.fov_y_deg, 65.0f)},
                {"iso_target", {fin_d(cam.iso_target[0], 0.0), fin_d(cam.iso_target[1], 64.0), fin_d(cam.iso_target[2], 0.0)}},
                {"ortho_height", fin_d(cam.ortho_height, 48.0)},
                {"camera_speed", fin_f(cam.camera_speed, 24.0f)},
                {"walk_physics", cam.walk_physics},
                {"map_center_x", fin_d(cam.map_center_x, 0.0)},
                {"map_center_z", fin_d(cam.map_center_z, 0.0)},
                {"map_pixels_per_block", fin_d(cam.map_pixels_per_block, 3.0)},
            };

            const auto& vp = meta.session_viewport;
            j["session_viewport"] = {
                {"selection_min", {vp.selection_min.x, vp.selection_min.y, vp.selection_min.z}},
                {"selection_max", {vp.selection_max.x, vp.selection_max.y, vp.selection_max.z}},
                {"cursor_block", {vp.cursor_block.x, vp.cursor_block.y, vp.cursor_block.z}},
                {"stream_radius_chunks", vp.stream_radius_chunks},
                {"surface_render_mode", vp.surface_render_mode},
                {"stream_auto_follow_camera", vp.stream_auto_follow_camera},
                {"active_scene_whole_world", vp.active_scene_whole_world},
                {"has_loaded_3d_scene", vp.has_loaded_3d_scene},
                {"was_map_2d_loaded", vp.was_map_2d_loaded},
                {"show_grid", vp.show_grid},
                {"show_selection_box", vp.show_selection_box},
                {"enable_fog", vp.enable_fog},
                {"enable_distant_lod", vp.enable_distant_lod},
                {"lod_distance_chunks", vp.lod_distance_chunks},
                {"include_fluids", vp.include_fluids},
                {"show_barrier_blocks", vp.show_barrier_blocks},
                {"hide_plants", vp.hide_plants},
                {"hide_stone_and_deepslate", vp.hide_stone_and_deepslate},
                {"surface_margin_below", vp.surface_margin_below},
                {"only_block_substring", vp.only_block_substring},
                {"excluded_block_ids", vp.excluded_block_ids},
            };

            const auto& as = meta.session_assets;
            nlohmann::json gmods = nlohmann::json::array();
            for (const auto& m : as.global_mods) {
                gmods.push_back({{"path", m.path}, {"enabled", m.enabled}});
            }
            nlohmann::json grps = nlohmann::json::array();
            for (const auto& rp : as.global_resource_packs) {
                grps.push_back({{"path", rp.path}, {"enabled", rp.enabled}});
            }
            j["session_assets"] = {
                {"vanilla_client_jar", as.vanilla_client_jar},
                {"use_programmer_art", as.use_programmer_art},
                {"programmer_art_path", as.programmer_art_path},
                {"global_mods", std::move(gmods)},
                {"global_resource_packs", std::move(grps)},
            };

            const auto& ex = meta.session_export;
            auto safe_pos_scale = [](float s) noexcept -> float {
                return (std::isfinite(s) && s > 0.0f) ? std::clamp(s, 0.001f, 100.0f) : 1.0f;
            };
            j["session_export"] = {
                {"export_format", ex.export_format},
                {"export_preset", ex.export_preset},
                {"glb_scale", safe_pos_scale(ex.glb_scale)},
                {"glb_gutter_px", ex.glb_gutter_px},
                {"glb_embed_textures", ex.glb_embed_textures},
                {"glb_double_sided", ex.glb_double_sided},
                {"glb_split_mode", ex.glb_split_mode},
                {"glb_texture_mode", ex.glb_texture_mode},
                {"glb_rotate_y_turns", ex.glb_rotate_y_turns},
                {"glb_up_axis_z", ex.glb_up_axis_z},
                {"obj_scale", safe_pos_scale(ex.obj_scale)},
                {"obj_export_textures", ex.obj_export_textures},
                {"obj_flip_v", ex.obj_flip_v},
                {"obj_split_groups", ex.obj_split_groups},
                {"obj_split_mode", ex.obj_split_mode},
                {"obj_texture_mode", ex.obj_texture_mode},
                {"obj_atlas_gutter_px", ex.obj_atlas_gutter_px},
                {"obj_rotate_y_turns", ex.obj_rotate_y_turns},
                {"obj_up_axis_z", ex.obj_up_axis_z},
                {"schem_vanilla_only", ex.schem_vanilla_only},
                {"schem_include_be", ex.schem_include_be},
                {"schem_name", ex.schem_name},
                {"hd_width", ex.hd_width},
                {"hd_height", ex.hd_height},
                {"hd_camera_mode", ex.hd_camera_mode},
                {"hd_target_bounds", ex.hd_target_bounds},
                {"hd_quarter_turn", ex.hd_quarter_turn},
                {"hd_transparent_bg", ex.hd_transparent_bg},
            };

            j["active_edit_layer_id"] = meta.active_edit_layer_id;
            nlohmann::json layers_arr = nlohmann::json::array();
            for (const auto& l : meta.edit_layers) {
                nlohmann::json deltas_arr = nlohmann::json::array();
                for (const auto& d : l.deltas) {
                    deltas_arr.push_back({d.x, d.y, d.z, d.base_idx, d.layer_idx});
                }
                layers_arr.push_back({
                    {"id", l.id},
                    {"name", l.name},
                    {"visible", l.visible},
                    {"locked", l.locked},
                    {"has_clip_box", l.has_clip_box},
                    {"clip_min", {l.clip_min.x, l.clip_min.y, l.clip_min.z}},
                    {"clip_max", {l.clip_max.x, l.clip_max.y, l.clip_max.z}},
                    {"state_palette", l.state_palette},
                    {"deltas", std::move(deltas_arr)},
                });
            }
            j["edit_layers"] = std::move(layers_arr);
        }
        return j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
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

        auto read_bpos = [](const nlohmann::json& obj, const char* key, BlockPos& dst) {
            if (obj.contains(key) && obj[key].is_array() && obj[key].size() >= 3) {
                dst.x = obj[key][0].get<std::int32_t>();
                dst.y = obj[key][1].get<std::int32_t>();
                dst.z = obj[key][2].get<std::int32_t>();
            }
        };

        if (j.contains("session_camera") && j["session_camera"].is_object()) {
            meta.has_session_state = true;
            const auto& c = j["session_camera"];
            auto& dst = meta.session_camera;
            dst.viewport_mode = c.value("viewport_mode", 0);
            if (c.contains("pos") && c["pos"].is_array() && c["pos"].size() >= 3) {
                for (std::size_t i = 0; i < 3; ++i) {
                    if (c["pos"][i].is_number()) {
                        const double v = c["pos"][i].get<double>();
                        if (std::isfinite(v)) dst.pos[i] = v;
                    }
                }
            }
            auto safe_d = [](const nlohmann::json& obj, const char* k, double fb) -> double {
                auto it = obj.find(k);
                if (it == obj.end() || !it->is_number()) return fb;
                const double v = it->get<double>();
                return std::isfinite(v) ? v : fb;
            };
            auto safe_f = [](const nlohmann::json& obj, const char* k, float fb) -> float {
                auto it = obj.find(k);
                if (it == obj.end() || !it->is_number()) return fb;
                const double d = it->get<double>();
                if (!std::isfinite(d) || std::fabs(d) > static_cast<double>(std::numeric_limits<float>::max())) {
                    return fb;
                }
                return static_cast<float>(d);
            };
            dst.yaw_deg = safe_d(c, "yaw_deg", -135.0);
            dst.pitch_deg = safe_d(c, "pitch_deg", -35.264389682754654);
            dst.top_down_yaw_deg = safe_d(c, "top_down_yaw_deg", 0.0);
            dst.fov_y_deg = safe_f(c, "fov_y_deg", 65.0f);
            if (c.contains("iso_target") && c["iso_target"].is_array() && c["iso_target"].size() >= 3) {
                for (std::size_t i = 0; i < 3; ++i) {
                    if (c["iso_target"][i].is_number()) {
                        const double v = c["iso_target"][i].get<double>();
                        if (std::isfinite(v)) dst.iso_target[i] = v;
                    }
                }
            }
            dst.ortho_height = safe_d(c, "ortho_height", 48.0);
            dst.camera_speed = safe_f(c, "camera_speed", 24.0f);
            dst.walk_physics = (c.contains("walk_physics") && c["walk_physics"].is_boolean()) ? c["walk_physics"].get<bool>() : false;
            dst.map_center_x = safe_d(c, "map_center_x", 0.0);
            dst.map_center_z = safe_d(c, "map_center_z", 0.0);
            dst.map_pixels_per_block = safe_d(c, "map_pixels_per_block", 3.0);
        }

        if (j.contains("session_viewport") && j["session_viewport"].is_object()) {
            meta.has_session_state = true;
            const auto& v = j["session_viewport"];
            auto& dst = meta.session_viewport;
            read_bpos(v, "selection_min", dst.selection_min);
            read_bpos(v, "selection_max", dst.selection_max);
            read_bpos(v, "cursor_block", dst.cursor_block);
            dst.stream_radius_chunks = v.value("stream_radius_chunks", 16);
            dst.surface_render_mode = v.value("surface_render_mode", 0);
            dst.stream_auto_follow_camera = v.value("stream_auto_follow_camera", false);
            dst.active_scene_whole_world = v.value("active_scene_whole_world", false);
            dst.has_loaded_3d_scene = v.value("has_loaded_3d_scene", false);
            dst.was_map_2d_loaded = v.value("was_map_2d_loaded", false);
            dst.show_grid = v.value("show_grid", true);
            dst.show_selection_box = v.value("show_selection_box", true);
            dst.enable_fog = v.value("enable_fog", false);
            dst.enable_distant_lod = v.value("enable_distant_lod", true);
            dst.lod_distance_chunks = v.value("lod_distance_chunks", 20);
            dst.include_fluids = v.value("include_fluids", true);
            dst.show_barrier_blocks = v.value("show_barrier_blocks", true);
            dst.hide_plants = v.value("hide_plants", false);
            dst.hide_stone_and_deepslate = v.value("hide_stone_and_deepslate", false);
            dst.surface_margin_below = v.value("surface_margin_below", 8);
            dst.only_block_substring = v.value("only_block_substring", std::string{});
            if (v.contains("excluded_block_ids") && v["excluded_block_ids"].is_array()) {
                for (const auto& bid : v["excluded_block_ids"]) {
                    if (bid.is_string()) {
                        dst.excluded_block_ids.push_back(bid.get<std::string>());
                    }
                }
            }
        }

        if (j.contains("session_assets") && j["session_assets"].is_object()) {
            meta.has_session_state = true;
            const auto& a = j["session_assets"];
            auto& dst = meta.session_assets;
            dst.vanilla_client_jar = a.value("vanilla_client_jar", std::string{});
            dst.use_programmer_art = a.value("use_programmer_art", false);
            dst.programmer_art_path = a.value("programmer_art_path", std::string{});
            auto read_sub_assets = [&](const char* key, std::vector<MmepLocalAssetEntry>& out_vec) {
                if (!a.contains(key) || !a[key].is_array()) return;
                for (const auto& item : a[key]) {
                    if (!item.is_object() || !item.contains("path") || !item["path"].is_string()) continue;
                    MmepLocalAssetEntry e{};
                    e.path = item["path"].get<std::string>();
                    e.enabled = item.value("enabled", true);
                    if (!e.path.empty()) out_vec.push_back(std::move(e));
                }
            };
            read_sub_assets("global_mods", dst.global_mods);
            read_sub_assets("global_resource_packs", dst.global_resource_packs);
        }

        if (j.contains("session_export") && j["session_export"].is_object()) {
            meta.has_session_state = true;
            const auto& e = j["session_export"];
            auto& dst = meta.session_export;
            auto safe_scale = [&](const char* k, float fb) noexcept -> float {
                auto it = e.find(k);
                if (it == e.end() || !it->is_number()) return fb;
                const double d = it->get<double>();
                if (!std::isfinite(d) || d <= 0.0) return fb;
                return static_cast<float>(std::clamp(d, 0.001, 100.0));
            };
            dst.export_format = std::clamp(e.value("export_format", 0), 0, 3);
            dst.export_preset = std::clamp(e.value("export_preset", 0), 0, 8);
            dst.glb_scale = safe_scale("glb_scale", 1.0f);
            dst.glb_gutter_px = std::clamp(e.value("glb_gutter_px", 4), 0, 8);
            dst.glb_embed_textures = e.value("glb_embed_textures", true);
            dst.glb_double_sided = e.value("glb_double_sided", true);
            dst.glb_split_mode = std::clamp(e.value("glb_split_mode", 0), 0, 2);
            dst.glb_texture_mode = std::clamp(e.value("glb_texture_mode", 0), 0, 2);
            dst.glb_rotate_y_turns = ((e.value("glb_rotate_y_turns", 0) % 4) + 4) % 4;
            dst.glb_up_axis_z = e.value("glb_up_axis_z", false);
            dst.obj_scale = safe_scale("obj_scale", 1.0f);
            dst.obj_export_textures = e.value("obj_export_textures", true);
            dst.obj_flip_v = e.value("obj_flip_v", true);
            dst.obj_split_groups = e.value("obj_split_groups", true);
            // Backwards compatibility: older .mmep files stored `obj_split_groups` without `obj_split_mode`
            dst.obj_split_mode = std::clamp(e.value("obj_split_mode", dst.obj_split_groups ? 1 : 0), 0, 2);
            dst.obj_texture_mode = std::clamp(e.value("obj_texture_mode", dst.obj_export_textures ? 1 : 2), 0, 2);
            dst.obj_atlas_gutter_px = std::clamp(e.value("obj_atlas_gutter_px", 4), 0, 8);
            dst.obj_rotate_y_turns = ((e.value("obj_rotate_y_turns", 0) % 4) + 4) % 4;
            dst.obj_up_axis_z = e.value("obj_up_axis_z", false);
            dst.schem_vanilla_only = e.value("schem_vanilla_only", false);
            dst.schem_include_be = e.value("schem_include_be", true);
            dst.schem_name = e.value("schem_name", std::string("mmep_export"));
            dst.hd_width = std::clamp(e.value("hd_width", 3840U), 64U, 16384U);
            dst.hd_height = std::clamp(e.value("hd_height", 2160U), 64U, 16384U);
            dst.hd_camera_mode = std::clamp(e.value("hd_camera_mode", 0), 0, 2);
            dst.hd_target_bounds = std::clamp(e.value("hd_target_bounds", 0), 0, 2);
            dst.hd_quarter_turn = ((e.value("hd_quarter_turn", 0) % 4) + 4) % 4;
            dst.hd_transparent_bg = e.value("hd_transparent_bg", true);
        }

        if (j.contains("active_edit_layer_id") && j["active_edit_layer_id"].is_number_unsigned()) {
            meta.active_edit_layer_id = j["active_edit_layer_id"].get<std::uint64_t>();
        }
        if (j.contains("edit_layers") && j["edit_layers"].is_array()) {
            meta.has_session_state = true;
            for (const auto& item : j["edit_layers"]) {
                if (!item.is_object()) continue;
                MmepSavedEditLayer l{};
                l.id = item.value("id", std::uint64_t{0});
                l.name = item.value("name", std::string{});
                l.visible = item.value("visible", true);
                l.locked = item.value("locked", false);
                l.has_clip_box = item.value("has_clip_box", false);
                read_bpos(item, "clip_min", l.clip_min);
                read_bpos(item, "clip_max", l.clip_max);
                if (item.contains("state_palette") && item["state_palette"].is_array()) {
                    for (const auto& s : item["state_palette"]) {
                        if (s.is_string()) {
                            l.state_palette.push_back(s.get<std::string>());
                        }
                    }
                }
                if (item.contains("deltas") && item["deltas"].is_array()) {
                    l.deltas.reserve(item["deltas"].size());
                    for (const auto& d : item["deltas"]) {
                        if (!d.is_array() || d.size() < 5) continue;
                        MmepSavedLayerDelta sd{};
                        sd.x = d[0].get<std::int32_t>();
                        sd.y = d[1].get<std::int32_t>();
                        sd.z = d[2].get<std::int32_t>();
                        sd.base_idx = d[3].get<std::uint32_t>();
                        sd.layer_idx = d[4].get<std::uint32_t>();
                        l.deltas.push_back(sd);
                    }
                }
                meta.edit_layers.push_back(std::move(l));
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
    constexpr std::size_t kMaxMmepProjectBytes = 32ULL * 1024ULL * 1024ULL;
    auto bytes = io::read_file_bytes(mmep_path, kMaxMmepProjectBytes);
    if (!bytes) {
        return io::make_error("Cannot read .mmep file: " + bytes.error().message);
    }
    const std::string_view sv(
        reinterpret_cast<const char*>(bytes.value().data()),
        bytes.value().size());
    return parse_mmep_metadata(sv);
}

} // namespace mmep::world
