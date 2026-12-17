// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "app_state.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mmep::desktop::detail {

struct SpawnProbeResult {
    std::optional<mmep::world::BlockPos> pos;
    bool applies_to_dimension = false;
};

void wake_ui_loop();
[[nodiscard]] std::string get_env_str(const char* name);
[[nodiscard]] std::string_view loader_index_to_slug(int idx) noexcept;
[[nodiscard]] int infer_pack_format(std::int32_t data_version) noexcept;
[[nodiscard]] std::string to_lower_ascii(std::string_view input);
[[nodiscard]] std::string make_unique_source_id(
    const std::vector<mmep::assets::SourceDescriptor>& existing,
    std::string_view prefix,
    std::string_view base_name);
[[nodiscard]] std::string normalize_block_id(std::string_view raw);
[[nodiscard]] std::pair<mmep::world::BlockPos, mmep::world::BlockPos> clamp_box_to_session_y(
    const mmep::world::WorldSession& session,
    mmep::world::BlockPos lo,
    mmep::world::BlockPos hi,
    bool* was_clamped = nullptr) noexcept;
[[nodiscard]] std::vector<std::string> default_fallback_block_ids();
[[nodiscard]] SpawnProbeResult read_level_dat_spawn(
    const std::filesystem::path& world_dir,
    std::string_view dimension_id);
[[nodiscard]] bool is_ignorable_air_state(const mmep::world::BlockState& st) noexcept;
[[nodiscard]] bool probe_chunk_non_air_y(
    mmep::world::WorldSession& session,
    mmep::world::ChunkPos cpos,
    bool nether_mode,
    std::int32_t& io_min_y,
    std::int32_t& io_max_y);
[[nodiscard]] bool probe_box_non_air_y(
    mmep::world::WorldSession& session,
    std::int32_t lo_x,
    std::int32_t hi_x,
    std::int32_t lo_z,
    std::int32_t hi_z,
    bool nether_mode,
    std::int32_t& io_min_y,
    std::int32_t& io_max_y,
    std::size_t max_chunks = 256);
[[nodiscard]] std::optional<std::int32_t> probe_column_surface_y(
    mmep::world::WorldSession& session,
    std::int32_t wx,
    std::int32_t wz,
    bool nether_mode);
[[nodiscard]] std::filesystem::path resolve_autosave_root_dir();
[[nodiscard]] std::string make_autosave_dir_key(
    const std::filesystem::path& world_dir,
    std::string_view dimension_id);
[[nodiscard]] std::string format_unix_time_hms(std::int64_t unix_sec);
[[nodiscard]] std::string format_unix_datetime(std::int64_t unix_sec);

} // namespace mmep::desktop::detail
