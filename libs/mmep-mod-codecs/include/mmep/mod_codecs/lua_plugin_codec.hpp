// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/mod_codecs/mod_codec.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mmep::mod_codecs {

struct LuaPluginRuntimeStats {
    std::atomic<std::uint64_t> runtime_errors{0};
    std::atomic<std::uint64_t> log_messages{0};
    std::atomic<bool> tripped{false};
    mutable std::mutex error_mutex;
    std::string last_runtime_error;
};

struct LuaPluginInfo {
    std::string id;                   // Stable identifier (filename stem or explicit ID)
    std::string name;                 // Human-readable plugin title
    std::string version;              // Optional semver string
    std::string author;               // Optional author name
    std::string description;          // Optional description
    std::filesystem::path file_path;  // Source `.lua` path (empty for inline/test plugins)
    std::string source_label;         // Display source label
    bool enabled = true;              // User toggle (persisted via settings.disabled_lua_plugins)
    bool valid = false;               // True if syntax, sandbox init & metadata validation succeeded
    std::optional<bool> occluder_override; // Optional global occluder override for handled blocks
    std::vector<std::string> handles; // Exact block IDs or glob prefix patterns ending in '*'
    std::string load_error;           // Non-empty if load/compile failed
    std::shared_ptr<LuaPluginRuntimeStats> runtime_stats;

    [[nodiscard]] std::string last_runtime_error() const {
        if (!runtime_stats) return {};
        std::lock_guard lock(runtime_stats->error_mutex);
        return runtime_stats->last_runtime_error;
    }
    [[nodiscard]] std::uint64_t runtime_error_count() const noexcept {
        return runtime_stats ? runtime_stats->runtime_errors.load(std::memory_order_relaxed) : 0;
    }
    [[nodiscard]] bool runtime_tripped() const noexcept {
        return runtime_stats ? runtime_stats->tripped.load(std::memory_order_relaxed) : false;
    }
};

// Immutable snapshot of user-installed sandboxed Lua 5.4 block-codec plugins.
// Thread-safe for concurrent lock-free reads from parallel meshing workers.
class LuaPluginRegistry {
public:
    static constexpr std::size_t kMaxPluginFileBytes = 512ULL * 1024ULL;
    static constexpr std::size_t kMaxVmMemoryBytes = 8ULL * 1024ULL * 1024ULL;
    static constexpr int kMaxInitInstructions = 100'000;
    static constexpr int kMaxEmitInstructions = 50'000;
    static constexpr std::size_t kMaxQuadsPerBlock = 1024;
    static constexpr std::size_t kMaxPluginsTotal = 128;

    LuaPluginRegistry();

    void clear();

    // Validates and registers a Lua plugin from in-memory source (useful for tests and tools).
    io::Result<std::size_t> load_from_string(
        std::string_view lua_source,
        std::string_view id,
        std::string_view source_label = "inline",
        bool enabled = true,
        const std::filesystem::path& file_path = {});

    // Reads a single `.lua` file (<= 512 KiB) and registers its metadata/source.
    io::Result<std::size_t> load_from_file(
        const std::filesystem::path& file_path,
        bool enabled = true);

    // Deterministically scans `dir` for sorted `*.lua` plugins (non-recursive).
    // Plugins whose `id` is in `disabled_ids` are still parsed for UI metadata but remain inactive.
    std::size_t load_from_directory(
        const std::filesystem::path& dir,
        const std::unordered_set<std::string>& disabled_ids = {});

    [[nodiscard]] const std::vector<LuaPluginInfo>& plugins() const noexcept { return plugins_; }
    [[nodiscard]] std::size_t total_plugin_count() const noexcept { return plugins_.size(); }
    [[nodiscard]] std::size_t active_plugin_count() const noexcept;
    [[nodiscard]] std::size_t handled_pattern_count() const noexcept {
        return exact_handles_.size() + prefix_handles_.size();
    }
    [[nodiscard]] bool has_active_handlers() const noexcept {
        return !exact_handles_.empty() || !prefix_handles_.empty();
    }
    [[nodiscard]] std::uint64_t generation_id() const noexcept { return generation_id_; }

    // Internal dispatch helpers used by LuaPluginCodec.
    [[nodiscard]] bool matches_block_id(std::string_view block_id) const noexcept;
    [[nodiscard]] std::optional<bool> occluder_override_for(std::string_view block_id) const noexcept;
    void collect_matching_plugins(std::string_view block_id, std::vector<std::size_t>& out_indices) const;
    [[nodiscard]] const std::string& plugin_source(std::size_t index) const;

private:
    struct TransparentHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view sv) const noexcept {
            return std::hash<std::string_view>{}(sv);
        }
        std::size_t operator()(const std::string& s) const noexcept {
            return std::hash<std::string_view>{}(s);
        }
    };

    void rebuild_dispatch_index();

    std::uint64_t generation_id_ = 0;
    std::vector<LuaPluginInfo> plugins_;
    std::vector<std::string> sources_;
    std::unordered_map<std::string, std::vector<std::size_t>, TransparentHash, std::equal_to<>> exact_handles_;
    std::vector<std::pair<std::string, std::size_t>> prefix_handles_;
};

// Creates an IModBlockCodec wrapping an immutable LuaPluginRegistry snapshot (priority 110).
[[nodiscard]] std::unique_ptr<IModBlockCodec> create_lua_plugin_codec(
    std::shared_ptr<const LuaPluginRegistry> registry);

// Helper that constructs a full ModCodecRegistry containing all built-in codecs plus optional Lua plugins.
[[nodiscard]] std::shared_ptr<const ModCodecRegistry> build_codec_registry_with_lua(
    std::shared_ptr<const LuaPluginRegistry> lua_plugins);

// Generates a clean, commented starter `.lua` plugin template ready for editing or AI assistance.
[[nodiscard]] std::string generate_starter_lua_plugin_template(
    std::string_view plugin_name = "My Mod Connected Blocks",
    const std::vector<std::string>& sample_block_ids = {});

} // namespace mmep::mod_codecs
