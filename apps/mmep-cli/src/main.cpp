// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/io/hash.hpp"
#include "mmep/io/jar_classifier.hpp"
#include "mmep/nbt/tag.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <filesystem>
#include <iostream>
#include <string_view>

namespace {

void print_usage() {
    std::cout
        << "MMEP CLI v0.0.1\n"
        << "Usage:\n"
        << "  mmep-cli version\n"
        << "  mmep-cli inspect-jar <path-to-jar-or-zip>\n";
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
        {"path", path.filename().string()},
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

} // namespace

int main(int argc, char** argv) {
    if (argc <= 1 || std::string_view(argv[1]) == "version") {
        nlohmann::json info = {
            {"name", "MMEP"},
            {"version", "0.0.1"},
            {"io_backends", "libdeflate + lz4 + miniz"},
            {"nbt_ready", mmep::nbt::is_valid_tag_type(10)}
        };
        std::cout << info.dump(2) << '\n';
        return 0;
    }

    const std::string_view cmd = argv[1];
    if (cmd == "inspect-jar" && argc >= 3) {
        return cmd_inspect_jar(std::filesystem::path(argv[2]));
    }

    print_usage();
    return 1;
}
