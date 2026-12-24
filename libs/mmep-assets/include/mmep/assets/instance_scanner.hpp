// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/io/result.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::assets {

enum class LauncherKind {
    CustomDirectory,
    OfficialMinecraft,
    PrismLauncher,
    MultiMC,
    ModrinthApp,
    CurseForge,
    ATLauncher,
    GDLauncher,
    FTBApp,
    XMCL,
    LegacyLauncher,
};

[[nodiscard]] std::string_view launcher_kind_name(LauncherKind kind) noexcept;

struct DiscoveredMod {
    std::string id;
    std::string display_name;
    std::string version;
    std::string loader; // "fabric", "quilt", "neoforge", "forge", "unknown"
    std::filesystem::path path;
    bool enabled = true; // false if filename ends with ".disabled"
};

struct DiscoveredResourcePack {
    std::string name;
    std::filesystem::path path; // ZIP file or unpacked directory
    bool enabled = true;
};

struct DiscoveredWorld {
    std::string name;
    std::filesystem::path path;
};

struct DiscoveredInstance {
    LauncherKind launcher = LauncherKind::CustomDirectory;
    std::string name;
    std::filesystem::path root_dir;
    std::filesystem::path game_dir; // Root containing mods/, resourcepacks/, saves/
    std::optional<std::string> minecraft_version;
    std::optional<std::string> mod_loader;
    std::optional<std::filesystem::path> vanilla_client_jar;

    std::vector<DiscoveredMod> mods;
    std::vector<DiscoveredResourcePack> resource_packs;
    std::vector<DiscoveredWorld> worlds;
};

// Serialized per-project environment configuration (mmep_profile.json)
struct AssetProfile {
    std::string minecraft_version;
    int target_pack_format = 46;
    std::filesystem::path vanilla_client_jar;
    std::vector<SourceDescriptor> mods;
    std::vector<SourceDescriptor> resource_packs;
};

// Scans a single Minecraft / Prism / MultiMC / Modrinth / custom folder.
[[nodiscard]] io::Result<DiscoveredInstance> scan_instance_directory(
    const std::filesystem::path& instance_dir);

// Discovers locally installed launchers & instances on the current machine (read-only, zero network).
[[nodiscard]] std::vector<DiscoveredInstance> discover_local_instances(
    const std::vector<std::filesystem::path>& extra_search_dirs = {});

// Builds an AssetProfile from a scanned instance.
[[nodiscard]] AssetProfile build_profile_from_instance(const DiscoveredInstance& inst);

// Saves / loads AssetProfile to/from JSON (e.g. mmep_profile.json).
[[nodiscard]] io::Result<std::string> serialize_asset_profile(const AssetProfile& profile);
[[nodiscard]] io::Result<AssetProfile> parse_asset_profile(std::string_view json_text);

// Mounts all layers of an AssetProfile into an AssetVfs (respecting enabled flags and layer order).
[[nodiscard]] io::Result<std::size_t> apply_profile_to_vfs(
    const AssetProfile& profile,
    AssetVfs& vfs);

} // namespace mmep::assets
