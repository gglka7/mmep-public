// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/instance_scanner.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/jar_classifier.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

namespace mmep::assets {
namespace {

bool is_safe_version_token(std::string_view v) noexcept {
    if (v.empty() || v == "." || v == ".." || v.size() > 128) {
        return false;
    }
    for (unsigned char c : v) {
        if (c == '/' || c == '\\' || c == ':' || c == '\0' || c < 0x20U) {
            return false;
        }
    }
    return true;
}

std::optional<std::filesystem::path> get_env_path(const char* var_name) {
    const std::string val = io::get_env_utf8(var_name);
    if (val.empty()) {
        return std::nullopt;
    }
    return io::path_from_utf8(val);
}

std::optional<std::string> read_text_file(const std::filesystem::path& path) {
    auto bytes = io::read_file_bytes(path, 8ULL * 1024ULL * 1024ULL);
    if (!bytes) {
        return std::nullopt;
    }
    return std::string(
        reinterpret_cast<const char*>(bytes.value().data()),
        bytes.value().size());
}

void parse_mmc_pack_json(const std::filesystem::path& mmc_pack_path, DiscoveredInstance& inst) {
    auto text = read_text_file(mmc_pack_path);
    if (!text) {
        return;
    }
    try {
        const auto j = nlohmann::json::parse(*text);
        if (!j.contains("components") || !j["components"].is_array()) {
            return;
        }
        for (const auto& comp : j["components"]) {
            if (!comp.is_object()) {
                continue;
            }
            const std::string uid = comp.value("uid", "");
            const std::string ver = comp.value("version", "");
            if (uid == "net.minecraft" && !ver.empty()) {
                inst.minecraft_version = ver;
            } else if (uid == "net.fabricmc.fabric-loader") {
                inst.mod_loader = "fabric";
            } else if (uid == "org.quiltmc.quilt-loader") {
                inst.mod_loader = "quilt";
            } else if (uid == "net.neoforged") {
                inst.mod_loader = "neoforge";
            } else if (uid == "net.minecraftforge") {
                inst.mod_loader = "forge";
            }
        }
    } catch (...) {}
}

void parse_instance_cfg_name(const std::filesystem::path& cfg_path, DiscoveredInstance& inst) {
    auto text = read_text_file(cfg_path);
    if (!text) {
        return;
    }
    std::istringstream iss(*text);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.starts_with("name=")) {
            std::string val = line.substr(5);
            while (!val.empty() && (val.back() == '\r' || val.back() == '\n')) {
                val.pop_back();
            }
            if (!val.empty()) {
                inst.name = std::move(val);
            }
            break;
        }
    }
}

void parse_modrinth_profile_json(const std::filesystem::path& profile_path, DiscoveredInstance& inst) {
    auto text = read_text_file(profile_path);
    if (!text) {
        return;
    }
    try {
        const auto j = nlohmann::json::parse(*text);
        if (j.contains("name") && j["name"].is_string()) {
            inst.name = j["name"].get<std::string>();
        }
        if (j.contains("game_version") && j["game_version"].is_string()) {
            inst.minecraft_version = j["game_version"].get<std::string>();
        }
        if (j.contains("loader") && j["loader"].is_string()) {
            inst.mod_loader = j["loader"].get<std::string>();
        }
    } catch (...) {}
}

void parse_curseforge_instance_json(const std::filesystem::path& json_path, DiscoveredInstance& inst) {
    auto text = read_text_file(json_path);
    if (!text) {
        return;
    }
    try {
        const auto j = nlohmann::json::parse(*text);
        if (j.contains("name") && j["name"].is_string()) {
            inst.name = j["name"].get<std::string>();
        }
        if (j.contains("gameVersion") && j["gameVersion"].is_string()) {
            inst.minecraft_version = j["gameVersion"].get<std::string>();
        }
        if (j.contains("baseModLoader") && j["baseModLoader"].is_object()) {
            const std::string lname = j["baseModLoader"].value("name", "");
            if (lname.find("neoforge") != std::string::npos) inst.mod_loader = "neoforge";
            else if (lname.find("fabric") != std::string::npos) inst.mod_loader = "fabric";
            else if (lname.find("quilt") != std::string::npos) inst.mod_loader = "quilt";
            else if (lname.find("forge") != std::string::npos) inst.mod_loader = "forge";
        }
    } catch (...) {}
}

void parse_atlauncher_instance_json(const std::filesystem::path& json_path, DiscoveredInstance& inst) {
    auto text = read_text_file(json_path);
    if (!text) {
        return;
    }
    try {
        const auto j = nlohmann::json::parse(*text);
        if (j.contains("launcher") && j["launcher"].is_object()) {
            const auto& l = j["launcher"];
            if (l.contains("name") && l["name"].is_string()) {
                inst.name = l["name"].get<std::string>();
            }
            if (l.contains("loaderVersion") && l["loaderVersion"].is_object()) {
                const std::string t = l["loaderVersion"].value("type", "");
                if (!t.empty()) inst.mod_loader = t;
            }
        }
        if (j.contains("id") && j["id"].is_string()) {
            inst.minecraft_version = j["id"].get<std::string>();
        }
    } catch (...) {}
}

void scan_mods_folder(const std::filesystem::path& mods_dir, std::vector<DiscoveredMod>& out) {
    std::error_code ec;
    if (!std::filesystem::is_directory(mods_dir, ec) || ec) {
        return;
    }

    std::error_code it_ec;
    auto it = std::filesystem::directory_iterator(
        mods_dir, std::filesystem::directory_options::skip_permission_denied, it_ec);
    const auto end = std::filesystem::directory_iterator();
    for (; !it_ec && it != end; it.increment(it_ec)) {
        const auto& entry = *it;
        std::error_code fec;
        if (!entry.is_regular_file(fec) || fec) {
            continue;
        }
        const std::string fname = io::path_to_utf8(entry.path().filename());
        std::string fname_low = fname;
        for (char& ch : fname_low) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        bool enabled = true;
        if (fname_low.ends_with(".jar")) {
            enabled = true;
        } else if (fname_low.ends_with(".jar.disabled")) {
            enabled = false;
        } else {
            continue;
        }

        DiscoveredMod mod;
        mod.path = entry.path();
        mod.enabled = enabled;
        mod.id = fname;
        mod.display_name = fname;
        mod.loader = "unknown";

        if (auto insp = io::inspect_jar_file(entry.path())) {
            const auto& info = insp.value();
            if (info.mod_id)       mod.id = *info.mod_id;
            if (info.display_name) mod.display_name = *info.display_name;
            if (info.mod_version)  mod.version = *info.mod_version;

            switch (info.kind) {
                case io::JarKind::ModFabric:   mod.loader = "fabric";   break;
                case io::JarKind::ModQuilt:    mod.loader = "quilt";    break;
                case io::JarKind::ModNeoForge: mod.loader = "neoforge"; break;
                case io::JarKind::ModForge:    mod.loader = "forge";    break;
                default: break;
            }
        }
        out.push_back(std::move(mod));
    }

    std::sort(out.begin(), out.end(), [](const DiscoveredMod& a, const DiscoveredMod& b) {
        return a.display_name < b.display_name;
    });
}

void scan_resourcepacks_folder(
    const std::filesystem::path& rp_dir,
    std::vector<DiscoveredResourcePack>& out) {
    std::error_code ec;
    if (!std::filesystem::is_directory(rp_dir, ec) || ec) {
        return;
    }

    std::error_code it_ec;
    auto it = std::filesystem::directory_iterator(
        rp_dir, std::filesystem::directory_options::skip_permission_denied, it_ec);
    const auto end = std::filesystem::directory_iterator();
    for (; !it_ec && it != end; it.increment(it_ec)) {
        const auto& entry = *it;
        std::error_code fec;
        const std::string fname = io::path_to_utf8(entry.path().filename());
        std::string fname_low = fname;
        for (char& ch : fname_low) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (entry.is_regular_file(fec) && !fec && fname_low.ends_with(".zip")) {
            out.push_back(DiscoveredResourcePack{fname, entry.path(), false});
        } else if (entry.is_directory(fec) && !fec &&
                   std::filesystem::is_regular_file(entry.path() / "pack.mcmeta", fec) && !fec) {
            out.push_back(DiscoveredResourcePack{fname, entry.path(), false});
        }
    }

    std::sort(out.begin(), out.end(), [](const DiscoveredResourcePack& a, const DiscoveredResourcePack& b) {
        return a.name < b.name;
    });
}

void scan_saves_folder(const std::filesystem::path& saves_dir, std::vector<DiscoveredWorld>& out) {
    std::error_code ec;
    if (!std::filesystem::is_directory(saves_dir, ec) || ec) {
        return;
    }

    std::error_code it_ec;
    auto it = std::filesystem::directory_iterator(
        saves_dir, std::filesystem::directory_options::skip_permission_denied, it_ec);
    const auto end = std::filesystem::directory_iterator();
    for (; !it_ec && it != end; it.increment(it_ec)) {
        const auto& entry = *it;
        std::error_code fec;
        if (!entry.is_directory(fec) || fec) {
            continue;
        }
        const auto p = entry.path();
        const bool has_region =
            std::filesystem::is_directory(p / "region", fec) ||
            std::filesystem::is_directory(p / "DIM-1" / "region", fec) ||
            std::filesystem::is_directory(p / "DIM1" / "region", fec) ||
            std::filesystem::is_directory(p / "dimensions", fec);
        if (has_region) {
            out.push_back(DiscoveredWorld{io::path_to_utf8(p.filename()), p});
        }
    }

    std::sort(out.begin(), out.end(), [](const DiscoveredWorld& a, const DiscoveredWorld& b) {
        return a.name < b.name;
    });
}

std::optional<std::filesystem::path> find_vanilla_jar_in_versions(
    const std::filesystem::path& versions_dir,
    std::optional<std::string>& version_in_out) {
    std::error_code ec;
    if (!std::filesystem::is_directory(versions_dir, ec) || ec) {
        return std::nullopt;
    }
    if (version_in_out.has_value() && is_safe_version_token(*version_in_out)) {
        const auto vdir = io::path_from_utf8(*version_in_out);
        const auto exact = versions_dir / vdir / io::path_from_utf8(*version_in_out + ".jar");
        if (std::filesystem::is_regular_file(exact, ec) && !ec) {
            return exact;
        }
    }

    // Auto-detect best available vanilla client JAR under .minecraft/versions/<ver>/<ver>.jar
    struct Candidate {
        std::string version;
        std::filesystem::path jar_path;
        std::array<int, 3> semver{0, 0, 0};
        bool is_clean_release = false;
    };
    auto parse_ver = [](std::string_view s, std::array<int, 3>& out_v) -> bool {
        out_v = {0, 0, 0};
        int part = 0;
        std::size_t i = 0;
        while (i < s.size() && part < 3) {
            if (s[i] < '0' || s[i] > '9') return false;
            std::size_t j = i;
            while (j < s.size() && s[j] >= '0' && s[j] <= '9') {
                ++j;
            }
            int val = 0;
            const auto fc = std::from_chars(s.data() + i, s.data() + j, val);
            if (fc.ec != std::errc{} || val < 0) return false;
            out_v[static_cast<std::size_t>(part++)] = val;
            i = j;
            if (i < s.size()) {
                if (s[i] == '.') ++i;
                else return false;
            }
        }
        return part >= 2;
    };

    std::vector<Candidate> candidates;
    std::error_code it_ec;
    auto it = std::filesystem::directory_iterator(
        versions_dir, std::filesystem::directory_options::skip_permission_denied, it_ec);
    const auto end = std::filesystem::directory_iterator();
    for (; !it_ec && it != end; it.increment(it_ec)) {
        std::error_code fec;
        if (!it->is_directory(fec) || fec) {
            continue;
        }
        const std::string ver_name = io::path_to_utf8(it->path().filename());
        if (ver_name.empty()) continue;
        const auto jar = it->path() / io::path_from_utf8(ver_name + ".jar");
        if (!std::filesystem::is_regular_file(jar, fec) || fec) {
            continue;
        }
        Candidate c;
        c.version = ver_name;
        c.jar_path = jar;
        c.is_clean_release = parse_ver(ver_name, c.semver);
        candidates.push_back(std::move(c));
    }
    if (candidates.empty()) {
        return std::nullopt;
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.is_clean_release != b.is_clean_release) return a.is_clean_release > b.is_clean_release;
        if (a.semver != b.semver) return a.semver > b.semver;
        return a.version > b.version;
    });
    if (!version_in_out.has_value() || version_in_out->empty()) {
        version_in_out = candidates.front().version;
    }
    return candidates.front().jar_path;
}

} // namespace

std::string_view launcher_kind_name(LauncherKind kind) noexcept {
    switch (kind) {
        case LauncherKind::CustomDirectory:   return "custom";
        case LauncherKind::OfficialMinecraft: return "official_minecraft";
        case LauncherKind::PrismLauncher:     return "prism_launcher";
        case LauncherKind::MultiMC:           return "multimc";
        case LauncherKind::ModrinthApp:       return "modrinth_app";
        case LauncherKind::CurseForge:        return "curseforge";
        case LauncherKind::ATLauncher:        return "atlauncher";
        case LauncherKind::GDLauncher:        return "gdlauncher";
        case LauncherKind::FTBApp:            return "ftb_app";
        case LauncherKind::XMCL:              return "xmcl";
        case LauncherKind::LegacyLauncher:    return "legacy_launcher";
    }
    return "custom";
}

io::Result<DiscoveredInstance> scan_instance_directory(const std::filesystem::path& raw_instance_dir) {
    std::filesystem::path instance_dir = raw_instance_dir.lexically_normal();
    while (!instance_dir.empty() && !instance_dir.has_filename() &&
           instance_dir.has_parent_path() && instance_dir.parent_path() != instance_dir) {
        instance_dir = instance_dir.parent_path();
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(instance_dir, ec) || ec) {
        return io::make_error("Instance directory does not exist: " + io::path_to_utf8(instance_dir));
    }

    DiscoveredInstance inst;
    inst.root_dir = instance_dir;
    inst.name = io::path_to_utf8(instance_dir.filename());
    inst.game_dir = instance_dir;

    // PrismLauncher / MultiMC instance layout
    if (std::filesystem::is_regular_file(instance_dir / "mmc-pack.json", ec)) {
        inst.launcher = LauncherKind::PrismLauncher;
        parse_mmc_pack_json(instance_dir / "mmc-pack.json", inst);
        parse_instance_cfg_name(instance_dir / "instance.cfg", inst);

        if (std::filesystem::is_directory(instance_dir / "minecraft", ec)) {
            inst.game_dir = instance_dir / "minecraft";
        } else if (std::filesystem::is_directory(instance_dir / ".minecraft", ec)) {
            inst.game_dir = instance_dir / ".minecraft";
        }

        // Check Prism shared libraries cache for vanilla client jar
        if (inst.minecraft_version && is_safe_version_token(*inst.minecraft_version)) {
            const auto ver_p = io::path_from_utf8(*inst.minecraft_version);
            const auto shared_dir = instance_dir.parent_path().parent_path() /
                "libraries" / "com" / "mojang" / "minecraft" / ver_p;
            const auto shared_jar = shared_dir / io::path_from_utf8("minecraft-" + *inst.minecraft_version + "-client.jar");
            const auto alt_jar = shared_dir / io::path_from_utf8(*inst.minecraft_version + ".jar");
            if (std::filesystem::is_regular_file(shared_jar, ec)) {
                inst.vanilla_client_jar = shared_jar;
            } else if (std::filesystem::is_regular_file(alt_jar, ec)) {
                inst.vanilla_client_jar = alt_jar;
            }
        }
    } else if (std::filesystem::is_regular_file(instance_dir / "profile.json", ec)) {
        // Modrinth App profile layout
        inst.launcher = LauncherKind::ModrinthApp;
        parse_modrinth_profile_json(instance_dir / "profile.json", inst);
        if (inst.minecraft_version && is_safe_version_token(*inst.minecraft_version)) {
            const auto ver_p = io::path_from_utf8(*inst.minecraft_version);
            const auto shared_jar = instance_dir.parent_path().parent_path() /
                "meta" / "versions" / ver_p / io::path_from_utf8(*inst.minecraft_version + ".jar");
            if (std::filesystem::is_regular_file(shared_jar, ec)) {
                inst.vanilla_client_jar = shared_jar;
            }
        }
    } else if (std::filesystem::is_regular_file(instance_dir / "minecraftinstance.json", ec)) {
        // CurseForge App instance layout
        inst.launcher = LauncherKind::CurseForge;
        parse_curseforge_instance_json(instance_dir / "minecraftinstance.json", inst);
        if (inst.minecraft_version && is_safe_version_token(*inst.minecraft_version)) {
            const auto ver_p = io::path_from_utf8(*inst.minecraft_version);
            const auto shared_jar = instance_dir.parent_path().parent_path() /
                "Install" / "versions" / ver_p / io::path_from_utf8(*inst.minecraft_version + ".jar");
            if (std::filesystem::is_regular_file(shared_jar, ec)) {
                inst.vanilla_client_jar = shared_jar;
            }
        }
    } else if (std::filesystem::is_regular_file(instance_dir / "instance.json", ec)) {
        // ATLauncher instance layout
        inst.launcher = LauncherKind::ATLauncher;
        parse_atlauncher_instance_json(instance_dir / "instance.json", inst);
    } else if (std::filesystem::is_directory(instance_dir / "versions", ec)) {
        inst.launcher = LauncherKind::OfficialMinecraft;
        inst.vanilla_client_jar = find_vanilla_jar_in_versions(
            instance_dir / "versions", inst.minecraft_version);
    }

    scan_mods_folder(inst.game_dir / "mods", inst.mods);
    scan_resourcepacks_folder(inst.game_dir / "resourcepacks", inst.resource_packs);

    // Auto-discover runtime-generated asset caches (KubeJS & Moonlight Lib / EveryCompat).
    // Note: Moonlight Lib uses the exact spelling "dynamic_rescource_pack_cache".
    auto try_add_runtime_rp = [&](const std::filesystem::path& dir, std::string label) {
        std::error_code rec;
        if (std::filesystem::is_directory(dir, rec) && !rec) {
            inst.resource_packs.push_back(DiscoveredResourcePack{std::move(label), dir, true});
        }
    };
    if (std::filesystem::is_directory(inst.game_dir / "kubejs" / "assets", ec) && !ec) {
        try_add_runtime_rp(inst.game_dir / "kubejs", "[Runtime] KubeJS Assets");
    }
    try_add_runtime_rp(inst.game_dir / "dynamic_rescource_pack_cache", "[Runtime] EveryCompat Cache");
    try_add_runtime_rp(inst.game_dir / "dynamic_resource_pack_cache", "[Runtime] Dynamic RP Cache");

    scan_saves_folder(inst.game_dir / "saves", inst.worlds);
    return inst;
}

std::vector<DiscoveredInstance> discover_local_instances(
    const std::vector<std::filesystem::path>& extra_search_dirs) {
    std::vector<DiscoveredInstance> out;
    std::set<std::filesystem::path> seen_roots;
    std::error_code ec;

    auto mark_seen = [&](const std::filesystem::path& dir) -> bool {
        std::error_code can_ec;
        const auto norm = std::filesystem::weakly_canonical(dir, can_ec);
        return seen_roots.insert(can_ec ? dir : norm).second;
    };

    auto try_scan_single = [&](const std::filesystem::path& dir, LauncherKind fallback_kind) {
        if (!std::filesystem::is_directory(dir, ec) || ec) {
            return;
        }
        if (!mark_seen(dir)) {
            return;
        }
        if (auto res = scan_instance_directory(dir)) {
            if (res.value().launcher == LauncherKind::CustomDirectory) {
                res.value().launcher = fallback_kind;
            }
            out.push_back(std::move(res.value()));
        }
    };

    auto try_scan_children = [&](const std::filesystem::path& parent_dir, LauncherKind kind) {
        if (!std::filesystem::is_directory(parent_dir, ec) || ec) {
            return;
        }
        std::error_code it_ec;
        auto it = std::filesystem::directory_iterator(
            parent_dir, std::filesystem::directory_options::skip_permission_denied, it_ec);
        const auto end = std::filesystem::directory_iterator();
        for (; !it_ec && it != end; it.increment(it_ec)) {
            const auto& entry = *it;
            std::error_code fec;
            if (!entry.is_directory(fec) || fec) {
                continue;
            }
            if (!mark_seen(entry.path())) {
                continue;
            }
            if (auto res = scan_instance_directory(entry.path())) {
                res.value().launcher = kind;
                out.push_back(std::move(res.value()));
            }
        }
    };

#ifdef _WIN32
    if (auto appdata = get_env_path("APPDATA")) {
        try_scan_single(*appdata / ".minecraft", LauncherKind::OfficialMinecraft);
        try_scan_single(*appdata / ".tlauncher" / "legacy" / "Minecraft" / "game", LauncherKind::LegacyLauncher);
        try_scan_children(*appdata / "PrismLauncher" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(*appdata / "PolyMC" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(*appdata / "PollyMC" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(*appdata / "ElyPrismLauncher" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(*appdata / "FjordLauncher" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(*appdata / "MultiMC" / "instances", LauncherKind::MultiMC);
        try_scan_children(*appdata / "UltimMC" / "instances", LauncherKind::MultiMC);
        try_scan_children(*appdata / "ModrinthApp" / "profiles", LauncherKind::ModrinthApp);
        try_scan_children(*appdata / "com.modrinth.theseus" / "profiles", LauncherKind::ModrinthApp);
        try_scan_children(*appdata / "ATLauncher" / "instances", LauncherKind::ATLauncher);
        try_scan_children(*appdata / "gdlauncher_next" / "instances", LauncherKind::GDLauncher);
        try_scan_children(*appdata / "gdlauncher_carbon" / "data" / "instances", LauncherKind::GDLauncher);
        try_scan_children(*appdata / "xmcl" / "instances", LauncherKind::XMCL);
        // Isolated versions inside .minecraft/versions/<ver>/ (TLauncher / SKlauncher)
        const auto mc_vers = *appdata / ".minecraft" / "versions";
        if (std::filesystem::is_directory(mc_vers, ec) && !ec) {
            std::error_code it_ec;
            auto it = std::filesystem::directory_iterator(
                mc_vers, std::filesystem::directory_options::skip_permission_denied, it_ec);
            const auto end = std::filesystem::directory_iterator();
            for (; !it_ec && it != end; it.increment(it_ec)) {
                const auto& entry = *it;
                std::error_code fec;
                if (entry.is_directory(fec) && !fec &&
                    (std::filesystem::is_directory(entry.path() / "saves", fec) ||
                     std::filesystem::is_directory(entry.path() / "mods", fec))) {
                    try_scan_single(entry.path(), LauncherKind::OfficialMinecraft);
                }
            }
        }
    }
    if (auto local_app = get_env_path("LOCALAPPDATA")) {
        try_scan_children(*local_app / "Programs" / "MultiMC" / "instances", LauncherKind::MultiMC);
        try_scan_children(*local_app / "FTBA" / "instances", LauncherKind::FTBApp);
        try_scan_children(*local_app / "xmcl" / "instances", LauncherKind::XMCL);
    }
    if (auto userprofile = get_env_path("USERPROFILE")) {
        try_scan_children(*userprofile / "curseforge" / "minecraft" / "Instances", LauncherKind::CurseForge);
        try_scan_children(*userprofile / ".ftba" / "instances", LauncherKind::FTBApp);
        try_scan_children(*userprofile / "ATLauncher" / "instances", LauncherKind::ATLauncher);
    }
#elif defined(__APPLE__)
    if (auto home = get_env_path("HOME")) {
        const auto app_sup = *home / "Library" / "Application Support";
        try_scan_single(app_sup / "minecraft", LauncherKind::OfficialMinecraft);
        try_scan_children(app_sup / "PrismLauncher" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(app_sup / "PolyMC" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(app_sup / "PollyMC" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(app_sup / "ElyPrismLauncher" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(app_sup / "FjordLauncher" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(app_sup / "MultiMC" / "instances", LauncherKind::MultiMC);
        try_scan_children(app_sup / "multimc" / "instances", LauncherKind::MultiMC);
        try_scan_children(app_sup / "ModrinthApp" / "profiles", LauncherKind::ModrinthApp);
        try_scan_children(app_sup / "com.modrinth.theseus" / "profiles", LauncherKind::ModrinthApp);
        try_scan_children(app_sup / "ATLauncher" / "instances", LauncherKind::ATLauncher);
        try_scan_children(app_sup / "gdlauncher_next" / "instances", LauncherKind::GDLauncher);
        try_scan_children(app_sup / "gdlauncher_carbon" / "data" / "instances", LauncherKind::GDLauncher);
        try_scan_children(app_sup / "xmcl" / "instances", LauncherKind::XMCL);
        try_scan_children(*home / "Documents" / "curseforge" / "minecraft" / "Instances", LauncherKind::CurseForge);
        try_scan_children(*home / "curseforge" / "minecraft" / "Instances", LauncherKind::CurseForge);
        try_scan_children(*home / ".ftba" / "instances", LauncherKind::FTBApp);
        const auto mc_vers = app_sup / "minecraft" / "versions";
        if (std::filesystem::is_directory(mc_vers, ec) && !ec) {
            std::error_code it_ec;
            auto it = std::filesystem::directory_iterator(
                mc_vers, std::filesystem::directory_options::skip_permission_denied, it_ec);
            const auto end = std::filesystem::directory_iterator();
            for (; !it_ec && it != end; it.increment(it_ec)) {
                const auto& entry = *it;
                std::error_code fec;
                if (entry.is_directory(fec) && !fec &&
                    (std::filesystem::is_directory(entry.path() / "saves", fec) ||
                     std::filesystem::is_directory(entry.path() / "mods", fec))) {
                    try_scan_single(entry.path(), LauncherKind::OfficialMinecraft);
                }
            }
        }
    }
#else
    auto scan_xdg_data_root = [&](const std::filesystem::path& data_root) {
        try_scan_children(data_root / "PrismLauncher" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(data_root / "PolyMC" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(data_root / "PollyMC" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(data_root / "ElyPrismLauncher" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(data_root / "FjordLauncher" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(data_root / "multimc" / "instances", LauncherKind::MultiMC);
        try_scan_children(data_root / "UltimMC" / "instances", LauncherKind::MultiMC);
        try_scan_children(data_root / "ModrinthApp" / "profiles", LauncherKind::ModrinthApp);
        try_scan_children(data_root / "com.modrinth.theseus" / "profiles", LauncherKind::ModrinthApp);
        try_scan_children(data_root / "ATLauncher" / "instances", LauncherKind::ATLauncher);
        try_scan_children(data_root / "atlauncher" / "instances", LauncherKind::ATLauncher);
        try_scan_children(data_root / "xmcl" / "instances", LauncherKind::XMCL);
    };
    if (auto xdg_data = get_env_path("XDG_DATA_HOME")) {
        scan_xdg_data_root(*xdg_data);
    }
    if (auto xdg_cfg = get_env_path("XDG_CONFIG_HOME")) {
        try_scan_children(*xdg_cfg / "ModrinthApp" / "profiles", LauncherKind::ModrinthApp);
        try_scan_children(*xdg_cfg / "gdlauncher_next" / "instances", LauncherKind::GDLauncher);
        try_scan_children(*xdg_cfg / "gdlauncher_carbon" / "data" / "instances", LauncherKind::GDLauncher);
    }
    if (auto home = get_env_path("HOME")) {
        try_scan_single(*home / ".minecraft", LauncherKind::OfficialMinecraft);
        try_scan_single(*home / ".tlauncher" / "legacy" / "Minecraft" / "game", LauncherKind::LegacyLauncher);
        scan_xdg_data_root(*home / ".local" / "share");
        try_scan_children(*home / ".config" / "ModrinthApp" / "profiles", LauncherKind::ModrinthApp);
        try_scan_children(*home / ".config" / "gdlauncher_next" / "instances", LauncherKind::GDLauncher);
        try_scan_children(*home / ".config" / "gdlauncher_carbon" / "data" / "instances", LauncherKind::GDLauncher);
        try_scan_children(*home / "curseforge" / "minecraft" / "Instances", LauncherKind::CurseForge);
        try_scan_children(*home / ".ftba" / "instances", LauncherKind::FTBApp);
        // Flatpak sandboxes
        try_scan_children(
            *home / ".var" / "app" / "org.prismlauncher.PrismLauncher" / "data" / "PrismLauncher" / "instances",
            LauncherKind::PrismLauncher);
        try_scan_children(
            *home / ".var" / "app" / "org.polymc.PolyMC" / "data" / "PolyMC" / "instances",
            LauncherKind::PrismLauncher);
        try_scan_children(
            *home / ".var" / "app" / "io.github.elyprismlauncher.ElyPrismLauncher" / "data" / "ElyPrismLauncher" / "instances",
            LauncherKind::PrismLauncher);
        try_scan_children(
            *home / ".var" / "app" / "com.modrinth.ModrinthApp" / "data" / "ModrinthApp" / "profiles",
            LauncherKind::ModrinthApp);
        try_scan_children(
            *home / ".var" / "app" / "com.atlauncher.ATLauncher" / "data" / "ATLauncher" / "instances",
            LauncherKind::ATLauncher);
        // Snap packages
        try_scan_single(*home / "snap" / "mc-installer" / "current" / ".minecraft", LauncherKind::OfficialMinecraft);
        // Isolated versions inside ~/.minecraft/versions/<ver>/
        const auto mc_vers = *home / ".minecraft" / "versions";
        if (std::filesystem::is_directory(mc_vers, ec) && !ec) {
            std::error_code it_ec;
            auto it = std::filesystem::directory_iterator(
                mc_vers, std::filesystem::directory_options::skip_permission_denied, it_ec);
            const auto end = std::filesystem::directory_iterator();
            for (; !it_ec && it != end; it.increment(it_ec)) {
                const auto& entry = *it;
                std::error_code fec;
                if (entry.is_directory(fec) && !fec &&
                    (std::filesystem::is_directory(entry.path() / "saves", fec) ||
                     std::filesystem::is_directory(entry.path() / "mods", fec))) {
                    try_scan_single(entry.path(), LauncherKind::OfficialMinecraft);
                }
            }
        }
    }
#endif

    // User-added portable launcher / instance directories (e.g. D:\Games\PrismLauncher)
    for (const auto& custom_dir : extra_search_dirs) {
        if (!std::filesystem::is_directory(custom_dir, ec) || ec) {
            continue;
        }
        if (std::filesystem::is_directory(custom_dir / "instances", ec) && !ec) {
            try_scan_children(custom_dir / "instances", LauncherKind::CustomDirectory);
        } else if (std::filesystem::is_directory(custom_dir / "profiles", ec) && !ec) {
            try_scan_children(custom_dir / "profiles", LauncherKind::CustomDirectory);
        } else if (std::filesystem::is_directory(custom_dir / "saves", ec) ||
                   std::filesystem::is_regular_file(custom_dir / "mmc-pack.json", ec) ||
                   std::filesystem::is_regular_file(custom_dir / "profile.json", ec) ||
                   std::filesystem::is_regular_file(custom_dir / "minecraftinstance.json", ec)) {
            try_scan_single(custom_dir, LauncherKind::CustomDirectory);
        } else {
            try_scan_children(custom_dir, LauncherKind::CustomDirectory);
        }
    }

    return out;
}

AssetProfile build_profile_from_instance(const DiscoveredInstance& inst) {
    AssetProfile prof;
    prof.minecraft_version = inst.minecraft_version.value_or("");
    if (inst.vanilla_client_jar) {
        prof.vanilla_client_jar = *inst.vanilla_client_jar;
    }

    int mod_order = 0;
    for (const auto& m : inst.mods) {
        SourceDescriptor desc;
        desc.id = "mod:" + m.id + ":" + std::to_string(mod_order);
        desc.display_name = m.display_name;
        desc.layer = SourceLayer::Mod;
        desc.path = m.path;
        desc.enabled = m.enabled;
        desc.order_in_layer = mod_order++;
        prof.mods.push_back(std::move(desc));
    }

    int rp_order = 0;
    for (const auto& rp : inst.resource_packs) {
        SourceDescriptor desc;
        desc.id = "rp:" + rp.name + ":" + std::to_string(rp_order);
        desc.display_name = rp.name;
        desc.layer = SourceLayer::ResourcePack;
        desc.path = rp.path;
        desc.enabled = rp.enabled;
        desc.order_in_layer = rp_order++;
        prof.resource_packs.push_back(std::move(desc));
    }

    return prof;
}

io::Result<std::string> serialize_asset_profile(const AssetProfile& profile) {
    auto encode_list = [](const std::vector<SourceDescriptor>& items) {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& d : items) {
            arr.push_back({
                {"id", d.id},
                {"display_name", d.display_name},
                {"path", io::path_to_utf8(d.path)},
                {"enabled", d.enabled},
                {"order", d.order_in_layer}
            });
        }
        return arr;
    };

    try {
        nlohmann::json j = {
            {"schema_version", 1},
            {"minecraft_version", profile.minecraft_version},
            {"target_pack_format", profile.target_pack_format},
            {"vanilla_client_jar", io::path_to_utf8(profile.vanilla_client_jar)},
            {"mods", encode_list(profile.mods)},
            {"resource_packs", encode_list(profile.resource_packs)}
        };
        return j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
    } catch (const std::exception& e) {
        return io::make_error(std::string("Failed serializing asset profile: ") + e.what());
    }
}

io::Result<AssetProfile> parse_asset_profile(std::string_view json_text) {
    try {
        const auto j = nlohmann::json::parse(json_text);
        AssetProfile prof;
        prof.minecraft_version = j.value("minecraft_version", "");
        prof.target_pack_format = j.value("target_pack_format", 46);
        prof.vanilla_client_jar = io::path_from_utf8(j.value("vanilla_client_jar", ""));

        auto decode_list = [&](const char* key, SourceLayer layer, std::vector<SourceDescriptor>& dst) {
            if (!j.contains(key) || !j[key].is_array()) {
                return;
            }
            int idx = 0;
            for (const auto& item : j[key]) {
                if (!item.is_object()) continue;
                SourceDescriptor desc;
                desc.id = item.value("id", "src_" + std::to_string(idx));
                desc.display_name = item.value("display_name", desc.id);
                desc.path = io::path_from_utf8(item.value("path", ""));
                desc.enabled = item.value("enabled", true);
                desc.order_in_layer = item.value("order", idx);
                desc.layer = layer;
                dst.push_back(std::move(desc));
                ++idx;
            }
        };

        decode_list("mods", SourceLayer::Mod, prof.mods);
        decode_list("resource_packs", SourceLayer::ResourcePack, prof.resource_packs);
        return prof;
    } catch (const std::exception& e) {
        return io::make_error(std::string("Failed to parse AssetProfile JSON: ") + e.what());
    }
}

io::Result<std::size_t> apply_profile_to_vfs(const AssetProfile& profile, AssetVfs& vfs) {
    vfs.set_target_pack_format(profile.target_pack_format);
    std::size_t mounted = 0;
    std::string first_nonfatal_error;
    std::size_t failed_count = 0;

    if (!profile.vanilla_client_jar.empty()) {
        SourceDescriptor vanilla;
        vanilla.id = "vanilla:" + profile.minecraft_version;
        vanilla.display_name = "Minecraft " + profile.minecraft_version;
        vanilla.layer = SourceLayer::VanillaBase;
        vanilla.path = profile.vanilla_client_jar;
        vanilla.enabled = true;
        auto res = vfs.add_path_source(std::move(vanilla));
        if (!res) {
            ++failed_count;
            if (first_nonfatal_error.empty()) first_nonfatal_error = res.error().message;
        } else {
            ++mounted;
        }
    }

    // Isolate per-mod / per-resource-pack failures so a single broken or missing JAR
    // (including a broken disabled mod) NEVER prevents mounting remaining mods and resource packs.
    for (const auto& m : profile.mods) {
        auto res = vfs.add_path_source(m);
        if (!res) {
            ++failed_count;
            if (first_nonfatal_error.empty()) first_nonfatal_error = res.error().message;
            continue;
        }
        ++mounted;
    }

    for (const auto& rp : profile.resource_packs) {
        auto res = vfs.add_path_source(rp);
        if (!res) {
            ++failed_count;
            if (first_nonfatal_error.empty()) first_nonfatal_error = res.error().message;
            continue;
        }
        ++mounted;
    }

    if (mounted == 0 && failed_count > 0) {
        return io::make_error(first_nonfatal_error);
    }
    return mounted;
}

} // namespace mmep::assets
