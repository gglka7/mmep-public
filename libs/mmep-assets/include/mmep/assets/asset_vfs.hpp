// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mmep::assets {

enum class SourceLayer : std::uint8_t {
    BuiltinFallback = 0, // MMEP templates (lowest priority)
    VanillaBase     = 1, // Minecraft client.jar
    Mod             = 2, // Fabric / Quilt / NeoForge / Forge .jar
    ResourcePack    = 3, // User resource packs (highest priority)
};

struct SourceDescriptor {
    std::string id;
    std::string display_name;
    SourceLayer layer = SourceLayer::Mod;
    std::filesystem::path path; // Empty for in-memory test sources
    bool enabled = true;        // Boolean toggle (On/Off)
    int order_in_layer = 0;     // Higher value wins within the same layer
};

// Normalizes a virtual asset path ("assets/minecraft/...") and rejects zip-slip ("..", leading "/").
[[nodiscard]] std::optional<std::string> normalize_vfs_path(std::string_view raw_path);

// Converts a Minecraft resource location ("minecraft:block/stone", "modid:brick")
// into a VFS path ("assets/<ns>/<category>/<path><ext>").
[[nodiscard]] std::string resource_location_to_vfs_path(
    std::string_view location,
    std::string_view root_dir,
    std::string_view category,
    std::string_view extension);

// Layered, thread-safe, lazy-reading Virtual File System over JARs, ZIPs, and directories.
// Supports Minecraft pack.mcmeta `overlays` (version-conditional subdirectories) and `filter.block`.
class AssetVfs {
public:
    AssetVfs();
    ~AssetVfs();
    AssetVfs(const AssetVfs&) = delete;
    AssetVfs& operator=(const AssetVfs&) = delete;

    // Target resource pack format number (used to activate matching pack.mcmeta overlays).
    void set_target_pack_format(int pack_format);
    [[nodiscard]] int target_pack_format() const noexcept {
        return target_pack_format_.load(std::memory_order_acquire);
    }

    // Adds a ZIP/JAR file or filesystem directory as a VFS layer.
    [[nodiscard]] io::Result<bool> add_path_source(SourceDescriptor desc);

    // Adds an in-memory ZIP archive (used for unit tests and synthetic packs).
    [[nodiscard]] io::Result<bool> add_memory_zip_source(
        SourceDescriptor desc,
        std::span<const std::uint8_t> zip_bytes);

    // Boolean toggle for mods / resource packs (rebuilds index cleanly).
    bool set_source_enabled(std::string_view source_id, bool enabled);
    bool remove_source(std::string_view source_id);

    [[nodiscard]] std::vector<SourceDescriptor> list_sources() const;
    [[nodiscard]] std::size_t indexed_file_count() const;
    [[nodiscard]] std::uint64_t instance_id() const noexcept { return instance_id_; }
    [[nodiscard]] std::uint64_t revision() const noexcept {
        return revision_.load(std::memory_order_acquire);
    }

    // Thread-safe lazy reads from the highest-priority enabled layer.
    [[nodiscard]] bool exists(std::string_view vfs_path) const;
    [[nodiscard]] std::optional<std::string> resolve_owner_source(std::string_view vfs_path) const;

    [[nodiscard]] io::Result<std::vector<std::uint8_t>> read_bytes(
        std::string_view vfs_path,
        std::size_t max_bytes = 64ULL * 1024ULL * 1024ULL) const;

    [[nodiscard]] io::Result<std::string> read_string(
        std::string_view vfs_path,
        std::size_t max_bytes = 32ULL * 1024ULL * 1024ULL) const;

    // Reads all enabled layers that define vfs_path, ordered from lowest to highest priority.
    // Useful for merging additive metadata files (such as mmep_adapter.json) across mods and packs.
    [[nodiscard]] std::vector<std::pair<std::string, std::string>> read_all_strings(
        std::string_view vfs_path,
        std::size_t max_bytes = 4ULL * 1024ULL * 1024ULL) const;

    struct LayeredDocument {
        std::string source_id;
        std::string vfs_path;
        std::string content;
    };
    // Reads per-layer adapter documents in strict lowest->highest source priority order:
    // within each source, `assets/<ns>/mmep_adapter.json` precedes root `mmep_adapter.json`.
    [[nodiscard]] std::vector<LayeredDocument> read_all_adapter_documents(
        std::size_t max_bytes = 4ULL * 1024ULL * 1024ULL) const;

    // Lists all active virtual paths matching prefix and optional suffix (sorted, deduplicated).
    [[nodiscard]] std::vector<std::string> list_paths(
        std::string_view prefix,
        std::string_view suffix = {}) const;

private:
    struct SourceEntry;

    void rebuild_index_locked();

    mutable std::shared_mutex mutex_;
    std::uint64_t instance_id_ = 0;
    std::atomic<std::uint64_t> revision_{1};
    std::atomic<int> target_pack_format_{46}; // Default modern format; overridden per opened world version
    std::uint64_t next_insertion_seq_ = 1;
    std::vector<std::shared_ptr<SourceEntry>> sources_;

    struct ResolvedRef {
        std::shared_ptr<const SourceEntry> source;
        std::string actual_entry_path; // May point inside an overlay directory or filesystem subpath
    };
    std::unordered_map<std::string, ResolvedRef> active_index_;
};

} // namespace mmep::assets
