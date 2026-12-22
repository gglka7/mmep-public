// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/assets/instance_scanner.hpp"
#include "mmep/io/hash.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/jar_classifier.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

namespace mmep::assets {
namespace {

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

void scan_mods_folder(const std::filesystem::path& mods_dir, std::vector<DiscoveredMod>& out) {
    std::error_code ec;
    if (!std::filesystem::is_directory(mods_dir, ec) || ec) {
        return;
    }

    for (const auto& entry : std::filesystem::directory_iterator(mods_dir, ec)) {
        if (ec) {
            break;
        }
        std::error_code fec;
        if (!entry.is_regular_file(fec) || fec) {
            continue;
        }
        const std::string fname = io::path_to_utf8(entry.path().filename());
        bool enabled = true;
        if (fname.ends_with(".jar")) {
            enabled = true;
        } else if (fname.ends_with(".jar.disabled")) {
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

    for (const auto& entry : std::filesystem::directory_iterator(rp_dir, ec)) {
        if (ec) {
            break;
        }
        std::error_code fec;
        const std::string fname = io::path_to_utf8(entry.path().filename());
        if (entry.is_regular_file(fec) && !fec && fname.ends_with(".zip")) {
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

    for (const auto& entry : std::filesystem::directory_iterator(saves_dir, ec)) {
        if (ec) {
            break;
        }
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
    const std::optional<std::string>& preferred_version) {
    std::error_code ec;
    if (!std::filesystem::is_directory(versions_dir, ec) || ec) {
        return std::nullopt;
    }
    if (preferred_version.has_value()) {
        const auto exact = versions_dir / *preferred_version / (*preferred_version + ".jar");
        if (std::filesystem::is_regular_file(exact, ec) && !ec) {
            return exact;
        }
    }
    return std::nullopt;
}

} // namespace

std::string_view launcher_kind_name(LauncherKind kind) noexcept {
    switch (kind) {
        case LauncherKind::CustomDirectory:   return "custom";
        case LauncherKind::OfficialMinecraft: return "official_minecraft";
        case LauncherKind::PrismLauncher:     return "prism_launcher";
        case LauncherKind::MultiMC:           return "multimc";
        case LauncherKind::ModrinthApp:       return "modrinth_app";
    }
    return "custom";
}

io::Result<DiscoveredInstance> scan_instance_directory(const std::filesystem::path& instance_dir) {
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
        if (inst.minecraft_version) {
            const auto shared_dir = instance_dir.parent_path().parent_path() /
                "libraries" / "com" / "mojang" / "minecraft" / *inst.minecraft_version;
            const auto shared_jar = shared_dir / ("minecraft-" + *inst.minecraft_version + "-client.jar");
            const auto alt_jar = shared_dir / (*inst.minecraft_version + ".jar");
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
        if (inst.minecraft_version) {
            const auto shared_jar = instance_dir.parent_path().parent_path() /
                "meta" / "versions" / *inst.minecraft_version / (*inst.minecraft_version + ".jar");
            if (std::filesystem::is_regular_file(shared_jar, ec)) {
                inst.vanilla_client_jar = shared_jar;
            }
        }
    } else if (std::filesystem::is_directory(instance_dir / "versions", ec)) {
        inst.launcher = LauncherKind::OfficialMinecraft;
        inst.vanilla_client_jar = find_vanilla_jar_in_versions(
            instance_dir / "versions", inst.minecraft_version);
    }

    scan_mods_folder(inst.game_dir / "mods", inst.mods);
    scan_resourcepacks_folder(inst.game_dir / "resourcepacks", inst.resource_packs);
    scan_saves_folder(inst.game_dir / "saves", inst.worlds);
    return inst;
}

std::vector<DiscoveredInstance> discover_local_instances() {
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
        for (const auto& entry : std::filesystem::directory_iterator(parent_dir, ec)) {
            if (ec) {
                break;
            }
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
        try_scan_children(*appdata / "PrismLauncher" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(*appdata / "PolyMC" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(*appdata / "ModrinthApp" / "profiles", LauncherKind::ModrinthApp);
    }
#else
    if (auto home = get_env_path("HOME")) {
        try_scan_single(*home / ".minecraft", LauncherKind::OfficialMinecraft);
        try_scan_children(*home / ".local" / "share" / "PrismLauncher" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(
            *home / ".var" / "app" / "org.prismlauncher.PrismLauncher" / "data" / "PrismLauncher" / "instances",
            LauncherKind::PrismLauncher);
        try_scan_children(*home / ".local" / "share" / "PolyMC" / "instances", LauncherKind::PrismLauncher);
        try_scan_children(
            *home / ".var" / "app" / "org.polymc.PolyMC" / "data" / "PolyMC" / "instances",
            LauncherKind::PrismLauncher);
        try_scan_children(*home / ".local" / "share" / "multimc" / "instances", LauncherKind::MultiMC);
        try_scan_children(*home / ".config" / "ModrinthApp" / "profiles", LauncherKind::ModrinthApp);
        try_scan_children(*home / ".local" / "share" / "ModrinthApp" / "profiles", LauncherKind::ModrinthApp);
        try_scan_children(
            *home / ".var" / "app" / "com.modrinth.ModrinthApp" / "data" / "ModrinthApp" / "profiles",
            LauncherKind::ModrinthApp);
    }
#endif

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

    nlohmann::json j = {
        {"schema_version", 1},
        {"minecraft_version", profile.minecraft_version},
        {"target_pack_format", profile.target_pack_format},
        {"vanilla_client_jar", io::path_to_utf8(profile.vanilla_client_jar)},
        {"mods", encode_list(profile.mods)},
        {"resource_packs", encode_list(profile.resource_packs)}
    };
    return j.dump(2);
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

    if (!profile.vanilla_client_jar.empty()) {
        SourceDescriptor vanilla;
        vanilla.id = "vanilla:" + profile.minecraft_version;
        vanilla.display_name = "Minecraft " + profile.minecraft_version;
        vanilla.layer = SourceLayer::VanillaBase;
        vanilla.path = profile.vanilla_client_jar;
        vanilla.enabled = true;
        auto res = vfs.add_path_source(std::move(vanilla));
        if (!res) {
            return res.error();
        }
        ++mounted;
    }

    for (const auto& m : profile.mods) {
        auto res = vfs.add_path_source(m);
        if (!res) {
            return res.error();
        }
        ++mounted;
    }

    for (const auto& rp : profile.resource_packs) {
        auto res = vfs.add_path_source(rp);
        if (!res) {
            return res.error();
        }
        ++mounted;
    }

    return mounted;
}

} // namespace mmep::assets
