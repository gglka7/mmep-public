// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mesher_extras.hpp"

#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mmep::mesher::detail {
namespace {

constexpr std::size_t kMaxProceduralHeads = 256;
constexpr std::size_t kMaxProceduralSigns = 512;

std::uint64_t fnv1a_64(std::string_view sv) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : sv) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

std::string to_hex_64(std::uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    return std::string(buf, 16);
}

bool is_safe_hex_hash(std::string_view sv) noexcept {
    if (sv.size() < 16 || sv.size() > 128) {
        return false;
    }
    for (unsigned char c : sv) {
        if (!std::isxdigit(c)) {
            return false;
        }
    }
    return true;
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::vector<std::filesystem::path> discover_local_skin_dirs() {
    std::vector<std::filesystem::path> dirs;
    auto push_if_exists = [&](const std::filesystem::path& p) {
        if (p.empty()) return;
        std::error_code ec;
        if (std::filesystem::is_directory(p, ec) && !ec) {
            for (const auto& ex : dirs) {
                if (ex == p) return;
            }
            dirs.push_back(p);
        }
    };

    if (const std::string env_skins = io::get_env_utf8("MMEP_SKINS_DIR"); !env_skins.empty()) {
        push_if_exists(io::path_from_utf8(env_skins));
    }

#ifdef _WIN32
    if (const std::string appdata = io::get_env_utf8("APPDATA"); !appdata.empty()) {
        const auto ad = io::path_from_utf8(appdata);
        push_if_exists(ad / ".minecraft" / "assets" / "skins");
        push_if_exists(ad / "PrismLauncher" / "assets" / "skins");
        push_if_exists(ad / "PolyMC" / "assets" / "skins");
        push_if_exists(ad / "MultiMC" / "assets" / "skins");
        push_if_exists(ad / "ATLauncher" / "assets" / "skins");
        push_if_exists(ad / "ModrinthApp" / "meta" / "assets" / "skins");
        push_if_exists(ad / "com.modrinth.theseus" / "meta" / "assets" / "skins");
    }
    if (const std::string userprof = io::get_env_utf8("USERPROFILE"); !userprof.empty()) {
        const auto up = io::path_from_utf8(userprof);
        push_if_exists(up / "curseforge" / "minecraft" / "Install" / "assets" / "skins");
        push_if_exists(up / "AppData" / "Roaming" / ".tlauncher" / "legacy" / "Minecraft" / "game" / "assets" / "skins");
    }
#elif defined(__APPLE__)
    if (const std::string home = io::get_env_utf8("HOME"); !home.empty()) {
        const auto h = io::path_from_utf8(home);
        const auto app_sup = h / "Library" / "Application Support";
        push_if_exists(app_sup / "minecraft" / "assets" / "skins");
        push_if_exists(app_sup / "PrismLauncher" / "assets" / "skins");
        push_if_exists(app_sup / "PolyMC" / "assets" / "skins");
        push_if_exists(app_sup / "MultiMC" / "assets" / "skins");
        push_if_exists(app_sup / "ATLauncher" / "assets" / "skins");
        push_if_exists(app_sup / "ModrinthApp" / "meta" / "assets" / "skins");
        push_if_exists(app_sup / "com.modrinth.theseus" / "meta" / "assets" / "skins");
        push_if_exists(h / "Documents" / "curseforge" / "minecraft" / "Install" / "assets" / "skins");
    }
#else
    if (const std::string home = io::get_env_utf8("HOME"); !home.empty()) {
        const auto h = io::path_from_utf8(home);
        push_if_exists(h / ".minecraft" / "assets" / "skins");
        push_if_exists(h / ".local" / "share" / "PrismLauncher" / "assets" / "skins");
        push_if_exists(h / ".local" / "share" / "PolyMC" / "assets" / "skins");
        push_if_exists(h / ".local" / "share" / "MultiMC" / "assets" / "skins");
        push_if_exists(h / ".local" / "share" / "ATLauncher" / "assets" / "skins");
        push_if_exists(h / ".local" / "share" / "ModrinthApp" / "meta" / "assets" / "skins");
        push_if_exists(h / ".local" / "share" / "com.modrinth.theseus" / "meta" / "assets" / "skins");
        push_if_exists(h / ".config" / "ModrinthApp" / "meta" / "assets" / "skins");
        push_if_exists(h / ".var" / "app" / "org.prismlauncher.PrismLauncher" / "data" / "PrismLauncher" / "assets" / "skins");
        push_if_exists(h / ".var" / "app" / "org.polymc.PolyMC" / "data" / "PolyMC" / "assets" / "skins");
        push_if_exists(h / ".var" / "app" / "com.modrinth.ModrinthApp" / "data" / "ModrinthApp" / "meta" / "assets" / "skins");
        push_if_exists(h / ".var" / "app" / "com.modrinth.ModrinthApp" / "data" / "com.modrinth.theseus" / "meta" / "assets" / "skins");
    }
    if (const std::string xdg = io::get_env_utf8("XDG_DATA_HOME"); !xdg.empty()) {
        const auto xd = io::path_from_utf8(xdg);
        push_if_exists(xd / "PrismLauncher" / "assets" / "skins");
        push_if_exists(xd / "PolyMC" / "assets" / "skins");
        push_if_exists(xd / "ModrinthApp" / "meta" / "assets" / "skins");
        push_if_exists(xd / "com.modrinth.theseus" / "meta" / "assets" / "skins");
    }
#endif
    return dirs;
}

std::string extract_skin_hash_from_base64_value(std::string_view b64) {
    const std::string decoded = decode_base64_ascii(b64);
    if (decoded.empty()) {
        return {};
    }
    const auto j = nlohmann::json::parse(decoded, nullptr, false);
    if (!j.is_object() || !j.contains("textures") || !j["textures"].is_object()) {
        return {};
    }
    const auto& texs = j["textures"];
    if (!texs.contains("SKIN") || !texs["SKIN"].is_object()) {
        return {};
    }
    const auto& skin = texs["SKIN"];
    if (!skin.contains("url") || !skin["url"].is_string()) {
        return {};
    }
    const std::string url = skin["url"].get<std::string>();
    if (url.empty()) {
        return {};
    }
    std::string_view sv = url;
    if (const auto q = sv.find('?'); q != std::string_view::npos) {
        sv = sv.substr(0, q);
    }
    const auto slash = sv.rfind('/');
    if (slash == std::string_view::npos || slash + 1 >= sv.size()) {
        return {};
    }
    std::string hash = to_lower_ascii(sv.substr(slash + 1));
    if (hash.ends_with(".png")) {
        hash.resize(hash.size() - 4);
    }
    return is_safe_hex_hash(hash) ? hash : std::string{};
}

// Composites the Minecraft player skin hat overlay (32..64, 0..16) onto the base head (0..32, 0..16)
// so 3D player_head blocks render hair, glasses, helmets, and decorative custom head details faithfully.
void composite_skin_hat_onto_head(std::vector<std::uint8_t>& rgba, int w, int h) noexcept {
    if (w < 64 || h < 32 || (w % 64) != 0) {
        return;
    }
    const int scale = w / 64;
    const int head_w = 32 * scale;
    const int head_h = 16 * scale;
    if (head_w * 2 > w || head_h > h) {
        return;
    }
    // Check whether the hat region actually has alpha variation (some legacy skins fill hat with solid opaque)
    bool has_transparent_hat = false;
    bool has_visible_hat = false;
    for (int y = 0; y < head_h; ++y) {
        for (int x = 0; x < head_w; ++x) {
            const std::size_t si = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x + head_w)) * 4ULL;
            const std::uint8_t a = rgba[si + 3];
            if (a < 240) has_transparent_hat = true;
            if (a >= 16) has_visible_hat = true;
        }
    }
    if (!has_visible_hat || !has_transparent_hat) {
        return;
    }

    for (int y = 0; y < head_h; ++y) {
        for (int x = 0; x < head_w; ++x) {
            const std::size_t si = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x + head_w)) * 4ULL;
            const std::size_t di = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x)) * 4ULL;
            const float sa = static_cast<float>(rgba[si + 3]) / 255.0f;
            if (sa <= 0.01f) {
                continue;
            }
            const float inv = 1.0f - sa;
            rgba[di + 0] = static_cast<std::uint8_t>(std::clamp(rgba[si + 0] * sa + rgba[di + 0] * inv, 0.0f, 255.0f));
            rgba[di + 1] = static_cast<std::uint8_t>(std::clamp(rgba[si + 1] * sa + rgba[di + 1] * inv, 0.0f, 255.0f));
            rgba[di + 2] = static_cast<std::uint8_t>(std::clamp(rgba[si + 2] * sa + rgba[di + 2] * inv, 0.0f, 255.0f));
            rgba[di + 3] = 255U;
        }
    }
}

std::array<std::uint8_t, 4> sign_color_rgba(std::string_view c) noexcept {
    const std::string lc = to_lower_ascii(c);
    if (lc == "white")      return {255, 255, 255, 255};
    if (lc == "orange")     return {249, 128, 29, 255};
    if (lc == "magenta")    return {199, 78, 189, 255};
    if (lc == "light_blue") return {58, 179, 218, 255};
    if (lc == "yellow")     return {254, 216, 61, 255};
    if (lc == "lime")       return {128, 199, 31, 255};
    if (lc == "pink")       return {243, 139, 170, 255};
    if (lc == "gray")       return {71, 79, 82, 255};
    if (lc == "light_gray") return {157, 157, 151, 255};
    if (lc == "cyan")       return {22, 156, 156, 255};
    if (lc == "purple")     return {137, 50, 184, 255};
    if (lc == "blue")       return {60, 68, 170, 255};
    if (lc == "brown")      return {131, 84, 50, 255};
    if (lc == "green")      return {94, 124, 22, 255};
    if (lc == "red")        return {176, 46, 38, 255};
    if (lc == "black")      return {18, 16, 14, 255};
    // Legacy § color names
    if (lc == "dark_blue")    return {0, 0, 170, 255};
    if (lc == "dark_green")   return {0, 170, 0, 255};
    if (lc == "dark_aqua")    return {0, 170, 170, 255};
    if (lc == "dark_red")     return {170, 0, 0, 255};
    if (lc == "dark_purple")  return {170, 0, 170, 255};
    if (lc == "gold")         return {255, 170, 0, 255};
    if (lc == "dark_gray")    return {85, 85, 85, 255};
    if (lc == "aqua")         return {85, 255, 255, 255};
    if (lc == "light_purple") return {255, 85, 255, 255};
    if (lc.size() == 7 && lc[0] == '#') {
        auto hex2 = [](char a, char b) -> std::uint8_t {
            auto d = [](char x) -> int {
                if (x >= '0' && x <= '9') return x - '0';
                if (x >= 'a' && x <= 'f') return 10 + (x - 'a');
                return 0;
            };
            return static_cast<std::uint8_t>((d(a) << 4) | d(b));
        };
        return {hex2(lc[1], lc[2]), hex2(lc[3], lc[4]), hex2(lc[5], lc[6]), 255};
    }
    return {18, 16, 14, 255};
}

char named_color_to_section_code(std::string_view name) noexcept {
    if (name == "black")        return '0';
    if (name == "dark_blue")    return '1';
    if (name == "dark_green")   return '2';
    if (name == "dark_aqua")    return '3';
    if (name == "dark_red")     return '4';
    if (name == "dark_purple")  return '5';
    if (name == "gold")         return '6';
    if (name == "gray")         return '7';
    if (name == "dark_gray")    return '8';
    if (name == "blue")         return '9';
    if (name == "green")        return 'a';
    if (name == "aqua")         return 'b';
    if (name == "red")          return 'c';
    if (name == "light_purple") return 'd';
    if (name == "yellow")       return 'e';
    if (name == "white")        return 'f';
    return '\0';
}

bool section_code_to_rgb(char code, std::array<std::uint8_t, 4>& out) noexcept {
    switch (static_cast<char>(std::tolower(static_cast<unsigned char>(code)))) {
        case '0': out = {18, 16, 14, 255};    return true;
        case '1': out = {0, 0, 170, 255};     return true;
        case '2': out = {0, 170, 0, 255};     return true;
        case '3': out = {0, 170, 170, 255};   return true;
        case '4': out = {170, 0, 0, 255};     return true;
        case '5': out = {170, 0, 170, 255};   return true;
        case '6': out = {255, 170, 0, 255};   return true;
        case '7': out = {170, 170, 170, 255}; return true;
        case '8': out = {85, 85, 85, 255};    return true;
        case '9': out = {85, 85, 255, 255};   return true;
        case 'a': out = {85, 255, 85, 255};   return true;
        case 'b': out = {85, 255, 255, 255};  return true;
        case 'c': out = {255, 85, 85, 255};   return true;
        case 'd': out = {255, 85, 255, 255};  return true;
        case 'e': out = {255, 255, 85, 255};  return true;
        case 'f': out = {255, 255, 255, 255}; return true;
        default: return false;
    }
}

void append_section_code(std::string& out, char code) {
    out.push_back(static_cast<char>(0xC2));
    out.push_back(static_cast<char>(0xA7));
    out.push_back(code);
}

constexpr std::size_t kMaxSignLineBytes = 512;

void append_bounded(std::string& out, std::string_view chunk) {
    if (out.size() >= kMaxSignLineBytes || chunk.empty()) return;
    const std::size_t avail = kMaxSignLineBytes - out.size();
    out.append(chunk.substr(0, avail));
}

void flatten_json_text_component(const nlohmann::json& j, std::string& out, int depth = 0) {
    if (depth > 12 || out.size() >= kMaxSignLineBytes) return;
    if (j.is_string()) {
        append_bounded(out, j.get_ref<const std::string&>());
        return;
    }
    if (j.is_array()) {
        for (const auto& elem : j) {
            if (out.size() >= kMaxSignLineBytes) break;
            flatten_json_text_component(elem, out, depth + 1);
        }
        return;
    }
    if (!j.is_object()) {
        return;
    }
    if (j.contains("color") && j["color"].is_string()) {
        const char c = named_color_to_section_code(j["color"].get<std::string>());
        if (c != '\0') append_section_code(out, c);
    }
    auto json_flag_true = [](const nlohmann::json& obj, const char* key) -> bool {
        auto it = obj.find(key);
        if (it == obj.end()) return false;
        if (it->is_boolean()) return it->get<bool>();
        if (it->is_string()) {
            const auto& s = it->get_ref<const std::string&>();
            return s == "true" || s == "1";
        }
        if (it->is_number_integer()) return it->get<std::int64_t>() != 0;
        return false;
    };
    if (json_flag_true(j, "bold")) append_section_code(out, 'l');
    if (json_flag_true(j, "italic")) append_section_code(out, 'o');
    if (j.contains("text") && j["text"].is_string()) {
        append_bounded(out, j["text"].get_ref<const std::string&>());
    } else if (j.contains("translate") && j["translate"].is_string()) {
        append_bounded(out, j["translate"].get_ref<const std::string&>());
    }
    if (j.contains("extra") && j["extra"].is_array()) {
        for (const auto& ex : j["extra"]) {
            if (out.size() >= kMaxSignLineBytes) break;
            flatten_json_text_component(ex, out, depth + 1);
        }
    }
}

void flatten_nbt_text_component(const nbt::NbtTag& tag, std::string& out, int depth = 0) {
    if (depth > 12 || out.size() >= kMaxSignLineBytes) return;
    if (const auto* s = tag.as_string()) {
        std::string_view sv = *s;
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
        if (!sv.empty() && (sv.front() == '{' || sv.front() == '[' || sv.front() == '"')) {
            const auto parsed = nlohmann::json::parse(sv, nullptr, false);
            if (!parsed.is_discarded()) {
                flatten_json_text_component(parsed, out, depth + 1);
                return;
            }
        }
        append_bounded(out, *s);
        return;
    }
    if (const auto* list = tag.as_list()) {
        for (const auto& item : list->items) {
            if (out.size() >= kMaxSignLineBytes) break;
            flatten_nbt_text_component(item, out, depth + 1);
        }
        return;
    }
    if (const auto* comp = tag.as_compound()) {
        if (const auto* col = comp->get_string("color")) {
            const char c = named_color_to_section_code(*col);
            if (c != '\0') append_section_code(out, c);
        }
        auto read_flag = [&](const char* key) noexcept -> bool {
            if (auto b = comp->get_byte(key); b.has_value()) return *b != 0;
            if (auto i = comp->get_int(key); i.has_value()) return *i != 0;
            return false;
        };
        if (read_flag("bold")) append_section_code(out, 'l');
        if (read_flag("italic")) append_section_code(out, 'o');
        if (const auto* txt = comp->get_string("text")) {
            append_bounded(out, *txt);
        } else if (const auto* tr = comp->get_string("translate")) {
            append_bounded(out, *tr);
        }
        if (const auto* extra = comp->get("extra")) {
            flatten_nbt_text_component(*extra, out, depth + 1);
        }
    }
}

std::uint32_t next_utf8_codepoint(std::string_view s, std::size_t& idx) noexcept {
    if (idx >= s.size()) return 0;
    const unsigned char c0 = static_cast<unsigned char>(s[idx++]);
    if (c0 < 0x80) return c0;
    if ((c0 & 0xE0) == 0xC0 && idx < s.size()) {
        const unsigned char c1 = static_cast<unsigned char>(s[idx++]);
        return ((c0 & 0x1FU) << 6U) | (c1 & 0x3FU);
    }
    if ((c0 & 0xF0) == 0xE0 && idx + 1 < s.size()) {
        const unsigned char c1 = static_cast<unsigned char>(s[idx++]);
        const unsigned char c2 = static_cast<unsigned char>(s[idx++]);
        return ((c0 & 0x0FU) << 12U) | ((c1 & 0x3FU) << 6U) | (c2 & 0x3FU);
    }
    if ((c0 & 0xF8) == 0xF0 && idx + 2 < s.size()) {
        const unsigned char c1 = static_cast<unsigned char>(s[idx++]);
        const unsigned char c2 = static_cast<unsigned char>(s[idx++]);
        const unsigned char c3 = static_cast<unsigned char>(s[idx++]);
        return ((c0 & 0x07U) << 18U) | ((c1 & 0x3FU) << 12U) | ((c2 & 0x3FU) << 6U) | (c3 & 0x3FU);
    }
    return '?';
}

// Clean-room 5x7 bitmap glyphs (5 bits wide, 7 rows tall, MSB=leftmost bit 0x10)
// for printable ASCII and full Russian Cyrillic (А-Я, а-я, Ё, ё).
struct BitmapGlyph5x7 {
    std::array<std::uint8_t, 7> rows{0, 0, 0, 0, 0, 0, 0};
    int width = 5;
};

BitmapGlyph5x7 fallback_glyph_5x7(std::uint32_t cp) noexcept {
    // Normalize lowercase Cyrillic to uppercase-like compact 5x7 shapes where appropriate,
    // with distinct readable glyphs for all 33 Russian letters + ASCII!
    switch (cp) {
        case ' ': return {{0,0,0,0,0,0,0}, 3};
        case '!': return {{0x04,0x04,0x04,0x04,0x04,0x00,0x04}, 2};
        case '"': return {{0x0A,0x0A,0x00,0x00,0x00,0x00,0x00}, 4};
        case '#': return {{0x0A,0x1F,0x0A,0x0A,0x1F,0x0A,0x00}, 5};
        case '$': return {{0x04,0x0F,0x14,0x0E,0x05,0x1E,0x04}, 5};
        case '%': return {{0x19,0x19,0x02,0x04,0x08,0x13,0x13}, 5};
        case '&': return {{0x0C,0x12,0x14,0x08,0x15,0x12,0x0D}, 5};
        case '\'': return {{0x04,0x04,0x00,0x00,0x00,0x00,0x00}, 2};
        case '(': return {{0x02,0x04,0x08,0x08,0x08,0x04,0x02}, 4};
        case ')': return {{0x08,0x04,0x02,0x02,0x02,0x04,0x08}, 4};
        case '*': return {{0x00,0x04,0x15,0x0E,0x15,0x04,0x00}, 5};
        case '+': return {{0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, 5};
        case ',': return {{0x00,0x00,0x00,0x00,0x00,0x04,0x08}, 3};
        case '-': return {{0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, 5};
        case '.': return {{0x00,0x00,0x00,0x00,0x00,0x00,0x04}, 2};
        case '/': return {{0x01,0x02,0x02,0x04,0x08,0x08,0x10}, 5};
        case '0': return {{0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, 5};
        case '1': return {{0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, 4};
        case '2': return {{0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, 5};
        case '3': return {{0x0E,0x11,0x01,0x06,0x01,0x11,0x0E}, 5};
        case '4': return {{0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, 5};
        case '5': return {{0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, 5};
        case '6': return {{0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, 5};
        case '7': return {{0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, 5};
        case '8': return {{0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, 5};
        case '9': return {{0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, 5};
        case ':': return {{0x00,0x00,0x04,0x00,0x00,0x04,0x00}, 2};
        case ';': return {{0x00,0x00,0x04,0x00,0x00,0x04,0x08}, 3};
        case '<': return {{0x02,0x04,0x08,0x10,0x08,0x04,0x02}, 4};
        case '=': return {{0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}, 5};
        case '>': return {{0x08,0x04,0x02,0x01,0x02,0x04,0x08}, 4};
        case '?': return {{0x0E,0x11,0x01,0x06,0x04,0x00,0x04}, 5};
        case '@': return {{0x0E,0x11,0x17,0x15,0x17,0x10,0x0E}, 5};
        case 'A': case 'a': return {{0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, 5};
        case 'B': case 'b': return {{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, 5};
        case 'C': case 'c': return {{0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, 5};
        case 'D': case 'd': return {{0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, 5};
        case 'E': case 'e': return {{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, 5};
        case 'F': case 'f': return {{0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, 5};
        case 'G': case 'g': return {{0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, 5};
        case 'H': case 'h': return {{0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, 5};
        case 'I': case 'i': return {{0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, 3};
        case 'J': case 'j': return {{0x07,0x02,0x02,0x02,0x12,0x12,0x0C}, 5};
        case 'K': case 'k': return {{0x11,0x12,0x14,0x18,0x14,0x12,0x11}, 5};
        case 'L': case 'l': return {{0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, 5};
        case 'M': case 'm': return {{0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, 5};
        case 'N': case 'n': return {{0x11,0x19,0x15,0x13,0x11,0x11,0x11}, 5};
        case 'O': case 'o': return {{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, 5};
        case 'P': case 'p': return {{0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, 5};
        case 'Q': case 'q': return {{0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, 5};
        case 'R': case 'r': return {{0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, 5};
        case 'S': case 's': return {{0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, 5};
        case 'T': case 't': return {{0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, 5};
        case 'U': case 'u': return {{0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, 5};
        case 'V': case 'v': return {{0x11,0x11,0x11,0x11,0x0A,0x0A,0x04}, 5};
        case 'W': case 'w': return {{0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, 5};
        case 'X': case 'x': return {{0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, 5};
        case 'Y': case 'y': return {{0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, 5};
        case 'Z': case 'z': return {{0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, 5};
        case '[': return {{0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}, 4};
        case ']': return {{0x0E,0x02,0x02,0x02,0x02,0x02,0x0E}, 4};
        case '_': return {{0x00,0x00,0x00,0x00,0x00,0x00,0x1F}, 5};

        // Full Russian Cyrillic (А-Я U+0410..U+042F, а-я U+0430..U+044F, Ё U+0401, ё U+0451)
        case 0x0410: case 0x0430: return {{0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, 5}; // А
        case 0x0411: case 0x0431: return {{0x1F,0x10,0x10,0x1E,0x11,0x11,0x1E}, 5}; // Б
        case 0x0412: case 0x0432: return {{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, 5}; // В
        case 0x0413: case 0x0433: return {{0x1F,0x10,0x10,0x10,0x10,0x10,0x10}, 5}; // Г
        case 0x0414: case 0x0434: return {{0x06,0x0A,0x0A,0x0A,0x0A,0x1F,0x11}, 5}; // Д
        case 0x0415: case 0x0435: return {{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, 5}; // Е
        case 0x0401: case 0x0451: return {{0x0A,0x1F,0x10,0x1E,0x10,0x10,0x1F}, 5}; // Ё
        case 0x0416: case 0x0436: return {{0x15,0x15,0x0E,0x04,0x0E,0x15,0x15}, 5}; // Ж
        case 0x0417: case 0x0437: return {{0x0E,0x11,0x01,0x06,0x01,0x11,0x0E}, 5}; // З
        case 0x0418: case 0x0438: return {{0x11,0x11,0x13,0x15,0x19,0x11,0x11}, 5}; // И
        case 0x0419: case 0x0439: return {{0x0E,0x11,0x13,0x15,0x19,0x11,0x11}, 5}; // Й
        case 0x041A: case 0x043A: return {{0x11,0x12,0x14,0x18,0x14,0x12,0x11}, 5}; // К
        case 0x041B: case 0x043B: return {{0x07,0x09,0x09,0x09,0x09,0x09,0x11}, 5}; // Л
        case 0x041C: case 0x043C: return {{0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, 5}; // М
        case 0x041D: case 0x043D: return {{0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, 5}; // Н
        case 0x041E: case 0x043E: return {{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, 5}; // О
        case 0x041F: case 0x043F: return {{0x1F,0x11,0x11,0x11,0x11,0x11,0x11}, 5}; // П
        case 0x0420: case 0x0440: return {{0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, 5}; // Р
        case 0x0421: case 0x0441: return {{0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, 5}; // С
        case 0x0422: case 0x0442: return {{0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, 5}; // Т
        case 0x0423: case 0x0443: return {{0x11,0x11,0x11,0x0F,0x01,0x11,0x0E}, 5}; // У
        case 0x0424: case 0x0444: return {{0x04,0x0E,0x15,0x15,0x15,0x0E,0x04}, 5}; // Ф
        case 0x0425: case 0x0445: return {{0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, 5}; // Х
        case 0x0426: case 0x0446: return {{0x12,0x12,0x12,0x12,0x12,0x1F,0x01}, 5}; // Ц
        case 0x0427: case 0x0447: return {{0x11,0x11,0x11,0x0F,0x01,0x01,0x01}, 5}; // Ч
        case 0x0428: case 0x0448: return {{0x15,0x15,0x15,0x15,0x15,0x15,0x1F}, 5}; // Ш
        case 0x0429: case 0x0449: return {{0x15,0x15,0x15,0x15,0x15,0x1F,0x01}, 5}; // Щ
        case 0x042A: case 0x044A: return {{0x18,0x08,0x08,0x0E,0x09,0x09,0x0E}, 5}; // Ъ
        case 0x042B: case 0x044B: return {{0x11,0x11,0x11,0x1D,0x13,0x13,0x1D}, 5}; // Ы
        case 0x042C: case 0x044C: return {{0x10,0x10,0x10,0x1E,0x11,0x11,0x1E}, 5}; // Ь
        case 0x042D: case 0x044D: return {{0x0E,0x11,0x01,0x07,0x01,0x11,0x0E}, 5}; // Э
        case 0x042E: case 0x044E: return {{0x12,0x15,0x15,0x1D,0x15,0x15,0x12}, 5}; // Ю
        case 0x042F: case 0x044F: return {{0x0F,0x11,0x11,0x0F,0x05,0x09,0x11}, 5}; // Я
        default: return {{0x0E,0x11,0x01,0x06,0x04,0x00,0x04}, 5};
    }
}

struct StyledGlyph {
    std::uint32_t cp = 0;
    std::array<std::uint8_t, 4> color{18, 16, 14, 255};
    bool bold = false;
    bool italic = false;
    int advance = 0;
};

int measure_ascii_png_glyph_width(
    const assets::DecodedTexture& ascii_tex,
    std::uint32_t cp,
    int& out_cell_w,
    int& out_cell_h) noexcept {
    out_cell_w = ascii_tex.frame_width / 16;
    out_cell_h = ascii_tex.frame_height / 16;
    if (out_cell_w <= 0 || out_cell_h <= 0 || cp < 0x20 || cp > 0x7E) {
        return 0;
    }
    if (cp == ' ') {
        return std::max(3, out_cell_w / 2);
    }
    const int gx = static_cast<int>(cp & 15U) * out_cell_w;
    const int gy = static_cast<int>((cp >> 4U) & 15U) * out_cell_h;
    int max_col = 0;
    bool any = false;
    for (int ry = 0; ry < out_cell_h; ++ry) {
        for (int rx = 0; rx < out_cell_w; ++rx) {
            const std::size_t idx = (static_cast<std::size_t>(gy + ry) * static_cast<std::size_t>(ascii_tex.frame_width) +
                                     static_cast<std::size_t>(gx + rx)) * 4ULL;
            if (idx + 3 < ascii_tex.rgba_first_frame.size() && ascii_tex.rgba_first_frame[idx + 3] >= 128U) {
                max_col = std::max(max_col, rx);
                any = true;
            }
        }
    }
    if (!any) {
        return std::max(3, out_cell_w / 2);
    }
    // Scale down to 8px font height if HD ascii.png
    const float scale = 8.0f / static_cast<float>(out_cell_h);
    return std::max(2, static_cast<int>(std::round(static_cast<float>(max_col + 1) * scale)) + 1);
}

} // namespace

bool SignFaceText::has_any_text() const noexcept {
    for (const auto& l : lines) {
        for (unsigned char c : l) {
            if (!std::isspace(c)) {
                return true;
            }
        }
    }
    return false;
}

std::string decode_base64_ascii(std::string_view input) {
    static constexpr std::array<std::int8_t, 128> kTable = []() {
        std::array<std::int8_t, 128> t{};
        t.fill(-1);
        for (int i = 'A'; i <= 'Z'; ++i) t[static_cast<std::size_t>(i)] = static_cast<std::int8_t>(i - 'A');
        for (int i = 'a'; i <= 'z'; ++i) t[static_cast<std::size_t>(i)] = static_cast<std::int8_t>(26 + i - 'a');
        for (int i = '0'; i <= '9'; ++i) t[static_cast<std::size_t>(i)] = static_cast<std::int8_t>(52 + i - '0');
        t['+'] = 62;
        t['/'] = 63;
        t['-'] = 62; // URL-safe tolerance
        t['_'] = 63;
        return t;
    }();

    std::string out;
    out.reserve((input.size() * 3) / 4);
    std::uint32_t acc = 0;
    int bits = 0;
    for (unsigned char ch : input) {
        if (ch == '=') break;
        if (ch >= 128 || kTable[ch] < 0) continue;
        acc = (acc << 6U) | static_cast<std::uint32_t>(kTable[ch]);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> static_cast<unsigned>(bits)) & 0xFFU));
        }
    }
    return out;
}

ResolvedPlayerHeadSkin resolve_player_head_skin(
    const world::RawBlockEntity* skull_be,
    assets::TextureRegistry& textures) {
    auto fallback_skin = [&](std::string_view seed) -> ResolvedPlayerHeadSkin {
        const bool use_alex = !seed.empty() && ((fnv1a_64(seed) & 1ULL) != 0ULL);
        if (use_alex && textures.load_texture("minecraft:entity/player/slim/alex").ok()) {
            return {"minecraft:entity/player/slim/alex", 64.0f, 64.0f};
        }
        if (textures.load_texture("minecraft:entity/player/wide/steve").ok()) {
            return {"minecraft:entity/player/wide/steve", 64.0f, 64.0f};
        }
        if (auto st = textures.load_texture("minecraft:entity/steve"); st && st.value() != nullptr) {
            const float h = (st.value()->frame_height * 2 == st.value()->frame_width) ? 32.0f : 64.0f;
            return {"minecraft:entity/steve", 64.0f, h};
        }
        return {};
    };

    if (skull_be == nullptr || skull_be->raw_nbt.empty()) {
        return fallback_skin({});
    }

    auto parsed = nbt::parse_nbt_auto(skull_be->raw_nbt);
    if (!parsed) {
        return fallback_skin({});
    }
    const auto* root = parsed.value().tag.as_compound();
    if (root == nullptr) {
        return fallback_skin({});
    }

    std::string direct_vfs_tex;
    std::string skin_hash;
    std::string seed_name;

    // Format 4 (MC 1.21.9+): profile.texture direct resourcepack texture
    // Format 3 (MC 1.20.5-1.21.8): profile.properties[{name="textures", value=<base64>}]
    if (const auto* profile = root->get_compound("profile")) {
        if (const auto* pname = profile->get_string("name")) {
            seed_name = *pname;
        }
        if (const auto* ptex = profile->get_string("texture"); ptex != nullptr && !ptex->empty()) {
            direct_vfs_tex = *ptex;
        }
        if (const auto* props = profile->get_list("properties")) {
            for (const auto& item : props->items) {
                const auto* pc = item.as_compound();
                if (pc == nullptr) continue;
                const auto* nm = pc->get_string("name");
                const auto* val = pc->get_string("value");
                if (nm != nullptr && *nm == "textures" && val != nullptr && !val->empty()) {
                    skin_hash = extract_skin_hash_from_base64_value(*val);
                    if (!skin_hash.empty()) break;
                }
            }
        }
    }

    // Format 2 (MC 1.13-1.20.4): SkullOwner.Properties.textures[0].Value
    // Format 1 (MC 1.8-1.12): Owner.Properties.textures[0].Value
    if (direct_vfs_tex.empty() && skin_hash.empty()) {
        const nbt::NbtCompound* owner = root->get_compound("SkullOwner");
        if (owner == nullptr) {
            owner = root->get_compound("Owner");
        }
        if (owner != nullptr) {
            if (const auto* oname = owner->get_string("Name")) {
                seed_name = *oname;
            }
            if (const auto* props = owner->get_compound("Properties")) {
                if (const auto* tex_list = props->get_list("textures")) {
                    for (const auto& item : tex_list->items) {
                        const auto* tc = item.as_compound();
                        if (tc == nullptr) continue;
                        const auto* val = tc->get_string("Value");
                        if (val == nullptr) val = tc->get_string("value");
                        if (val != nullptr && !val->empty()) {
                            skin_hash = extract_skin_hash_from_base64_value(*val);
                            if (!skin_hash.empty()) break;
                        }
                    }
                }
            }
        }
    }

    // 1. Direct VFS resourcepack texture (1.21.9+ profile.texture)
    if (!direct_vfs_tex.empty()) {
        std::vector<std::string> candidates;
        candidates.push_back(direct_vfs_tex);
        const auto colon = direct_vfs_tex.find(':');
        if (colon == std::string::npos) {
            candidates.push_back("minecraft:entity/" + direct_vfs_tex);
        } else {
            const std::string ns = direct_vfs_tex.substr(0, colon);
            const std::string p = direct_vfs_tex.substr(colon + 1);
            if (!p.starts_with("entity/")) {
                candidates.push_back(ns + ":entity/" + p);
            }
        }
        for (const auto& cand : candidates) {
            if (auto loaded = textures.load_texture(cand); loaded && loaded.value() != nullptr) {
                const int tw = loaded.value()->frame_width;
                const int th = loaded.value()->frame_height;
                const float h = (th * 2 == tw) ? 32.0f : 64.0f;
                return {cand, 64.0f, h};
            }
        }
    }

    // 2. Local launcher skin cache (<skins_dir>/<h[0..1]>/<h>) with hat overlay composited
    if (!skin_hash.empty()) {
        const std::string key = "mmep:head/" + skin_hash;
        if (auto cached = textures.find_cached_texture(key); cached != nullptr) {
            const float h = (cached->frame_height * 2 == cached->frame_width) ? 32.0f : 64.0f;
            return {key, 64.0f, h};
        }
        static std::mutex s_skin_cache_mutex;
        static std::vector<std::filesystem::path> s_cached_skin_dirs;
        static std::chrono::steady_clock::time_point s_dirs_checked_at{};
        static std::string s_cached_env_dir;
        static std::unordered_set<std::string> s_missing_skin_hashes;

        std::vector<std::filesystem::path> skin_dirs;
        {
            const std::string cur_env = io::get_env_utf8("MMEP_SKINS_DIR");
            std::lock_guard lock(s_skin_cache_mutex);
            const auto now = std::chrono::steady_clock::now();
            const bool expired = (s_dirs_checked_at.time_since_epoch().count() == 0) ||
                                 (cur_env != s_cached_env_dir) ||
                                 (now - s_dirs_checked_at > std::chrono::seconds(30));
            if (expired) {
                s_cached_skin_dirs = discover_local_skin_dirs();
                s_dirs_checked_at = now;
                s_cached_env_dir = cur_env;
                s_missing_skin_hashes.clear();
            } else if (s_missing_skin_hashes.contains(skin_hash)) {
                return fallback_skin(seed_name.empty() ? skin_hash : seed_name);
            }
            skin_dirs = s_cached_skin_dirs;
        }

        if (textures.procedural_head_count() < kMaxProceduralHeads) {
            const std::string prefix = skin_hash.substr(0, 2);
            for (const auto& dir : skin_dirs) {
                std::filesystem::path skin_file = dir / prefix / skin_hash;
                std::error_code ec;
                if (!std::filesystem::is_regular_file(skin_file, ec) || ec) {
                    skin_file = dir / (skin_hash + ".png");
                    if (!std::filesystem::is_regular_file(skin_file, ec) || ec) {
                        continue;
                    }
                }
                auto bytes = io::read_file_bytes(skin_file, 4ULL * 1024ULL * 1024ULL);
                if (!bytes) continue;
                auto dec = assets::decode_png_texture(key, bytes.value());
                if (!dec) continue;
                auto rgba = std::move(dec.value().rgba_first_frame);
                const int tw = dec.value().frame_width;
                const int th = dec.value().frame_height;
                if (tw < 64 || th < 32) continue;
                composite_skin_hat_onto_head(rgba, tw, th);
                const float logical_h = (th * 2 == tw) ? 32.0f : 64.0f;
                bool inserted = false;
                auto ptr = textures.register_procedural_texture(
                    key, tw, th, std::move(rgba), assets::AlphaClass::Opaque, &inserted);
                if (ptr != nullptr) {
                    if (inserted) {
                        textures.increment_procedural_head_count();
                    }
                    return {key, 64.0f, logical_h};
                }
            }
            std::lock_guard lock(s_skin_cache_mutex);
            if (s_missing_skin_hashes.size() < 4096U) {
                s_missing_skin_hashes.insert(skin_hash);
            }
        }
    }

    return fallback_skin(seed_name.empty() ? skin_hash : seed_name);
}

DecodedSignText decode_sign_text_from_nbt(const world::RawBlockEntity& sign_be) {
    DecodedSignText out{};
    if (sign_be.raw_nbt.empty()) {
        return out;
    }
    auto parsed = nbt::parse_nbt_auto(sign_be.raw_nbt);
    if (!parsed) {
        return out;
    }
    const auto* root = parsed.value().tag.as_compound();
    if (root == nullptr) {
        return out;
    }

    auto read_bool_tag = [](const nbt::NbtCompound& c, const char* key) noexcept -> bool {
        if (auto b = c.get_byte(key); b.has_value()) return *b != 0;
        if (auto i = c.get_int(key); i.has_value()) return *i != 0;
        return false;
    };

    auto parse_side = [&](const nbt::NbtCompound& side, SignFaceText& dst) {
        if (const auto* col = side.get_string("color"); col != nullptr && !col->empty()) {
            dst.color_name = *col;
        }
        dst.glowing = read_bool_tag(side, "has_glowing_text");
        if (const auto* msgs = side.get_list("messages")) {
            const std::size_t n = std::min<std::size_t>(4, msgs->items.size());
            for (std::size_t i = 0; i < n; ++i) {
                dst.lines[i].clear();
                flatten_nbt_text_component(msgs->items[i], dst.lines[i]);
            }
        }
    };

    const nbt::NbtCompound* front = root->get_compound("front_text");
    const nbt::NbtCompound* back = root->get_compound("back_text");
    if (front != nullptr || back != nullptr) {
        if (front != nullptr) parse_side(*front, out.front);
        if (back != nullptr) parse_side(*back, out.back);
        return out;
    }

    // Legacy <= 1.19.4 sign format (Text1..Text4, Color, GlowingText)
    if (const auto* col = root->get_string("Color"); col != nullptr && !col->empty()) {
        out.front.color_name = *col;
    }
    out.front.glowing = read_bool_tag(*root, "GlowingText");
    static constexpr std::array<const char*, 4> kLegacyKeys = {"Text1", "Text2", "Text3", "Text4"};
    for (std::size_t i = 0; i < 4; ++i) {
        if (const auto* t = root->get(kLegacyKeys[i])) {
            out.front.lines[i].clear();
            flatten_nbt_text_component(*t, out.front.lines[i]);
        }
    }
    return out;
}

std::string bake_sign_text_overlay_texture(
    const SignFaceText& face,
    bool is_hanging,
    assets::TextureRegistry& textures) {
    if (!face.has_any_text()) {
        return {};
    }

    std::string sig;
    sig.reserve(128);
    sig.append(is_hanging ? "H|" : "R|");
    sig.append(face.color_name);
    sig.push_back(face.glowing ? '1' : '0');
    for (const auto& l : face.lines) {
        sig.push_back('\n');
        sig.append(l);
    }
    const std::string key = "mmep:signtext/" + to_hex_64(fnv1a_64(sig));
    if (textures.find_cached_texture(key) != nullptr) {
        return key;
    }
    if (textures.procedural_sign_count() >= kMaxProceduralSigns) {
        return {};
    }

    const int canvas_w = is_hanging ? 64 : 96;
    const int canvas_h = 48;
    const int max_line_px = is_hanging ? 60 : 90;
    std::vector<std::uint8_t> rgba(
        static_cast<std::size_t>(canvas_w) * static_cast<std::size_t>(canvas_h) * 4ULL, 0);

    std::shared_ptr<const assets::DecodedTexture> ascii_tex;
    if (auto at = textures.load_texture("minecraft:font/ascii");
        at && at.value() != nullptr &&
        at.value()->frame_width >= 128 && at.value()->frame_height >= 128) {
        ascii_tex = at.value();
    }

    const auto base_col = sign_color_rgba(face.color_name);
    const std::array<std::uint8_t, 4> glow_outline_col = [&]() -> std::array<std::uint8_t, 4> {
        const int lum = static_cast<int>(base_col[0]) * 30 + static_cast<int>(base_col[1]) * 59 + static_cast<int>(base_col[2]) * 11;
        if (lum < 6000) {
            return {240, 236, 214, 255}; // Light glow halo around black/very dark ink
        }
        return {
            static_cast<std::uint8_t>(base_col[0] / 3U),
            static_cast<std::uint8_t>(base_col[1] / 3U),
            static_cast<std::uint8_t>(base_col[2] / 3U),
            255U
        };
    }();

    auto put_px = [&](int x, int y, const std::array<std::uint8_t, 4>& c) {
        if (x < 0 || x >= canvas_w || y < 0 || y >= canvas_h) return;
        const std::size_t off = (static_cast<std::size_t>(y) * static_cast<std::size_t>(canvas_w) +
                                 static_cast<std::size_t>(x)) * 4ULL;
        rgba[off + 0] = c[0];
        rgba[off + 1] = c[1];
        rgba[off + 2] = c[2];
        rgba[off + 3] = 255U;
    };

    // Draw mask first so glowing 1px outline never overwrites foreground glyph pixels
    std::vector<std::uint8_t> fg_mask(static_cast<std::size_t>(canvas_w) * static_cast<std::size_t>(canvas_h), 0);
    auto stamp_fg = [&](int x, int y, const std::array<std::uint8_t, 4>& c) {
        if (x < 0 || x >= canvas_w || y < 0 || y >= canvas_h) return;
        fg_mask[static_cast<std::size_t>(y) * static_cast<std::size_t>(canvas_w) + static_cast<std::size_t>(x)] = 1;
        put_px(x, y, c);
    };

    for (int li = 0; li < 4; ++li) {
        const std::string& raw_line = face.lines[static_cast<std::size_t>(li)];
        if (raw_line.empty()) continue;

        std::vector<StyledGlyph> glyphs;
        std::array<std::uint8_t, 4> cur_col = base_col;
        bool cur_bold = false;
        bool cur_italic = false;
        int total_w = 0;

        std::size_t idx = 0;
        while (idx < raw_line.size()) {
            const std::uint32_t cp = next_utf8_codepoint(raw_line, idx);
            if (cp == 0x00A7U && idx < raw_line.size()) {
                const char code = static_cast<char>(std::tolower(static_cast<unsigned char>(raw_line[idx++])));
                if (code == 'l') {
                    cur_bold = true;
                } else if (code == 'o') {
                    cur_italic = true;
                } else if (code == 'r') {
                    cur_col = base_col;
                    cur_bold = false;
                    cur_italic = false;
                } else if (section_code_to_rgb(code, cur_col)) {
                    // Per Minecraft spec, color codes reset formatting flags (bold/italic)
                    cur_bold = false;
                    cur_italic = false;
                }
                continue;
            }
            if (cp < 0x20U) continue;

            int adv = 0;
            if (ascii_tex != nullptr && cp >= 0x20U && cp <= 0x7EU) {
                int cw = 0, ch = 0;
                adv = measure_ascii_png_glyph_width(*ascii_tex, cp, cw, ch);
            } else {
                adv = fallback_glyph_5x7(cp).width + 1;
            }
            if (cur_bold && cp != ' ') adv += 1;
            if (total_w + adv > max_line_px) {
                break;
            }
            glyphs.push_back(StyledGlyph{cp, cur_col, cur_bold, cur_italic, adv});
            total_w += adv;
        }

        int pen_x = std::max(1, (canvas_w - total_w) / 2);
        const int pen_y = 4 + li * 10;

        for (const auto& g : glyphs) {
            if (g.cp != ' ') {
                if (ascii_tex != nullptr && g.cp >= 0x20U && g.cp <= 0x7EU) {
                    const int cell_w = ascii_tex->frame_width / 16;
                    const int cell_h = ascii_tex->frame_height / 16;
                    const int gx = static_cast<int>(g.cp & 15U) * cell_w;
                    const int gy = static_cast<int>((g.cp >> 4U) & 15U) * cell_h;
                    for (int dy = 0; dy < 8; ++dy) {
                        const int sy = gy + (dy * cell_h) / 8;
                        const int ital_off = g.italic ? ((7 - dy) / 4) : 0;
                        for (int dx = 0; dx < 8; ++dx) {
                            const int sx = gx + (dx * cell_w) / 8;
                            const std::size_t sidx = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(ascii_tex->frame_width) +
                                                      static_cast<std::size_t>(sx)) * 4ULL;
                            if (sidx + 3 < ascii_tex->rgba_first_frame.size() &&
                                ascii_tex->rgba_first_frame[sidx + 3] >= 128U) {
                                stamp_fg(pen_x + dx + ital_off, pen_y + dy, g.color);
                                if (g.bold) {
                                    stamp_fg(pen_x + dx + 1 + ital_off, pen_y + dy, g.color);
                                }
                            }
                        }
                    }
                } else {
                    const auto bmp = fallback_glyph_5x7(g.cp);
                    for (int dy = 0; dy < 7; ++dy) {
                        const std::uint8_t row = bmp.rows[static_cast<std::size_t>(dy)];
                        const int ital_off = g.italic ? ((6 - dy) / 3) : 0;
                        for (int dx = 0; dx < 5; ++dx) {
                            if ((row & (0x10U >> static_cast<unsigned>(dx))) != 0U) {
                                stamp_fg(pen_x + dx + ital_off, pen_y + dy, g.color);
                                if (g.bold) {
                                    stamp_fg(pen_x + dx + 1 + ital_off, pen_y + dy, g.color);
                                }
                            }
                        }
                    }
                }
            }
            pen_x += g.advance;
        }
    }

    // Glowing sign 1px contrast outline (Glow Ink Sac)
    if (face.glowing) {
        for (int y = 0; y < canvas_h; ++y) {
            for (int x = 0; x < canvas_w; ++x) {
                if (fg_mask[static_cast<std::size_t>(y) * static_cast<std::size_t>(canvas_w) + static_cast<std::size_t>(x)]) {
                    continue;
                }
                bool adj = false;
                for (int dy = -1; dy <= 1 && !adj; ++dy) {
                    const int ny = y + dy;
                    if (ny < 0 || ny >= canvas_h) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx;
                        if (nx < 0 || nx >= canvas_w) continue;
                        if (fg_mask[static_cast<std::size_t>(ny) * static_cast<std::size_t>(canvas_w) + static_cast<std::size_t>(nx)]) {
                            adj = true;
                            break;
                        }
                    }
                }
                if (adj) {
                    put_px(x, y, glow_outline_col);
                }
            }
        }
    }

    bool inserted = false;
    auto ptr = textures.register_procedural_texture(
        key, canvas_w, canvas_h, std::move(rgba), assets::AlphaClass::Cutout, &inserted);
    if (ptr != nullptr) {
        if (inserted) {
            textures.increment_procedural_sign_count();
        }
        return key;
    }
    return {};
}

} // namespace mmep::mesher::detail
