// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>

namespace mmep::desktop {

struct ModFileMetadata {
    std::string display_name;
    std::string mod_id;
    std::string version;
    std::string authors;
    std::string description;
    std::string loader; // "Fabric", "Forge", "NeoForge", "Quilt", "ResourcePack", "JAR/ZIP", "Папка"
    std::uint64_t file_size_bytes = 0;
    std::size_t texture_count = 0;
    std::size_t model_count = 0;
    bool is_directory = false;
    bool probed = false;
};

// Свободно инспектирует локальный .jar/.zip или папку мода/ресурспака (без проверки хэшей и подписей)
[[nodiscard]] ModFileMetadata inspect_local_mod_metadata(const std::filesystem::path& path);

class ModMetadataCache {
public:
    [[nodiscard]] const ModFileMetadata& get(const std::filesystem::path& path);
    void invalidate(const std::filesystem::path& path);
    void clear();

private:
    std::unordered_map<std::string, ModFileMetadata> cache_;
};

} // namespace mmep::desktop
