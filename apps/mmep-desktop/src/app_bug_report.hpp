// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace mmep::desktop {

struct BugReportInput {
    std::filesystem::path log_dir;
    std::filesystem::path active_log_path;
    std::string gpu_driver;
    std::string gpu_driver_info;
    std::string gpu_device_name;
    std::uint64_t gpu_vram_bytes = 0;
    std::string cpu_model;
    std::string storage_type;
    std::string video_driver;
    float display_scale = 1.0f;
    std::uint64_t rss_bytes = 0;
    std::uint64_t total_ram_bytes = 0;
    int max_gpu_vram_mb = 0;
    int worker_threads = 0;
    std::int32_t world_data_version = 0;
    std::string world_dimension_id;
    std::string client_jar_label;
    bool safe_mode = false;
    bool use_mipmaps = true;
    // Raw Windows crash.dmp contains stack/heap memory and OS paths; excluded by default for privacy.
    bool include_raw_minidump = false;
    // Optional extra private tokens (world folder names/paths, player names) to scrub from logs.
    std::vector<std::string> extra_private_strings;
    std::vector<std::pair<std::string, std::uint64_t>> enabled_mods;
    std::vector<std::pair<std::string, std::uint64_t>> enabled_resource_packs;
    std::vector<std::pair<std::string, std::size_t>> missing_blocks;
};

// Replaces home/profile directories, host/user identifiers, and private tokens with placeholders.
[[nodiscard]] std::string sanitize_bug_report_text(
    std::string text,
    const std::vector<std::string>& extra_private_strings = {});

// Creates a sanitized diagnostic ZIP archive in log_dir (or explicit_output_path if non-empty).
// Never includes launcher accounts, tokens, server lists, or world .mca files.
[[nodiscard]] mmep::io::Result<std::filesystem::path> create_bug_report_zip(
    const BugReportInput& input,
    const std::filesystem::path& explicit_output_path = {});

} // namespace mmep::desktop
