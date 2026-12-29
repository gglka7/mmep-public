// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_bug_report.hpp"
#include "app_logging.hpp"
#include "app_state_internal.hpp"
#include "ui_layout_internal.hpp"

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/structure_importer.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/net/http_client.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_generator.hpp"

#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>

namespace mmep::desktop {
using namespace mmep::desktop::detail;

namespace detail {

void wake_ui_loop() {
    SDL_Event wake{};
    wake.type = SDL_EVENT_USER;
    SDL_PushEvent(&wake);
}

std::string get_env_str(const char* name) {
    return mmep::io::get_env_utf8(name);
}

std::string_view loader_index_to_slug(int idx) noexcept {
    switch (idx) {
        case 1: return "fabric";
        case 2: return "forge";
        case 3: return "neoforge";
        case 4: return "quilt";
        default: return {};
    }
}

int infer_pack_format(std::int32_t data_version) noexcept {
    if (data_version >= 4700) {
        return 64;
    }
    if (data_version >= 4300) {
        return 55;
    }
    if (data_version >= 4080) {
        return 42;
    }
    if (data_version >= 3837) {
        return 32;
    }
    if (data_version >= 3463) {
        return 15;
    }
    return 46;
}

std::string to_lower_ascii(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (unsigned char ch : input) {
        if (ch >= 'A' && ch <= 'Z') {
            out.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

std::string make_unique_source_id(
    const std::vector<mmep::assets::SourceDescriptor>& existing,
    std::string_view prefix,
    std::string_view base_name) {
    const std::string candidate = std::string(prefix) + ":" + std::string(base_name);
    auto exists_id = [&](std::string_view id) {
        return std::any_of(existing.begin(), existing.end(), [&](const auto& desc) {
            return desc.id == id;
        });
    };

    if (!exists_id(candidate)) {
        return candidate;
    }

    for (int suffix = 2; suffix < 10000; ++suffix) {
        const std::string numbered = candidate + "#" + std::to_string(suffix);
        if (!exists_id(numbered)) {
            return numbered;
        }
    }
    return candidate + "#extra";
}

std::string normalize_block_id(std::string_view raw) {
    // Allow pasting full blockstate syntax like "oak_stairs[facing=north]" and strip to ID part
    if (const auto br = raw.find('['); br != std::string_view::npos) {
        raw = raw.substr(0, br);
    }
    auto res = mmep::world::normalize_and_validate_resource_id(raw);
    if (res.ok()) {
        return res.value();
    }
    std::string trimmed;
    for (unsigned char ch : raw) {
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            trimmed.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a')
                                                       : static_cast<char>(ch));
        }
    }
    if (trimmed.empty()) {
        return "minecraft:stone";
    }
    if (trimmed.find(':') == std::string::npos) {
        return "minecraft:" + trimmed;
    }
    return trimmed;
}

std::pair<mmep::world::BlockPos, mmep::world::BlockPos> clamp_box_to_session_y(
    const mmep::world::WorldSession& session,
    mmep::world::BlockPos lo,
    mmep::world::BlockPos hi,
    bool* was_clamped) noexcept {
    const std::int32_t min_y = session.min_valid_y();
    const std::int32_t max_y = session.max_valid_y();
    if (hi.y < min_y || lo.y > max_y) {
        if (was_clamped != nullptr) {
            *was_clamped = true;
        }
        // Return an inverted (empty) Y interval so callers abort instead of collapsing
        // an out-of-range selection onto a 1-block ceiling/bedrock slab!
        lo.y = max_y + 1;
        hi.y = min_y - 1;
        return {lo, hi};
    }
    const std::int32_t clamped_lo_y = std::clamp(lo.y, min_y, max_y);
    const std::int32_t clamped_hi_y = std::clamp(hi.y, min_y, max_y);
    if (was_clamped != nullptr) {
        *was_clamped = (clamped_lo_y != lo.y || clamped_hi_y != hi.y);
    }
    lo.y = clamped_lo_y;
    hi.y = clamped_hi_y;
    return {lo, hi};
}

std::vector<std::string> default_fallback_block_ids() {
    return curated_default_block_ids();
}

// SpawnProbeResult declared in app_state_internal.hpp

SpawnProbeResult read_level_dat_spawn(
    const std::filesystem::path& world_dir,
    std::string_view dimension_id) {
    SpawnProbeResult result{};
    const auto level_dat = world_dir / "level.dat";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(level_dat, ec) || ec) {
        return result;
    }

    auto parsed = mmep::nbt::read_nbt_file(level_dat);
    if (!parsed) {
        return result;
    }
    const auto* root = parsed.value().tag.as_compound();
    if (root == nullptr) {
        return result;
    }
    const auto* data = root->get_compound("Data");
    if (data == nullptr) {
        return result;
    }

    // 1. Современный формат 1.21.9+ / 26.1+ / 26.3+: Data/spawn/pos ([I; x,y,z] или List)
    if (const auto* spawn_comp = data->get_compound("spawn")) {
        std::optional<mmep::world::BlockPos> modern_pos;
        if (const auto* pos_tag = spawn_comp->get("pos")) {
            if (const auto* arr = pos_tag->as_int_array(); arr != nullptr && arr->size() >= 3) {
                modern_pos = mmep::world::BlockPos{(*arr)[0], (*arr)[1], (*arr)[2]};
            } else if (const auto* list = pos_tag->as_list(); list != nullptr && list->size() >= 3) {
                const auto x = list->items[0].as_int();
                const auto y = list->items[1].as_int();
                const auto z = list->items[2].as_int();
                if (x && y && z) {
                    modern_pos = mmep::world::BlockPos{*x, *y, *z};
                }
            }
        }
        if (modern_pos.has_value()) {
            const auto* spawn_dim = spawn_comp->get_string("dimension");
            const bool dim_match =
                (spawn_dim == nullptr)
                    ? (dimension_id == "minecraft:overworld")
                    : (*spawn_dim == dimension_id);
            result.pos = modern_pos;
            result.applies_to_dimension = dim_match;
            if (dim_match) {
                return result;
            }
        }
    }

    // 2. Классический формат 1.18 - 1.21.8: Data/SpawnX, SpawnY, SpawnZ
    const auto sx = data->get_int("SpawnX");
    const auto sy = data->get_int("SpawnY");
    const auto sz = data->get_int("SpawnZ");
    if (sx && sy && sz) {
        result.pos = mmep::world::BlockPos{*sx, *sy, *sz};
        result.applies_to_dimension = (dimension_id == "minecraft:overworld");
        if (result.applies_to_dimension) {
            return result;
        }
    }

    // 3. Запасной вариант для Незера/Энда: позиция одиночного игрока Data/Player/Pos
    if (const auto* player = data->get_compound("Player")) {
        const auto* p_dim = player->get_string("Dimension");
        if (p_dim != nullptr && *p_dim == dimension_id) {
            if (const auto* p_pos = player->get_list("Pos"); p_pos != nullptr && p_pos->size() >= 3) {
                const auto px = p_pos->items[0].as_double();
                const auto py = p_pos->items[1].as_double();
                const auto pz = p_pos->items[2].as_double();
                if (px && py && pz) {
                    result.pos = mmep::world::BlockPos{
                        static_cast<std::int32_t>(std::floor(*px)),
                        static_cast<std::int32_t>(std::floor(*py)),
                        static_cast<std::int32_t>(std::floor(*pz)),
                    };
                    result.applies_to_dimension = true;
                    return result;
                }
            }
        }
    }

    return result;
}

bool is_ignorable_air_state(const mmep::world::BlockState& st) noexcept {
    if (st.is_air()) {
        return true;
    }
    return st.id == "minecraft:light" || st.id == "minecraft:structure_void";
}

bool probe_chunk_non_air_y(
    mmep::world::WorldSession& session,
    mmep::world::ChunkPos cpos,
    bool nether_mode,
    std::int32_t& io_min_y,
    std::int32_t& io_max_y) {
    auto chunk_res = session.get_chunk_shared(cpos);
    if (!chunk_res || !chunk_res.value()) {
        return false;
    }

    const auto& interner = session.block_interner();
    bool found_any = false;

    for (const auto& [sec_y, sec] : chunk_res.value()->sections) {
        if (!sec || !sec->has_block_states()) {
            continue;
        }
        (void)nether_mode;
        const std::int32_t base_y = static_cast<std::int32_t>(sec_y) * 16;
        constexpr int max_ly = 15;

        if (sec->is_uniform_blocks()) {
            const auto only_sid = sec->block_palette().empty()
                ? mmep::world::kAirStateId
                : sec->block_palette()[0];
            if (only_sid == mmep::world::kAirStateId || is_ignorable_air_state(interner.get(only_sid))) {
                continue;
            }
            io_min_y = std::min(io_min_y, base_y);
            io_max_y = std::max(io_max_y, base_y + max_ly);
            found_any = true;
            continue;
        }

        // Ищем нижний невоздушный слой секции
        int low_ly = -1;
        for (int ly = 0; ly <= max_ly && low_ly < 0; ++ly) {
            for (int lz = 0; lz < 16 && low_ly < 0; ++lz) {
                for (int lx = 0; lx < 16; ++lx) {
                    const auto sid = sec->get_block(lx, ly, lz);
                    if (sid != mmep::world::kAirStateId && !is_ignorable_air_state(interner.get(sid))) {
                        low_ly = ly;
                        break;
                    }
                }
            }
        }
        if (low_ly < 0) {
            continue;
        }

        // Ищем верхний невоздушный слой секции
        int high_ly = low_ly;
        for (int ly = max_ly; ly > low_ly; --ly) {
            bool hit = false;
            for (int lz = 0; lz < 16 && !hit; ++lz) {
                for (int lx = 0; lx < 16; ++lx) {
                    const auto sid = sec->get_block(lx, ly, lz);
                    if (sid != mmep::world::kAirStateId && !is_ignorable_air_state(interner.get(sid))) {
                        high_ly = ly;
                        hit = true;
                        break;
                    }
                }
            }
            if (hit) {
                break;
            }
        }

        io_min_y = std::min(io_min_y, base_y + low_ly);
        io_max_y = std::max(io_max_y, base_y + high_ly);
        found_any = true;
    }

    return found_any;
}

bool probe_box_non_air_y(
    mmep::world::WorldSession& session,
    std::int32_t lo_x,
    std::int32_t hi_x,
    std::int32_t lo_z,
    std::int32_t hi_z,
    bool nether_mode,
    std::int32_t& io_min_y,
    std::int32_t& io_max_y,
    std::size_t max_chunks) {
    const std::int32_t cx0 = mmep::world::block_to_chunk(lo_x);
    const std::int32_t cx1 = mmep::world::block_to_chunk(hi_x);
    const std::int32_t cz0 = mmep::world::block_to_chunk(lo_z);
    const std::int32_t cz1 = mmep::world::block_to_chunk(hi_z);

    const std::int64_t total_chunks =
        static_cast<std::int64_t>(cx1 - cx0 + 1) * static_cast<std::int64_t>(cz1 - cz0 + 1);
    if (total_chunks <= 0 || static_cast<std::size_t>(total_chunks) > max_chunks) {
        return false;
    }

    const auto& interner = session.block_interner();
    bool found_any = false;

    for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
        const int lz0 = std::max(0, static_cast<int>(lo_z - cz * 16));
        const int lz1 = std::min(15, static_cast<int>(hi_z - cz * 16));
        for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
            const int lx0 = std::max(0, static_cast<int>(lo_x - cx * 16));
            const int lx1 = std::min(15, static_cast<int>(hi_x - cx * 16));

            auto chunk_res = session.get_chunk_shared(mmep::world::ChunkPos{cx, cz});
            if (!chunk_res || !chunk_res.value()) {
                continue;
            }
            for (const auto& [sec_y, sec] : chunk_res.value()->sections) {
                if (!sec || !sec->has_block_states()) {
                    continue;
                }
                (void)nether_mode;
                const std::int32_t base_y = static_cast<std::int32_t>(sec_y) * 16;
                constexpr int max_ly = 15;

                if (sec->is_uniform_blocks()) {
                    const auto only_sid = sec->block_palette().empty()
                        ? mmep::world::kAirStateId
                        : sec->block_palette()[0];
                    if (only_sid == mmep::world::kAirStateId || is_ignorable_air_state(interner.get(only_sid))) {
                        continue;
                    }
                    io_min_y = std::min(io_min_y, base_y);
                    io_max_y = std::max(io_max_y, base_y + max_ly);
                    found_any = true;
                    continue;
                }

                // Нижний невоздушный блок строго в пределах [lx0..lx1] x [lz0..lz1]
                int low_ly = -1;
                for (int ly = 0; ly <= max_ly && low_ly < 0; ++ly) {
                    for (int lz = lz0; lz <= lz1 && low_ly < 0; ++lz) {
                        for (int lx = lx0; lx <= lx1; ++lx) {
                            const auto sid = sec->get_block(lx, ly, lz);
                            if (sid != mmep::world::kAirStateId &&
                                !is_ignorable_air_state(interner.get(sid))) {
                                low_ly = ly;
                                break;
                            }
                        }
                    }
                }
                if (low_ly < 0) {
                    continue;
                }

                // Самый высокий невоздушный блок строго в пределах [lx0..lx1] x [lz0..lz1]
                int high_ly = low_ly;
                for (int ly = max_ly; ly > low_ly; --ly) {
                    bool hit = false;
                    for (int lz = lz0; lz <= lz1 && !hit; ++lz) {
                        for (int lx = lx0; lx <= lx1; ++lx) {
                            const auto sid = sec->get_block(lx, ly, lz);
                            if (sid != mmep::world::kAirStateId &&
                                !is_ignorable_air_state(interner.get(sid))) {
                                high_ly = ly;
                                hit = true;
                                break;
                            }
                        }
                    }
                    if (hit) {
                        break;
                    }
                }

                io_min_y = std::min(io_min_y, base_y + low_ly);
                io_max_y = std::max(io_max_y, base_y + high_ly);
                found_any = true;
            }
        }
    }

    return found_any;
}

std::filesystem::path resolve_autosave_root_dir() {
    if (const std::string custom = get_env_str("MMEP_AUTOSAVE_DIR"); !custom.empty()) {
        return mmep::io::path_from_utf8(custom);
    }

    if (const char* base = SDL_GetBasePath(); base != nullptr && base[0] != '\0') {
        std::error_code ec;
        const std::filesystem::path exe_dir = mmep::io::path_from_utf8(base);
        if (std::filesystem::is_directory(exe_dir / "autosave", ec) ||
            std::filesystem::is_directory(exe_dir / "logs", ec) ||
            std::filesystem::exists(exe_dir / "portable.mode", ec)) {
            return exe_dir / "autosave";
        }
    }

#ifdef _WIN32
    if (const std::string local_app = get_env_str("LOCALAPPDATA"); !local_app.empty()) {
        return mmep::io::path_from_utf8(local_app) / "mmep" / "autosave";
    }
#else
    if (const std::string xdg_state = get_env_str("XDG_STATE_HOME"); !xdg_state.empty()) {
        return mmep::io::path_from_utf8(xdg_state) / "mmep" / "autosave";
    }
    if (const std::string home = get_env_str("HOME"); !home.empty()) {
        return mmep::io::path_from_utf8(home) / ".local" / "state" / "mmep" / "autosave";
    }
#endif
    return std::filesystem::temp_directory_path() / "mmep-autosave";
}

std::string make_autosave_dir_key(
    const std::filesystem::path& world_dir,
    std::string_view dimension_id) {
    std::error_code ec;
    const std::filesystem::path norm = std::filesystem::weakly_canonical(world_dir, ec);
    const std::string payload =
        mmep::io::path_to_utf8(ec ? world_dir : norm) + "|" + std::string(dimension_id);

    std::uint64_t h1 = 14695981039346656037ULL;
    std::uint64_t h2 = 1099511628211ULL ^ 0x9E3779B97F4A7C15ULL;
    for (unsigned char c : payload) {
        h1 ^= static_cast<std::uint64_t>(c);
        h1 *= 1099511628211ULL;
        h2 ^= static_cast<std::uint64_t>(c) + 0x517CC1B727220A95ULL;
        h2 *= 1099511628211ULL;
    }

    std::string slug;
    const std::string raw_name = mmep::io::path_to_utf8(world_dir.filename());
    for (unsigned char ch : raw_name) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_') {
            slug.push_back(static_cast<char>(ch));
            if (slug.size() >= 20) {
                break;
            }
        }
    }
    if (slug.empty()) {
        slug = "world";
    }

    char hex_buf[36];
    std::snprintf(
        hex_buf,
        sizeof(hex_buf),
        "%016llx%08llx",
        static_cast<unsigned long long>(h1),
        static_cast<unsigned long long>(h2 & 0xFFFFFFFFULL));
    return slug + "_" + hex_buf;
}

std::string format_unix_time_hms(std::int64_t unix_sec) {
    const std::time_t tt = static_cast<std::time_t>(unix_sec);
    std::tm tm_val{};
#ifdef _WIN32
    if (localtime_s(&tm_val, &tt) != 0) {
        return "--:--:--";
    }
#else
    if (localtime_r(&tt, &tm_val) == nullptr) {
        return "--:--:--";
    }
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
    return buf;
}

std::string format_unix_datetime(std::int64_t unix_sec) {
    const std::time_t tt = static_cast<std::time_t>(unix_sec);
    std::tm tm_val{};
#ifdef _WIN32
    if (localtime_s(&tm_val, &tt) != 0) {
        return "неизвестно";
    }
#else
    if (localtime_r(&tt, &tm_val) == nullptr) {
        return "неизвестно";
    }
#endif
    char buf[48];
    std::snprintf(
        buf,
        sizeof(buf),
        "%04d-%02d-%02d %02d:%02d:%02d",
        tm_val.tm_year + 1900,
        tm_val.tm_mon + 1,
        tm_val.tm_mday,
        tm_val.tm_hour,
        tm_val.tm_min,
        tm_val.tm_sec);
    return buf;
}

std::optional<std::int32_t> probe_column_surface_y(
    mmep::world::WorldSession& session,
    std::int32_t world_x,
    std::int32_t world_z,
    bool nether_mode) {
    const mmep::world::ChunkPos cpos{
        mmep::world::block_to_chunk(world_x),
        mmep::world::block_to_chunk(world_z),
    };
    auto chunk_res = session.get_chunk_shared(cpos);
    if (!chunk_res || !chunk_res.value()) {
        return std::nullopt;
    }

    const int lx = mmep::world::block_local_in_section(world_x);
    const int lz = mmep::world::block_local_in_section(world_z);
    const auto& interner = session.block_interner();
    bool passed_ceiling = !nether_mode;

    for (auto it = chunk_res.value()->sections.rbegin();
         it != chunk_res.value()->sections.rend();
         ++it) {
        const std::int32_t base_y = static_cast<std::int32_t>(it->first) * 16;
        const auto& sec = it->second;
        if (!sec || !sec->has_block_states()) {
            continue;
        }
        if (nether_mode && base_y > 126) {
            continue;
        }
        const int max_ly = (nether_mode && base_y + 15 > 126) ? (126 - base_y) : 15;

        if (sec->is_uniform_blocks()) {
            const auto only_sid = sec->block_palette().empty()
                ? mmep::world::kAirStateId
                : sec->block_palette()[0];
            const bool is_air = (only_sid == mmep::world::kAirStateId || is_ignorable_air_state(interner.get(only_sid)));
            if (is_air) {
                passed_ceiling = true;
                continue;
            }
            if (passed_ceiling) {
                return base_y + max_ly;
            }
            continue;
        }

        for (int ly = max_ly; ly >= 0; --ly) {
            const auto sid = sec->get_block(lx, ly, lz);
            const bool is_air = (sid == mmep::world::kAirStateId || is_ignorable_air_state(interner.get(sid)));
            if (!passed_ceiling) {
                if (is_air) {
                    passed_ceiling = true;
                }
                continue;
            }
            if (!is_air) {
                return base_y + ly;
            }
        }
    }

    return std::nullopt;
}


} // namespace detail

std::string_view viewport_mode_label(ViewportMode mode) noexcept {
    switch (mode) {
        case ViewportMode::Map2D:          return "2D Карта";
        case ViewportMode::Perspective3D:  return "3D";
        case ViewportMode::TopDownOrtho3D: return "Орто Сверху";
        case ViewportMode::IsometricIndev: return "2.5D Indev";
    }
    return "2D Карта";
}

std::optional<std::int32_t> ActiveMap2DMetadata::surface_y_at(
    std::int32_t world_x,
    std::int32_t world_z) const noexcept {
    if (!valid || width <= 0 || height <= 0 ||
        heights.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {
        return std::nullopt;
    }
    const int bpp = (blocks_per_pixel > 0) ? blocks_per_pixel : 1;
    const std::int64_t dx = static_cast<std::int64_t>(world_x) - static_cast<std::int64_t>(origin_block_x());
    const std::int64_t dz = static_cast<std::int64_t>(world_z) - static_cast<std::int64_t>(origin_block_z());
    if (dx < 0 || dz < 0) {
        return std::nullopt;
    }
    const std::int64_t lx = dx / bpp;
    const std::int64_t lz = dz / bpp;
    if (lx < 0 || lz < 0 || lx >= width || lz >= height) {
        return std::nullopt;
    }
    const std::int16_t h = heights[static_cast<std::size_t>(lz) * static_cast<std::size_t>(width) +
                                   static_cast<std::size_t>(lx)];
    if (h == mmep::render::Map2DImage::kEmptyHeight) {
        return std::nullopt;
    }
    return static_cast<std::int32_t>(h);
}

std::optional<std::pair<std::int32_t, std::int32_t>> ActiveMap2DMetadata::surface_y_range_in_box(
    std::int32_t min_x,
    std::int32_t min_z,
    std::int32_t max_x,
    std::int32_t max_z) const noexcept {
    if (!valid || width <= 0 || height <= 0 ||
        heights.size() != static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {
        return std::nullopt;
    }

    const int bpp = (blocks_per_pixel > 0) ? blocks_per_pixel : 1;
    const std::int64_t ox = origin_block_x();
    const std::int64_t oz = origin_block_z();
    const std::int64_t span_w = static_cast<std::int64_t>(width) * bpp;
    const std::int64_t span_h = static_cast<std::int64_t>(height) * bpp;
    if (static_cast<std::int64_t>(std::max(min_x, max_x)) < ox ||
        static_cast<std::int64_t>(std::min(min_x, max_x)) >= ox + span_w ||
        static_cast<std::int64_t>(std::max(min_z, max_z)) < oz ||
        static_cast<std::int64_t>(std::min(min_z, max_z)) >= oz + span_h) {
        return std::nullopt;
    }

    const std::int64_t lx0 = std::clamp<std::int64_t>((static_cast<std::int64_t>(std::min(min_x, max_x)) - ox) / bpp, 0, width - 1);
    const std::int64_t lx1 = std::clamp<std::int64_t>((static_cast<std::int64_t>(std::max(min_x, max_x)) - ox) / bpp, 0, width - 1);
    const std::int64_t lz0 = std::clamp<std::int64_t>((static_cast<std::int64_t>(std::min(min_z, max_z)) - oz) / bpp, 0, height - 1);
    const std::int64_t lz1 = std::clamp<std::int64_t>((static_cast<std::int64_t>(std::max(min_z, max_z)) - oz) / bpp, 0, height - 1);
    if (lx0 > lx1 || lz0 > lz1) {
        return std::nullopt;
    }

    std::int32_t lo_y = std::numeric_limits<std::int32_t>::max();
    std::int32_t hi_y = std::numeric_limits<std::int32_t>::min();
    bool found = false;
    const std::size_t w = static_cast<std::size_t>(width);

    for (std::int64_t lz = lz0; lz <= lz1; ++lz) {
        const std::size_t row_off = static_cast<std::size_t>(lz) * w;
        for (std::int64_t lx = lx0; lx <= lx1; ++lx) {
            const std::int16_t h = heights[row_off + static_cast<std::size_t>(lx)];
            if (h != mmep::render::Map2DImage::kEmptyHeight) {
                const auto hy = static_cast<std::int32_t>(h);
                lo_y = std::min(lo_y, hy);
                hi_y = std::max(hi_y, hy);
                found = true;
            }
        }
    }

    if (!found) {
        return std::nullopt;
    }
    return std::make_pair(lo_y, hi_y);
}

std::string_view gpu_backend_pref_label(GpuBackendPreference pref) noexcept {
    switch (pref) {
        case GpuBackendPreference::Auto:       return "Авто (Vulkan / D3D12)";
        case GpuBackendPreference::Vulkan:     return "Vulkan";
        case GpuBackendPreference::Direct3D12: return "Direct3D 12";
    }
    return "Авто (Vulkan / D3D12)";
}

std::string_view gpu_backend_cli_arg(GpuBackendPreference pref) noexcept {
    switch (pref) {
        case GpuBackendPreference::Auto:       return "--backend=auto";
        case GpuBackendPreference::Vulkan:     return "--backend=vulkan";
        case GpuBackendPreference::Direct3D12: return "--backend=d3d12";
    }
    return "--backend=auto";
}

std::string_view editor_tool_label(EditorTool tool) noexcept {
    switch (tool) {
        case EditorTool::SelectBox:   return "Выделение (Box)";
        case EditorTool::BrushCube:   return "Кисть: Куб";
        case EditorTool::BrushSphere: return "Кисть: Сфера";
        case EditorTool::BrushSmooth: return "Кисть: Сглаживание";
        case EditorTool::BrushBiome:  return "Кисть: Биом";
        case EditorTool::Eyedropper:  return "Пипетка";
        case EditorTool::PasteStamp:  return "Штамп вставки";
    }
    return "Выделение (Box)";
}

std::string_view export_preset_label(ExportPreset preset) noexcept {
    switch (preset) {
        case ExportPreset::BlenderGlb:      return "Blender Cycles/EEVEE (.glb, 1м, Cave Culling)";
        case ExportPreset::BlenderObj:      return "Blender Classic / MCprep (.obj + текстуры)";
        case ExportPreset::MineImatorSchem: return "Mine-imator 2.1 Vanilla (.schem)";
        case ExportPreset::ModpackFullGlb:  return "Полный модпаковый (.glb без вырезания пещер)";
    }
    return "Blender Cycles/EEVEE (.glb)";
}

void DialogQueue::push(DialogAction action, std::filesystem::path path) {
    {
        std::lock_guard lock(mutex);
        DialogEvent ev{};
        ev.action = action;
        ev.path = std::move(path);
        pending.push_back(std::move(ev));
    }
    wake_ui_loop();
}

void DialogQueue::push_many(DialogAction action, std::vector<std::filesystem::path> paths) {
    if (paths.empty()) {
        return;
    }
    {
        std::lock_guard lock(mutex);
        DialogEvent ev{};
        ev.action = action;
        ev.path = paths.front();
        ev.paths = std::move(paths);
        pending.push_back(std::move(ev));
    }
    wake_ui_loop();
}

void DialogQueue::push_cancelled(DialogAction action) {
    {
        std::lock_guard lock(mutex);
        DialogEvent ev{};
        ev.action = action;
        ev.cancelled = true;
        pending.push_back(std::move(ev));
    }
    wake_ui_loop();
}

std::vector<DialogEvent> DialogQueue::drain() {
    std::lock_guard lock(mutex);
    std::vector<DialogEvent> out;
    out.reserve(pending.size());
    while (!pending.empty()) {
        out.push_back(std::move(pending.front()));
        pending.pop_front();
    }
    return out;
}

AppState::AppState()
    : vfs(std::make_shared<mmep::assets::AssetVfs>()) {
    auto init_adapters = std::make_shared<mmep::assets::ModAdapterRegistry>();
    init_adapters->load_builtin_defaults();
    mod_adapters = std::move(init_adapters);
    mesh_options.adapters = mod_adapters.get();
    mesh_options.mod_codecs = mod_codecs_registry.get();
    settings = load_user_settings();
    reload_lua_plugins_from_disk();
    apply_export_preset(ExportPreset::BlenderGlb);
    apply_settings_to_runtime();
    vfs_block_ids = default_fallback_block_ids();
    discovered_client_jars = discover_local_client_jars(settings.custom_launcher_dirs);
    discovered_programmer_art_packs = discover_local_programmer_art_packs();
    refresh_local_instances();

    // Автоматически восстанавливаем сохранённый client.jar, Programmer Art и стек модов/ресурспаков
    bool need_initial_vfs = false;
    if (!settings.default_vanilla_client_jar.empty()) {
        std::error_code ec;
        const auto jar_p = mmep::io::path_from_utf8(settings.default_vanilla_client_jar);
        if (std::filesystem::is_regular_file(jar_p, ec) && !ec) {
            asset_profile.vanilla_client_jar = jar_p;
            need_initial_vfs = true;
        }
    }
    if (!settings.programmer_art_path.empty()) {
        std::error_code ec;
        const auto pa_p = mmep::io::path_from_utf8(settings.programmer_art_path);
        if (std::filesystem::is_regular_file(pa_p, ec) && !ec) {
            programmer_art_path = pa_p;
        }
    }
    if (programmer_art_path.empty() && !discovered_programmer_art_packs.empty()) {
        programmer_art_path = discovered_programmer_art_packs.front();
    }
    use_programmer_art = settings.use_programmer_art && !programmer_art_path.empty();
    if (use_programmer_art) {
        need_initial_vfs = true;
    }
    if (settings.remember_mods_on_startup) {
        std::error_code ec;
        for (const auto& entry : settings.saved_mods) {
            const auto p = mmep::io::path_from_utf8(entry.path);
            if (p.empty() || !std::filesystem::exists(p, ec) || ec) {
                continue;
            }
            const std::string filename = mmep::io::path_to_utf8(p.filename());
            mmep::assets::SourceDescriptor desc{};
            desc.id = make_unique_source_id(asset_profile.mods, "mod", filename);
            desc.display_name = filename;
            desc.layer = mmep::assets::SourceLayer::Mod;
            desc.path = p;
            desc.enabled = entry.enabled;
            desc.order_in_layer = static_cast<int>(asset_profile.mods.size());
            asset_profile.mods.push_back(std::move(desc));
            need_initial_vfs = true;
        }
        for (const auto& entry : settings.saved_resource_packs) {
            const auto p = mmep::io::path_from_utf8(entry.path);
            if (p.empty() || !std::filesystem::exists(p, ec) || ec) {
                continue;
            }
            const std::string filename = mmep::io::path_to_utf8(p.filename());
            mmep::assets::SourceDescriptor desc{};
            desc.id = make_unique_source_id(asset_profile.resource_packs, "rp", filename);
            desc.display_name = filename;
            desc.layer = mmep::assets::SourceLayer::ResourcePack;
            desc.path = p;
            desc.enabled = entry.enabled;
            desc.order_in_layer = static_cast<int>(asset_profile.resource_packs.size());
            asset_profile.resource_packs.push_back(std::move(desc));
            need_initial_vfs = true;
        }
    }
    if (need_initial_vfs) {
        rebuild_vfs();
    }

    focus_camera_on_selection();
    focus_map_2d_on_selection();
    refresh_global_autosaves();
    log_status(StatusSeverity::Info, "MMEP готов к работе. Выберите мир на стартовом экране.");
}

bool AppState::has_vanilla_client_loaded() const noexcept {
    if (!effective_vanilla_jar().empty()) {
        return true;
    }
    if (vfs != nullptr && vfs->exists("assets/minecraft/blockstates/stone.json")) {
        return true;
    }
    return false;
}

void AppState::apply_settings_to_runtime() {
    theme = settings.theme;
    accent = settings.accent;
    ui_rounding = std::clamp(settings.ui_rounding, 0.0f, 8.0f);
    viewport_show_hud = settings.show_viewport_hud;
    if (!settings.enable_ram_mesh_cache) {
        clear_ram_mesh_cache();
    }
    request_swapchain_sync = true;
    const float min_spd = std::clamp(settings.camera_speed_min, 0.5f, 50.0f);
    const float max_spd = std::clamp(settings.camera_speed_max, std::max(min_spd + 1.0f, 50.0f), 50000.0f);
    camera_speed = std::clamp(settings.default_camera_speed, min_spd, max_spd);
    stream_radius_chunks = std::clamp(settings.default_stream_radius, 4, 128);

    // Адаптивный или ручной бюджет VRAM (привязан к реально обнаруженной видеокарте)
    if (settings.auto_gpu_vram) {
        const int rec_vram = compute_recommended_vram_budget_mb();
        settings.max_gpu_vram_mb = rec_vram;
        stream_max_gpu_mb = static_cast<std::size_t>(rec_vram);
    } else {
        stream_max_gpu_mb = static_cast<std::size_t>(std::clamp(settings.max_gpu_vram_mb, 128, 131072));
    }
    stream_cull_caves_auto = settings.auto_cull_caves;
    mesh_options.colorize_missing_blocks = settings.colorize_without_client_jar;
    mesh_options.show_barrier_blocks = settings.show_barrier_blocks;
    viewport_enable_fog = settings.enable_fog;

    // Адаптивный или полностью свободный ручной лимит ОЗУ в МиБ (как в Prism Launcher)
    const std::uint64_t total_ram = get_system_total_ram_bytes();
    if (settings.auto_ram_budget || settings.ram_budget_mb <= 0) {
        const int rec_ram_mb = compute_recommended_ram_budget_mb();
        settings.ram_budget_mb = rec_ram_mb;
        safe_rss_budget_bytes = static_cast<std::uint64_t>(rec_ram_mb) * 1024ULL * 1024ULL;
        if (total_ram > 0) {
            settings.ram_budget_percent = static_cast<int>(
                std::clamp<std::uint64_t>((safe_rss_budget_bytes * 100ULL) / total_ram, 10ULL, 100ULL));
        }
    } else {
        safe_rss_budget_bytes =
            static_cast<std::uint64_t>(std::clamp(settings.ram_budget_mb, 512, 524288)) * 1024ULL * 1024ULL;
        if (total_ram > 0) {
            settings.ram_budget_percent = static_cast<int>(
                std::clamp<std::uint64_t>((safe_rss_budget_bytes * 100ULL) / total_ram, 10ULL, 100ULL));
        }
    }

    const std::size_t cache_bytes =
        static_cast<std::size_t>(std::clamp(settings.world_cache_mb, 128, 262144)) * 1024ULL * 1024ULL;
    const std::size_t undo_bytes = (settings.undo_budget_mb > 0)
        ? (static_cast<std::size_t>(std::clamp(settings.undo_budget_mb, 64, 131072)) * 1024ULL * 1024ULL)
        : ((safe_rss_budget_bytes > 0)
               ? std::clamp<std::size_t>(safe_rss_budget_bytes / 5ULL, 128ULL * 1024ULL * 1024ULL, 2048ULL * 1024ULL * 1024ULL)
               : (512ULL * 1024ULL * 1024ULL));
    const auto copy_mode = settings.world_copy_zero_write
        ? mmep::world::WorldCopyMode::ReflinkOrCopy
        : mmep::world::WorldCopyMode::FullCopy;

    if (session != nullptr && !is_job_running()) {
        session->set_max_cache_bytes(cache_bytes);
        session->set_max_undo_bytes(undo_bytes);
        session->set_world_copy_mode(copy_mode);
        session->set_incremental_autosave(settings.incremental_autosave);
        session->set_reuse_existing_region_backup(settings.reuse_existing_region_backup);
        // Never downgrade per-world Safe-Copy protection from global settings.
        if (!session->is_read_only() && active_open_mode_override == 0) {
            if (settings.safe_world_copy_mode || !session->is_safe_copy_mode()) {
                session->set_safe_copy_mode(settings.safe_world_copy_mode);
            }
        }
    }
    for (int i = 0; i < static_cast<int>(open_docs.size()); ++i) {
        if (i == active_doc_idx || !open_docs[static_cast<std::size_t>(i)]) continue;
        auto& d = *open_docs[static_cast<std::size_t>(i)];
        if (d.session != nullptr) {
            d.session->set_max_cache_bytes(cache_bytes);
            d.session->set_max_undo_bytes(undo_bytes);
            d.session->set_world_copy_mode(copy_mode);
            d.session->set_incremental_autosave(settings.incremental_autosave);
            d.session->set_reuse_existing_region_backup(settings.reuse_existing_region_backup);
            if (!d.session->is_read_only() && d.open_mode_override == 0) {
                if (settings.safe_world_copy_mode || !d.session->is_safe_copy_mode()) {
                    d.session->set_safe_copy_mode(settings.safe_world_copy_mode);
                }
            }
        }
    }

    autosave_enabled = settings.autosave_enabled;
    autosave_interval_sec = std::clamp(settings.autosave_interval_min, 1, 60) * 60;
    autosave_max_versions = std::clamp(settings.autosave_max_versions, 1, 20);
    autosave_write_directly_to_world = settings.autosave_write_directly;

    spdlog::set_level(settings.verbose_debug_logs ? spdlog::level::debug : spdlog::level::info);
}

void AppState::save_settings() {
    if (safe_mode_active) {
        // Never overwrite user's persistent settings.json with degraded --safe-mode runtime overrides!
        return;
    }
    settings.theme = theme;
    settings.accent = accent;
    settings.ui_rounding = ui_rounding;
    settings.show_viewport_hud = viewport_show_hud;
    settings.default_stream_radius = stream_radius_chunks;
    settings.max_gpu_vram_mb = static_cast<int>(stream_max_gpu_mb);
    settings.auto_cull_caves = stream_cull_caves_auto;
    settings.colorize_without_client_jar = mesh_options.colorize_missing_blocks;
    settings.show_barrier_blocks = mesh_options.show_barrier_blocks;
    settings.enable_fog = viewport_enable_fog;
    settings.autosave_enabled = autosave_enabled;
    settings.autosave_interval_min = std::max(1, autosave_interval_sec / 60);
    settings.autosave_max_versions = autosave_max_versions;
    settings.autosave_write_directly = autosave_write_directly_to_world;
    settings.use_programmer_art = use_programmer_art;
    settings.programmer_art_path = mmep::io::path_to_utf8(programmer_art_path);
    settings.saved_mods.clear();
    settings.saved_resource_packs.clear();
    if (settings.remember_mods_on_startup) {
        settings.saved_mods.reserve(asset_profile.mods.size());
        for (const auto& m : asset_profile.mods) {
            settings.saved_mods.push_back(SavedSourceEntry{mmep::io::path_to_utf8(m.path), m.enabled});
        }
        settings.saved_resource_packs.reserve(asset_profile.resource_packs.size());
        for (const auto& rp : asset_profile.resource_packs) {
            settings.saved_resource_packs.push_back(SavedSourceEntry{mmep::io::path_to_utf8(rp.path), rp.enabled});
        }
    }
    (void)save_user_settings(settings);
}

void AppState::export_settings_file(const std::filesystem::path& path) {
    if (path.empty()) {
        return;
    }
    save_settings();
    if (save_user_settings_to_path(settings, path)) {
        log_status(StatusSeverity::Success, "Настройки экспортированы: " + mmep::io::path_to_utf8(path.filename()));
    } else {
        log_status(StatusSeverity::Error, "Не удалось экспортировать настройки в " + mmep::io::path_to_utf8(path));
    }
}

void AppState::import_settings_file(const std::filesystem::path& path) {
    if (path.empty()) {
        return;
    }
    bool ok = false;
    UserSettings imported = load_user_settings_from_path(path, &ok);
    if (!ok) {
        log_status(StatusSeverity::Error, "Не удалось прочитать JSON-настройки из " + mmep::io::path_to_utf8(path.filename()));
        return;
    }
    if (imported.recent_worlds.empty()) {
        imported.recent_worlds = settings.recent_worlds;
    }
    settings = std::move(imported);
    apply_settings_to_runtime();
    apply_desktop_theme(theme, accent, ui_rounding);
    save_settings();
    log_status(StatusSeverity::Success, "Настройки импортированы: " + mmep::io::path_to_utf8(path.filename()));
}

void AppState::persist_asset_stack_if_enabled() {
    if (!settings.remember_mods_on_startup) {
        return;
    }
    save_settings();
}

void AppState::refresh_views_after_vfs_change() {
    if (session == nullptr || world_existing_chunks.empty()) {
        return;
    }
    const bool want_3d_rebuild = (viewport_mode != ViewportMode::Map2D && has_loaded_3d_scene);
    if (want_3d_rebuild) {
        if (active_scene_whole_world) {
            start_viewport_mesh_whole_world_surface();
        } else if (active_scene_clip_xz) {
            start_viewport_mesh_job_for_bounds(active_scene_clip_lo, active_scene_clip_hi);
        } else {
            start_viewport_mesh_around_camera(false);
        }
    }
    // Если 3D-пересборка уже заняла worker_thread_ и при этом в сессии есть несохранённые правки (dirty > 0),
    // не сталкиваемся с 3D на worker_thread_, а ставим отложенное обновление 2D-карты!
    if (want_3d_rebuild && session->dirty_chunk_count() > 0) {
        map_2d_dirty_needs_refresh = true;
    } else {
        map_2d_dirty_needs_refresh = false;
        start_map_2d_job();
    }
}

AppState::~AppState() {
    mmep::net::set_global_http_cancel(true);
    modrinth.icon_cancel_requested.store(true, std::memory_order_relaxed);
    cancel_and_join_map_worker();
    cancel_and_join_worker();
    cancel_and_join_player_lookup_worker();
    if (modrinth_worker_thread_.joinable()) {
        modrinth_worker_thread_.join();
    }
    if (modrinth_icon_worker_thread_.joinable()) {
        modrinth_icon_worker_thread_.join();
    }
    if (mojang_worker_thread_.joinable()) {
        mojang_worker_thread_.join();
    }
    session.reset();
    for (auto& d : open_docs) {
        if (d) {
            d->session.reset();
            if (!d->temp_workspace_dir.empty()) {
                std::error_code ec;
                std::filesystem::remove_all(d->temp_workspace_dir, ec);
            }
        }
    }
}

void AppState::log_status(StatusSeverity severity, std::string message) {
    const auto now = std::chrono::steady_clock::now();
    // Подавляем спам одинаковых предупреждений/инфо-сообщений чаще чем раз в 2 секунды
    if ((severity == StatusSeverity::Warning || severity == StatusSeverity::Info) &&
        !last_status_dedup_msg_.empty() &&
        severity == last_status_dedup_sev_ &&
        message == last_status_dedup_msg_ &&
        (now - last_status_dedup_time_) < std::chrono::seconds(2)) {
        ++last_status_dedup_count_;
        return;
    }
    if (last_status_dedup_count_ > 0) {
        spdlog::info("(повторено ещё {} раз)", last_status_dedup_count_);
        last_status_dedup_count_ = 0;
    }
    last_status_dedup_msg_ = message;
    last_status_dedup_sev_ = severity;
    last_status_dedup_time_ = now;

    switch (severity) {
        case StatusSeverity::Info:
            spdlog::info("{}", message);
            break;
        case StatusSeverity::Success:
            spdlog::info("[OK] {}", message);
            break;
        case StatusSeverity::Warning:
            spdlog::warn("{}", message);
            break;
        case StatusSeverity::Error:
            spdlog::error("{}", message);
            break;
    }

    status_log.push_back(StatusEntry{severity, std::move(message)});
    while (status_log.size() > kMaxLogEntries) {
        status_log.pop_front();
    }
}

void AppState::generate_bug_report_zip() {
    BugReportInput inp{};
    inp.active_log_path = active_log_path;
    inp.log_dir = active_log_path.empty() ? std::filesystem::path{} : active_log_path.parent_path();
    inp.gpu_driver = active_gpu_driver;
    inp.gpu_driver_info = active_gpu_driver_info;
    const auto& gpu_hw = query_gpu_hardware_info();
    inp.gpu_device_name = gpu_hw.device_name;
    inp.gpu_vram_bytes = gpu_hw.dedicated_vram_bytes;
    inp.video_driver = active_video_driver;
    inp.display_scale = active_display_scale;
    inp.rss_bytes = get_process_rss_bytes();
    inp.total_ram_bytes = get_system_total_ram_bytes();
    inp.max_gpu_vram_mb = settings.max_gpu_vram_mb;
    inp.worker_threads = static_cast<int>(resolved_worker_thread_count());
    inp.safe_mode = safe_mode_active;
    inp.use_mipmaps = settings.use_atlas_mipmaps;
    if (session != nullptr) {
        inp.world_data_version = session->world_data_version();
        inp.world_dimension_id = session->dimension().id;
    }
    // Check storage media of the active world directory if open (falls back to log_dir inside create_bug_report_zip)
    if (!current_world_dir.empty() && inp.log_dir.empty()) {
        inp.log_dir = current_world_dir;
    }
    const auto eff_jar = effective_vanilla_jar();
    if (!eff_jar.empty()) {
        const auto parent = eff_jar.parent_path().filename();
        const auto fname = eff_jar.filename();
        if (fname == "client.jar" && !parent.empty()) {
            inp.client_jar_label = mmep::io::path_to_utf8(parent) + " (client.jar)";
        } else {
            inp.client_jar_label = mmep::io::path_to_utf8(fname);
        }
    }
    auto append_src_list = [](const std::vector<mmep::assets::SourceDescriptor>& src,
                              std::vector<std::pair<std::string, std::uint64_t>>& dst,
                              std::set<std::string>& seen_paths) {
        std::error_code ec;
        for (const auto& d : src) {
            if (!d.enabled) continue;
            const std::string fname = mmep::io::path_to_utf8(d.path.filename());
            if (fname.ends_with(".disabled")) continue;
            const auto canon = std::filesystem::weakly_canonical(d.path, ec);
            const std::string key = mmep::io::path_to_utf8(ec ? d.path : canon);
            ec.clear();
            if (!seen_paths.insert(key).second) continue;
            std::uint64_t sz = 0;
            if (std::filesystem::is_regular_file(d.path, ec) && !ec) {
                sz = std::filesystem::file_size(d.path, ec);
            }
            ec.clear();
            dst.emplace_back(fname, sz);
        }
    };
    std::set<std::string> seen_mods;
    std::set<std::string> seen_rps;
    if (!session_isolate_global_assets || session == nullptr) {
        append_src_list(asset_profile.mods, inp.enabled_mods, seen_mods);
        append_src_list(asset_profile.resource_packs, inp.enabled_resource_packs, seen_rps);
    }
    append_src_list(local_mods, inp.enabled_mods, seen_mods);
    append_src_list(local_resource_packs, inp.enabled_resource_packs, seen_rps);
    // Pass private world folders/names and player names so bug-report logs never leak them
    inp.include_raw_minidump = false;
    auto add_private = [&](const std::string& tok) {
        if (!tok.empty()) {
            inp.extra_private_strings.push_back(tok);
        }
    };
    if (!current_world_dir.empty()) {
        add_private(mmep::io::path_to_utf8(current_world_dir));
        add_private(mmep::io::path_to_utf8(current_world_dir.filename()));
    }
    for (const auto& doc_ptr : open_docs) {
        if (!doc_ptr) continue;
        if (!doc_ptr->world_dir.empty()) {
            add_private(mmep::io::path_to_utf8(doc_ptr->world_dir));
            add_private(mmep::io::path_to_utf8(doc_ptr->world_dir.filename()));
        }
        add_private(doc_ptr->display_name);
    }
    for (const auto& rw : settings.recent_worlds) {
        add_private(rw.path);
        add_private(rw.name);
    }
    for (const auto& pl : world_players) {
        if (pl.name_resolved && pl.name.size() >= 3) {
            add_private(pl.name);
        }
    }
    {
        std::lock_guard lock(job.mutex);
        if (job.has_mesh_stats) {
            for (const auto& [bid, cnt] : job.last_mesh_stats.missing_block_counts) {
                inp.missing_blocks.emplace_back(bid, cnt);
            }
        }
    }
    std::sort(inp.missing_blocks.begin(), inp.missing_blocks.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });

    if (auto lg = spdlog::default_logger(); lg != nullptr) {
        lg->flush();
    }
    auto res = create_bug_report_zip(inp);
    if (!res) {
        log_status(StatusSeverity::Error, "Не удалось собрать баг-репорт ZIP: " + res.error().message);
        return;
    }
    log_status(StatusSeverity::Success,
               "Единый баг-репорт ZIP (без сжатия, со всеми логами) сохранён: " + mmep::io::path_to_utf8(res.value()));
    show_toast("Баг-репорт ZIP (без сжатия, со всеми логами): " + mmep::io::path_to_utf8(res.value().filename()),
               res.value().parent_path());
    (void)open_path_in_os(res.value().parent_path(), this);
}

const StatusEntry* AppState::latest_status() const noexcept {
    if (status_log.empty()) {
        return nullptr;
    }
    return &status_log.back();
}

void AppState::clear_active_world_fields() {
    active_world_gen_.fetch_add(1, std::memory_order_relaxed);
    player_lookup.cancel_requested.store(true, std::memory_order_relaxed);
    session.reset();
    current_world_dir.clear();
    dimensions.clear();
    selected_dimension_idx = 0;
    world_spawn.reset();
    world_region_files.clear();
    indexed_regions.clear();
    world_is_partial_region_index = false;
    world_existing_chunks.clear();
    world_border = mmep::world::WorldBorderInfo{};
    world_border_modified = false;
    world_players.clear();
    map_2d_meta = ActiveMap2DMetadata{};
    {
        std::lock_guard lock(job.mutex);
        job.has_mesh_stats = false;
        job.last_mesh_stats = mmep::mesher::MeshStats{};
        job.last_texture_count = 0;
        job.last_export_summary.clear();
        job.stream_batches.clear();
        job.progress_done = 0;
        job.progress_total = 0;
    }
    has_loaded_3d_scene = false;
    has_loaded_3d_bounds = false;
    active_scene_surface_only = false;
    active_scene_clip_xz = false;
    active_scene_whole_world = false;
    active_scene_batched_4x4 = false;
    streaming_scene_initialized = false;
    has_stream_center = false;
    has_lod_upgrade_check = false;
    std::set<mmep::world::ChunkPos>{}.swap(loaded_3d_chunks);
    std::set<mmep::world::ChunkPos>{}.swap(loaded_3d_detailed_chunks);
    std::set<mmep::world::ChunkPos>{}.swap(loaded_3d_lod_chunks);
    std::map<mmep::world::ChunkPos, std::vector<mmep::world::ChunkPos>>{}.swap(detailed_super_members_);
    std::map<mmep::world::ChunkPos, std::vector<mmep::world::ChunkPos>>{}.swap(lod_super_members_);
    std::set<mmep::world::ChunkPos>{}.swap(queued_incremental_remesh_);
    map_2d_dirty_needs_refresh = false;
    std::unordered_map<std::string, mmep::render::AtlasUvRect>{}.swap(active_atlas_uvs);
    std::vector<mmep::render::PackedChunkMesh>{}.swap(pending_chunk_updates);
    streaming_atlas_.reset();
    clear_ram_mesh_cache();
    release_unused_heap_memory();
    hover_hit_3d.reset();
    hover_block_label.clear();
    hover_biome_label.clear();
    ghost_preview = mmep::render::GhostPreviewParams{};
    camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
    camera_on_ground = false;
    camera_smooth_step_y = 0.0;
    walk_physics_frozen_loading = false;
    walk_physics_over_void = false;
    ui_goto_xz[0] = 0;
    ui_goto_xz[1] = 0;
    ui_bookmark_name_draft.clear();
    hover_reload_last_time = 0.0;
    hover_reload_last_mouse_x = -1e6f;
    hover_reload_last_mouse_y = -1e6f;
    hovered_selection_face = -1;
    dragging_selection_face = -1;
    viewport_brush_dragging = false;
    last_brush_stamp_pos.reset();
    editor_tool = EditorTool::SelectBox;
    brush_radius = 4;
    brush_eraser_mode = false;
    camera_speed = settings.default_camera_speed;
    camera_walk_physics = false;
    surface_render_mode = SurfaceRenderMode::Auto;
    stream_radius_chunks = std::clamp(settings.default_stream_radius, 4, 128);
    stream_auto_follow_camera = false;
    mesh_options.custom_y_cut_enabled = false;
    mesh_options.custom_y_cut_max = 320;
    mesh_options.hide_plants = false;
    mesh_options.hide_stone_and_deepslate = false;
    mesh_options.excluded_block_ids.clear();
    mesh_options.only_block_substring.clear();
    mesh_options.surface_only = false;
    mesh_options.solid_leaves = false;
    mesh_options.highlight_missing_blocks = false;
    mesh_options.missing_block_mode = mmep::mesher::MissingBlockMode::Include;
    mesh_options.emit_missing_cubes = true;
    mesh_options.colorize_missing_blocks = settings.colorize_without_client_jar;
    mesh_options.show_barrier_blocks = settings.show_barrier_blocks;
    mesh_options.adapters = mod_adapters.get();
    mesh_options.mod_codecs = mod_codecs_registry.get();
    export_animatable_counts_valid = false;
    world_summary = mmep::world::WorldSummary{};
    mmep_metadata = mmep::world::MmepProjectMetadata{};
    edit_layers.clear();
    local_mods.clear();
    local_resource_packs.clear();
    session_isolate_global_assets = false;
    session_client_jar.clear();
    session_use_programmer_art.reset();
    active_open_mode_override = 0;
    selected_local_mod_idx = -1;
    hd_screenshot.show_frame_overlay = false;
    pending_autosave_recovery.reset();
    last_autosave_label.clear();
    last_autosaved_revision = 0;
    session_state_revision = 0;
    last_autosaved_session_revision = 0;
    last_autosave_view_hash_ = 0;
    autosave_view_dirty_ = false;
    autosave_had_dirty_chunks = false;
    last_autosave_time = std::chrono::steady_clock::now();
    session_modified = false;
    player_search_query.clear();
    player_account_filter = 0;
    current_gpu_geometry_bytes.store(0, std::memory_order_relaxed);
    map_2d_radius_mode = false;
    map_2d_radius_chunks = 32;
    huge_world_banner_dismissed = false;
    request_clear_gpu_scene = true;
    request_clear_map_2d = true;
}

std::string AppState::compute_active_session_vfs_sig() const {
    std::ostringstream oss;
    oss << (session_isolate_global_assets ? '1' : '0') << '|'
        << mmep::io::path_to_utf8(session_client_jar) << '|'
        << (session_use_programmer_art.has_value() ? (*session_use_programmer_art ? '1' : '0') : 'X') << '|';
    for (const auto& m : local_mods) {
        if (m.enabled) {
            oss << 'M' << mmep::io::path_to_utf8(m.path) << '\n';
        }
    }
    for (const auto& rp : local_resource_packs) {
        if (rp.enabled) {
            oss << 'R' << mmep::io::path_to_utf8(rp.path) << '\n';
        }
    }
    return oss.str();
}

int AppState::find_doc_index_by_id(std::uint64_t doc_id) const noexcept {
    if (doc_id == 0) {
        return -1;
    }
    for (int i = 0; i < static_cast<int>(open_docs.size()); ++i) {
        if (open_docs[static_cast<std::size_t>(i)] && open_docs[static_cast<std::size_t>(i)]->id == doc_id) {
            return i;
        }
    }
    return -1;
}

void AppState::stash_active_doc() {
    if (active_doc_idx < 0 || active_doc_idx >= static_cast<int>(open_docs.size())) {
        return;
    }
    auto& doc = *open_docs[static_cast<std::size_t>(active_doc_idx)];
    doc.world_dir = current_world_dir;
    doc.read_only = (session != nullptr) ? session->is_read_only() : open_read_only;
    doc.open_mode_override = active_open_mode_override;
    if (session != nullptr) {
        // Не держим до 128 МиБ чистых чанков в неактивной вкладке
        session->clear_clean_cache();
    }
    doc.session = std::move(session);
    doc.dimensions = std::move(dimensions);
    doc.selected_dimension_idx = selected_dimension_idx;
    doc.world_spawn = world_spawn;
    doc.world_region_files = std::move(world_region_files);
    doc.indexed_regions = std::move(indexed_regions);
    doc.world_is_partial_region_index = world_is_partial_region_index;
    doc.world_existing_chunks = std::move(world_existing_chunks);
    doc.world_bounds_min_y = world_bounds_min_y;
    doc.world_bounds_max_y = world_bounds_max_y;
    doc.world_summary = std::move(world_summary);
    doc.world_border = world_border;
    doc.world_border_modified = world_border_modified;
    doc.world_players = std::move(world_players);
    doc.mmep_metadata = std::move(mmep_metadata);
    doc.edit_layers = std::move(edit_layers);
    doc.local_mods = std::move(local_mods);
    doc.local_resource_packs = std::move(local_resource_packs);
    doc.session_isolate_global_assets = session_isolate_global_assets;
    doc.session_client_jar = session_client_jar;
    doc.session_use_programmer_art = session_use_programmer_art;
    doc.viewport_mode = viewport_mode;
    doc.camera = camera;
    doc.map_2d_view = map_2d_view;
    doc.cursor_block = cursor_block;
    doc.selection_min = selection_min;
    doc.selection_max = selection_max;
    doc.last_autosaved_revision = last_autosaved_revision;
    doc.session_state_revision = session_state_revision;
    doc.last_autosaved_session_revision = last_autosaved_session_revision;
    doc.last_autosave_view_hash_ = last_autosave_view_hash_;
    doc.autosave_view_dirty_ = autosave_view_dirty_;
    doc.last_autosave_time = last_autosave_time;
    doc.autosave_had_dirty_chunks = autosave_had_dirty_chunks;
    doc.last_autosave_label = last_autosave_label;
    doc.pending_autosave_recovery = pending_autosave_recovery;
    doc.session_modified = session_modified;
    doc.has_loaded_3d_scene = has_loaded_3d_scene;
    doc.active_scene_whole_world = active_scene_whole_world;
    doc.map_2d_radius_mode = map_2d_radius_mode;
    doc.map_2d_radius_chunks = map_2d_radius_chunks;
    doc.huge_world_banner_dismissed = huge_world_banner_dismissed;
    doc.ui_goto_xz[0] = ui_goto_xz[0];
    doc.ui_goto_xz[1] = ui_goto_xz[1];
    doc.ui_bookmark_name_draft = ui_bookmark_name_draft;
    doc.has_saved_tab_options = true;
    doc.mesh_options = mesh_options;
    doc.surface_render_mode = surface_render_mode;
    doc.stream_radius_chunks = stream_radius_chunks;
    doc.stream_auto_follow_camera = stream_auto_follow_camera;
    doc.camera_speed = camera_speed;
    doc.camera_walk_physics = camera_walk_physics;
    doc.editor_tool = editor_tool;
    doc.brush_radius = brush_radius;
    doc.brush_eraser_mode = brush_eraser_mode;
}

void AppState::restore_doc_to_active(int doc_index) {
    clear_active_world_fields();
    if (doc_index < 0 || doc_index >= static_cast<int>(open_docs.size())) {
        active_doc_idx = -1;
        if (compute_active_session_vfs_sig() != mounted_vfs_session_sig_) {
            rebuild_vfs();
        }
        return;
    }
    active_doc_idx = doc_index;
    auto& doc = *open_docs[static_cast<std::size_t>(doc_index)];
    session = std::move(doc.session);
    active_open_mode_override = doc.open_mode_override;
    current_world_dir = doc.world_dir;
    dimensions = std::move(doc.dimensions);
    selected_dimension_idx = doc.selected_dimension_idx;
    world_spawn = doc.world_spawn;
    world_region_files = std::move(doc.world_region_files);
    indexed_regions = std::move(doc.indexed_regions);
    world_is_partial_region_index = doc.world_is_partial_region_index;
    world_existing_chunks = std::move(doc.world_existing_chunks);
    world_bounds_min_y = doc.world_bounds_min_y;
    world_bounds_max_y = doc.world_bounds_max_y;
    world_summary = std::move(doc.world_summary);
    world_border = doc.world_border;
    world_border_modified = doc.world_border_modified;
    world_players = std::move(doc.world_players);
    mmep_metadata = std::move(doc.mmep_metadata);
    edit_layers = std::move(doc.edit_layers);
    local_mods = std::move(doc.local_mods);
    local_resource_packs = std::move(doc.local_resource_packs);
    session_isolate_global_assets = doc.session_isolate_global_assets;
    session_client_jar = doc.session_client_jar;
    session_use_programmer_art = doc.session_use_programmer_art;
    const ViewportMode saved_vp_mode = doc.viewport_mode;
    viewport_mode = ViewportMode::Map2D;
    camera = doc.camera;
    map_2d_view = doc.map_2d_view;
    cursor_block = doc.cursor_block;
    selection_min = doc.selection_min;
    selection_max = doc.selection_max;
    last_autosaved_revision = doc.last_autosaved_revision;
    session_state_revision = doc.session_state_revision;
    last_autosaved_session_revision = doc.last_autosaved_session_revision;
    last_autosave_view_hash_ = doc.last_autosave_view_hash_;
    autosave_view_dirty_ = doc.autosave_view_dirty_;
    last_autosave_time = doc.last_autosave_time;
    autosave_had_dirty_chunks = doc.autosave_had_dirty_chunks;
    last_autosave_label = doc.last_autosave_label;
    pending_autosave_recovery = doc.pending_autosave_recovery;
    session_modified = doc.session_modified;
    map_2d_radius_mode = doc.map_2d_radius_mode;
    map_2d_radius_chunks = doc.map_2d_radius_chunks;
    huge_world_banner_dismissed = doc.huge_world_banner_dismissed;
    active_scene_whole_world = doc.active_scene_whole_world;
    const bool saved_had_3d_scene = doc.has_loaded_3d_scene;
    ui_goto_xz[0] = doc.ui_goto_xz[0];
    ui_goto_xz[1] = doc.ui_goto_xz[1];
    ui_bookmark_name_draft = doc.ui_bookmark_name_draft;
    if (doc.has_saved_tab_options) {
        mesh_options = doc.mesh_options;
        // Always rebind to live mod_adapters (prevents dangling pointer UAF if global VFS rebuilt on another tab!)
        mesh_options.adapters = mod_adapters.get();
    mesh_options.mod_codecs = mod_codecs_registry.get();
        surface_render_mode = doc.surface_render_mode;
        stream_radius_chunks = doc.stream_radius_chunks;
        stream_auto_follow_camera = doc.stream_auto_follow_camera;
        camera_speed = doc.camera_speed;
        camera_walk_physics = doc.camera_walk_physics;
        editor_tool = doc.editor_tool;
        brush_radius = doc.brush_radius;
        brush_eraser_mode = doc.brush_eraser_mode;
    }

    const bool session_vfs_changed = (compute_active_session_vfs_sig() != mounted_vfs_session_sig_);
    if (session != nullptr) {
        const int fmt = infer_pack_format(session->world_data_version());
        asset_profile.target_pack_format = fmt;
        if (session_vfs_changed) {
            rebuild_vfs();
        } else if (vfs != nullptr) {
            const bool fmt_changed = (vfs->target_pack_format() != fmt);
            vfs->set_target_pack_format(fmt);
            vfs_indexed_files = vfs->indexed_file_count();
            if (fmt_changed) {
                reset_editor_asset_caches();
            }
        }
        if (saved_vp_mode != ViewportMode::Map2D) {
            // Preserve the tab's 3D viewport mode & reload its 3D scene if it had one loaded!
            set_viewport_mode(saved_vp_mode);
            if (saved_had_3d_scene && !world_existing_chunks.empty() && !is_job_running()) {
                if (active_scene_whole_world) {
                    start_viewport_mesh_whole_world_surface();
                } else {
                    start_viewport_mesh_around_camera(false);
                }
            }
        } else if (settings.auto_load_view_on_open && !world_existing_chunks.empty()) {
            start_map_2d_job();
        }
    } else if (session_vfs_changed) {
        rebuild_vfs();
    }
}

void AppState::activate_doc_tab(int doc_index) {
    if (doc_index < -1 || doc_index >= static_cast<int>(open_docs.size())) {
        return;
    }
    if (doc_index == active_doc_idx) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фонового экспорта перед переключением вкладки.");
        return;
    }
    cancel_and_join_map_worker();
    // Switching tabs invalidates any pending async close-after-save targeting the previous tab.
    close_tab_after_copy_save = false;
    close_tab_after_mmep_save = false;
    pending_close_doc_idx = -1;
    pending_close_doc_id = 0;
    stash_active_doc();
    restore_doc_to_active(doc_index);
}

std::size_t AppState::doc_dirty_chunk_count(int doc_index) const noexcept {
    if (doc_index < 0 || doc_index >= static_cast<int>(open_docs.size())) {
        return 0;
    }
    const mmep::world::WorldSession* s =
        (doc_index == active_doc_idx)
            ? session.get()
            : open_docs[static_cast<std::size_t>(doc_index)]->session.get();
    if (s == nullptr || s->is_read_only()) {
        return 0;
    }
    return s->dirty_chunk_count();
}

bool AppState::doc_is_safe_copy_mode(int doc_index) const noexcept {
    if (doc_index < 0 || doc_index >= static_cast<int>(open_docs.size())) {
        return false;
    }
    const mmep::world::WorldSession* s =
        (doc_index == active_doc_idx)
            ? session.get()
            : open_docs[static_cast<std::size_t>(doc_index)]->session.get();
    return s != nullptr && s->is_safe_copy_mode();
}

bool AppState::any_dirty_doc_is_safe_copy_mode() const noexcept {
    for (int i = 0; i < static_cast<int>(open_docs.size()); ++i) {
        if (doc_dirty_chunk_count(i) > 0 && doc_is_safe_copy_mode(i)) {
            return true;
        }
    }
    return false;
}

bool AppState::doc_has_unsaved_session(int doc_index) const noexcept {
    if (doc_index < 0 || doc_index >= static_cast<int>(open_docs.size())) {
        return false;
    }
    if (doc_index == active_doc_idx) {
        return session_modified || world_border_modified;
    }
    const auto& d = *open_docs[static_cast<std::size_t>(doc_index)];
    return d.session_modified || d.world_border_modified;
}

std::size_t AppState::total_dirty_chunk_count() const noexcept {
    std::size_t total = 0;
    for (int i = 0; i < static_cast<int>(open_docs.size()); ++i) {
        total += doc_dirty_chunk_count(i);
    }
    return total;
}

bool AppState::has_any_unsaved_docs() const noexcept {
    if (total_dirty_chunk_count() > 0) {
        return true;
    }
    for (int i = 0; i < static_cast<int>(open_docs.size()); ++i) {
        if (doc_has_unsaved_session(i)) {
            return true;
        }
    }
    return false;
}

void AppState::set_studio_workspace(StudioWorkspace ws, int preferred_resources_tab) noexcept {
    const StudioWorkspace prev = active_workspace;
    active_workspace = ws;
    if (ws == StudioWorkspace::Overview) {
        // Обзор: инспекция мира, навигация, игроки и 3D-фильтры видимости (без инструментов кисти/заливки)
        show_left_panel = true;
        show_right_panel = true;
        left_panel_tab_request = 0;
        right_panel_tab_request = 1; // Вкладка Фильтр
    } else if (ws == StudioWorkspace::Editing) {
        // Редактирование: полный набор инструментов (T-панель, кисти, заливка, штамп, слои)
        show_left_panel = true;
        show_right_panel = true;
        right_panel_tab_request = 0; // Вкладка Редактор
    } else if (ws == StudioWorkspace::Resources) {
        if (preferred_resources_tab >= 0) {
            mods_manager_tab = preferred_resources_tab;
        } else if (prev != StudioWorkspace::Resources && session != nullptr) {
            // При переходе в «Ресурсы» из верхней панели открываем ресурсы ЭТОЙ карты
            mods_manager_tab = 1;
        }
    }
}

void AppState::request_close_doc_tab(int doc_index) {
    if (doc_index < 0 || doc_index >= static_cast<int>(open_docs.size())) {
        return;
    }
    if (doc_dirty_chunk_count(doc_index) > 0 || doc_has_unsaved_session(doc_index)) {
        pending_close_doc_idx = doc_index;
        pending_close_doc_id = open_docs[static_cast<std::size_t>(doc_index)]->id;
        show_unsaved_close_tab_modal = true;
        return;
    }
    close_doc_tab(doc_index);
}

void AppState::save_doc_tab_and_close(int doc_index, bool allow_overwrite_in_safe_mode) {
    if (doc_index < 0 || doc_index >= static_cast<int>(open_docs.size())) {
        return;
    }
    if (doc_index == active_doc_idx) {
        if (is_streaming_3d_running()) {
            cancel_and_join_worker();
        } else if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед сохранением.");
            return;
        }
        save_world_changes(allow_overwrite_in_safe_mode);
        if ((session != nullptr && session->dirty_chunk_count() > 0) || world_border_modified) {
            return;
        }
        close_doc_tab(doc_index);
        return;
    }

    auto& doc = *open_docs[static_cast<std::size_t>(doc_index)];
    if (doc.session != nullptr && !doc.session->is_read_only() && doc.session->dirty_chunk_count() > 0) {
        auto res = doc.session->save_dirty_chunks(allow_overwrite_in_safe_mode);
        if (!res) {
            log_status(
                StatusSeverity::Error,
                "Ошибка сохранения мира \"" + doc.display_name + "\": " + res.error().message);
            return;
        }
        const auto root = autosave_world_root_for(doc.world_dir, doc.session->dimension().id);
        if (!root.empty()) {
            mmep::world::clear_autosave_snapshot(root);
        }
        doc.pending_autosave_recovery.reset();
        doc.autosave_had_dirty_chunks = false;
        doc.last_autosaved_revision = doc.session->edit_revision();
        log_status(
            StatusSeverity::Success,
            "Мир \"" + doc.display_name + "\" сохранён (" +
                std::to_string(res.value().chunks_written) + " ч.).");
    }
    if (doc.world_border_modified && doc.session != nullptr && !doc.session->is_read_only()) {
        if (doc.session->is_safe_copy_mode() && !allow_overwrite_in_safe_mode) {
            log_status(
                StatusSeverity::Warning,
                "Включён режим безопасной копии: подтвердите перезапись World Border для \"" +
                    doc.display_name + "\".");
            return;
        }
        auto wb_res = mmep::world::write_world_border(doc.world_dir, doc.world_border);
        if (!wb_res) {
            log_status(
                StatusSeverity::Error,
                "Ошибка сохранения World Border для \"" + doc.display_name + "\": " + wb_res.error().message);
            return;
        }
        doc.world_border_modified = false;
    }
    close_doc_tab(doc_index);
}

bool AppState::save_all_unsaved_docs(bool allow_overwrite_in_safe_mode) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед сохранением.");
        return false;
    }
    cancel_and_join_map_worker();
    bool all_ok = true;
    for (int i = 0; i < static_cast<int>(open_docs.size()); ++i) {
        const bool has_border =
            (i == active_doc_idx)
                ? world_border_modified
                : (open_docs[static_cast<std::size_t>(i)] && open_docs[static_cast<std::size_t>(i)]->world_border_modified);
        if (doc_dirty_chunk_count(i) == 0 && !has_border) {
            continue;
        }
        if (i == active_doc_idx) {
            save_world_changes(allow_overwrite_in_safe_mode);
            if ((session != nullptr && session->dirty_chunk_count() > 0) || world_border_modified) {
                all_ok = false;
            }
        } else {
            auto& doc = *open_docs[static_cast<std::size_t>(i)];
            if (doc.session != nullptr && !doc.session->is_read_only()) {
                bool doc_ok = true;
                if (doc.session->dirty_chunk_count() > 0) {
                    auto res = doc.session->save_dirty_chunks(allow_overwrite_in_safe_mode);
                    if (!res) {
                        log_status(
                            StatusSeverity::Error,
                            "Ошибка сохранения \"" + doc.display_name + "\": " + res.error().message);
                        all_ok = false;
                        doc_ok = false;
                    }
                }
                if (doc_ok && doc.world_border_modified &&
                    (!doc.session->is_safe_copy_mode() || allow_overwrite_in_safe_mode)) {
                    if (doc.session->holds_session_lock()) {
                        if (auto lv = doc.session->verify_session_lock(); !lv) {
                            log_status(StatusSeverity::Error, "Ошибка session.lock: " + lv.error().message);
                            all_ok = false;
                            doc_ok = false;
                        }
                    }
                    if (doc_ok) {
                        auto wb = mmep::world::write_world_border(
                            doc.world_dir, doc.world_border, !doc.session->holds_session_lock());
                        if (!wb) {
                            log_status(
                                StatusSeverity::Error,
                                "Ошибка записи World Border \"" + doc.display_name + "\": " + wb.error().message);
                            all_ok = false;
                            doc_ok = false;
                        } else {
                            doc.world_border.present_in_level_dat = true;
                            doc.world_border_modified = false;
                        }
                    }
                }
                if (doc_ok) {
                    const auto root = autosave_world_root_for(doc.world_dir, doc.session->dimension().id);
                    if (!root.empty()) {
                        mmep::world::clear_autosave_snapshot(root);
                    }
                    doc.pending_autosave_recovery.reset();
                    doc.autosave_had_dirty_chunks = false;
                    doc.last_autosaved_revision = doc.session->edit_revision();
                }
            }
        }
    }
    return all_ok;
}

void AppState::close_doc_tab(int doc_index, bool discard_unsaved) {
    if (doc_index < 0 || doc_index >= static_cast<int>(open_docs.size())) {
        return;
    }
    if (doc_index == active_doc_idx) {
        if (is_streaming_3d_running()) {
            cancel_and_join_worker();
        } else if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения фонового экспорта перед закрытием вкладки.");
            return;
        }
        cancel_and_join_map_worker();
        stash_active_doc();
    }

    auto& doc = *open_docs[static_cast<std::size_t>(doc_index)];
    if (doc.session != nullptr && doc.temp_workspace_dir.empty()) {
        const auto root = autosave_world_root_for(doc.world_dir, doc.session->dimension().id);
        if (!root.empty()) {
            if (discard_unsaved) {
                // User explicitly chose "Не сохранять" -> clear any quit snapshot so discarded edits NEVER resurrect!
                mmep::world::clear_autosave_snapshot(root / "quit");
            } else if (autosave_enabled && !doc.pending_autosave_recovery.has_value()) {
                const auto quit_dir = root / "quit";
                std::size_t saved_chunks = 0;
                if (!doc.session->is_read_only() &&
                    doc.session->dirty_chunk_count() > 0) {
                    if (auto r = doc.session->write_autosave_snapshot(quit_dir)) {
                        saved_chunks = r.value();
                    }
                }
                if (saved_chunks > 0 || doc.session_modified || doc.world_border_modified || doc.autosave_view_dirty_) {
                mmep::world::MmepProjectMetadata snap = doc.mmep_metadata;
                const std::int64_t now_unix = static_cast<std::int64_t>(
                    std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count());
                if (snap.created_unix == 0) snap.created_unix = now_unix;
                snap.updated_unix = now_unix;
                snap.format_version = 2;
                snap.world_path = mmep::io::path_to_utf8(doc.world_dir);
                snap.dimension_id = doc.session->dimension().id;
                snap.data_version = doc.session->world_data_version();
                snap.safe_copy_mode = doc.session->is_safe_copy_mode();
                snap.has_session_state = true;
                snap.session_camera.viewport_mode = static_cast<int>(doc.viewport_mode);
                const glm::dvec3 p = doc.camera.position();
                snap.session_camera.pos[0] = p.x;
                snap.session_camera.pos[1] = p.y;
                snap.session_camera.pos[2] = p.z;
                const glm::dvec3 iso = doc.camera.iso_target();
                snap.session_camera.iso_target[0] = iso.x;
                snap.session_camera.iso_target[1] = iso.y;
                snap.session_camera.iso_target[2] = iso.z;
                snap.session_camera.yaw_deg = doc.camera.yaw_deg();
                snap.session_camera.pitch_deg = doc.camera.pitch_deg();
                snap.session_camera.ortho_height = doc.camera.ortho_height();
                snap.session_viewport.selection_min = doc.selection_min;
                snap.session_viewport.selection_max = doc.selection_max;
                snap.session_viewport.has_loaded_3d_scene = doc.has_loaded_3d_scene;
                snap.session_viewport.active_scene_whole_world = doc.active_scene_whole_world;
                (void)mmep::world::save_mmep_project_file(quit_dir / "session.mmepbak", snap);
                }
            }
        }
    }

    const std::string closed_title = doc.display_name;
    const std::filesystem::path temp_to_remove = doc.temp_workspace_dir;
    doc.session.reset();
    open_docs.erase(open_docs.begin() + static_cast<std::ptrdiff_t>(doc_index));

    if (doc_index == active_doc_idx) {
        int next_idx = -1;
        if (!open_docs.empty()) {
            next_idx = std::min(doc_index, static_cast<int>(open_docs.size()) - 1);
        }
        active_doc_idx = -1;
        restore_doc_to_active(next_idx);
    } else if (doc_index < active_doc_idx) {
        --active_doc_idx;
    }

    if (!temp_to_remove.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(temp_to_remove, ec);
    }

    release_unused_heap_memory();
    log_status(StatusSeverity::Info, "Вкладка закрыта: " + closed_title);
}

void AppState::open_structure_as_workspace(const std::filesystem::path& file_path) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед открытием структуры.");
        return;
    }

    const auto t0 = std::chrono::steady_clock::now();
    auto imp = mmep::exporter::import_any_structure_file(file_path);
    if (!imp) {
        log_status(StatusSeverity::Error, "Не удалось открыть структуру: " + imp.error().message);
        return;
    }
    auto& clip = imp.value().clipboard;
    clip.trim_empty_bounds();
    if (clip.empty()) {
        log_status(StatusSeverity::Warning, "Структура не содержит невоздушных блоков.");
        return;
    }

    std::error_code ec;
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path(ec) /
        ("mmep-struct-" + std::to_string(now_ms) + "-" + std::to_string(next_doc_id));
    if (ec) {
        log_status(StatusSeverity::Error, "Не удалось получить временную папку для структуры: " + ec.message());
        return;
    }

    const mmep::world::BlockPos anchor{0, 0, 0};
    auto wr = mmep::world::write_clipboard_as_temp_world(clip, tmp_dir, anchor);
    if (!wr) {
        std::filesystem::remove_all(tmp_dir, ec);
        log_status(StatusSeverity::Error, "Ошибка подготовки рабочего мира структуры: " + wr.error().message);
        return;
    }

    const std::int32_t w = clip.width;
    const std::int32_t h = clip.height;
    const std::int32_t l = clip.length;
    const std::int32_t y0 = (h > 320) ? std::max<std::int32_t>(-64, 319 - h + 1) : 0;
    const std::size_t be_cnt = clip.block_entities.size();
    const std::size_t chunks_written = wr.value();
    // Освобождаем временный VoxelClipboard до рендера 3D, чтобы сразу вернуть ОЗУ
    clip = mmep::world::VoxelClipboard{};

    if (!open_world(tmp_dir, "minecraft:overworld", false, false)) {
        std::filesystem::remove_all(tmp_dir, ec);
        return;
    }

    if (active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size())) {
        auto& doc = *open_docs[static_cast<std::size_t>(active_doc_idx)];
        doc.display_name = "[Структура] " + mmep::io::path_to_utf8(file_path.filename());
        doc.temp_workspace_dir = tmp_dir;
    }

    selection_min = {0, y0, 0};
    selection_max = {w - 1, std::min<std::int32_t>(319, y0 + h - 1), l - 1};
    viewport_mode = ViewportMode::Perspective3D;
    camera.set_mode(mmep::render::CameraMode::Perspective);
    camera.focus_box(selection_min, selection_max);
    start_viewport_mesh_job();

    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    log_status(
        StatusSeverity::Success,
        "Открыта структура " + mmep::io::path_to_utf8(file_path.filename()) +
            " (" + std::to_string(w) + "x" + std::to_string(h) + "x" + std::to_string(l) +
            ", чанков: " + std::to_string(chunks_written) +
            ", BE: " + std::to_string(be_cnt) + ", " + std::to_string(ms) + " мс).");
}

bool AppState::is_active_doc_temp_structure() const noexcept {
    if (active_doc_idx < 0 || active_doc_idx >= static_cast<int>(open_docs.size())) {
        return false;
    }
    return !open_docs[static_cast<std::size_t>(active_doc_idx)]->temp_workspace_dir.empty();
}

bool AppState::open_world(
    const std::filesystem::path& world_dir,
    std::string_view preferred_dimension_id,
    bool reuse_active_tab,
    bool record_recent) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Нельзя открыть другой мир во время фонового экспорта.");
        return false;
    }

    // Если мир уже открыт на одной из вкладок и не запрошена смена измерения — просто переключаемся на неё!
    if (!reuse_active_tab) {
        std::error_code ec;
        const auto req_norm = std::filesystem::weakly_canonical(world_dir, ec);
        const auto& req_key = ec ? world_dir : req_norm;
        for (int i = 0; i < static_cast<int>(open_docs.size()); ++i) {
            const auto& d_path = (i == active_doc_idx) ? current_world_dir : open_docs[static_cast<std::size_t>(i)]->world_dir;
            std::error_code ec2;
            const auto d_norm = std::filesystem::weakly_canonical(d_path, ec2);
            if ((ec2 ? d_path : d_norm) == req_key) {
                const mmep::world::WorldSession* existing_sess =
                    (i == active_doc_idx) ? session.get() : open_docs[static_cast<std::size_t>(i)]->session.get();
                if (preferred_dimension_id.empty() ||
                    (existing_sess != nullptr && existing_sess->dimension().id == preferred_dimension_id)) {
                    activate_doc_tab(i);
                    return true;
                }
                // Refuse to silently wipe unsaved edits in another dimension of the same open world
                if (existing_sess != nullptr && !existing_sess->is_read_only() &&
                    existing_sess->dirty_chunk_count() > 0) {
                    activate_doc_tab(i);
                    log_status(
                        StatusSeverity::Warning,
                        "В открытом измерении (" + existing_sess->dimension().id +
                            ") есть несохранённые правки (" + std::to_string(existing_sess->dirty_chunk_count()) +
                            " ч.). Сохраните или отмените их перед переключением на " +
                            std::string(preferred_dimension_id) + ".");
                    return false;
                }
                if (i == active_doc_idx) {
                    reuse_active_tab = true;
                    break;
                }
                activate_doc_tab(i);
                reuse_active_tab = true;
                break;
            }
        }
    }

    auto found_dims = mmep::world::discover_dimensions(world_dir);
    if (found_dims.empty()) {
        log_status(
            StatusSeverity::Error,
            "В папке не найдены регионы мира (.mca): " + mmep::io::path_to_utf8(world_dir));
        return false;
    }

    int target_idx = 0;
    if (!preferred_dimension_id.empty()) {
        for (std::size_t i = 0; i < found_dims.size(); ++i) {
            if (found_dims[i].id == preferred_dimension_id) {
                target_idx = static_cast<int>(i);
                break;
            }
        }
    } else {
        for (std::size_t i = 0; i < found_dims.size(); ++i) {
            if (found_dims[i].id == "minecraft:overworld") {
                target_idx = static_cast<int>(i);
                break;
            }
        }
    }

    cancel_and_join_map_worker();

    std::string prev_dim_id_for_rollback;
    if (reuse_active_tab && active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size())) {
        if (session != nullptr && !session->is_read_only() &&
            (session->dirty_chunk_count() > 0 || world_border_modified)) {
            log_status(
                StatusSeverity::Warning,
                "В текущем измерении есть несохранённые правки (" +
                    std::to_string(session->dirty_chunk_count()) +
                    " ч." + (world_border_modified ? " + World Border" : "") +
                    "). Сохраните изменения перед переключением измерения.");
            return false;
        }
        if (session != nullptr) {
            prev_dim_id_for_rollback = session->dimension().id;
        }
        // Переоткрытие измерения в той же вкладке: освобождаем session.lock до открытия
        session.reset();
        world_spawn.reset();
        world_region_files.clear();
        indexed_regions.clear();
        world_is_partial_region_index = false;
        world_existing_chunks.clear();
        map_2d_meta = ActiveMap2DMetadata{};
    } else {
        // Новая вкладка AutoCAD: сохраняем текущую активную вкладку в open_docs
        stash_active_doc();
        clear_active_world_fields();
        auto doc = std::make_unique<WorldDocument>();
        doc->id = next_doc_id++;
        doc->display_name = mmep::io::path_to_utf8(world_dir.filename());
        if (doc->display_name.empty()) {
            doc->display_name = mmep::io::path_to_utf8(world_dir);
        }
        doc->world_dir = world_dir;
        open_docs.push_back(std::move(doc));
        active_doc_idx = static_cast<int>(open_docs.size()) - 1;
    }

    mmep::world::WorldSessionOptions opts{};
    opts.read_only = open_read_only;
    opts.safe_copy_mode = settings.safe_world_copy_mode && !open_read_only;
    int resolved_open_mode_override = 0;
    if (const auto* wbind = find_world_asset_binding(world_dir); wbind != nullptr) {
        resolved_open_mode_override = wbind->open_mode_override;
        if (wbind->open_mode_override == 1) {
            opts.read_only = true;
            opts.safe_copy_mode = false;
        } else if (!open_read_only && wbind->open_mode_override == 2) {
            opts.read_only = false;
            opts.safe_copy_mode = true;
        } else if (!open_read_only && wbind->open_mode_override == 3) {
            opts.read_only = false;
            opts.safe_copy_mode = false;
        }
    }
    active_open_mode_override = resolved_open_mode_override;
    if (active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size())) {
        open_docs[static_cast<std::size_t>(active_doc_idx)]->open_mode_override = resolved_open_mode_override;
    }
    opts.create_region_backup_on_save = true;
    opts.reuse_existing_region_backup = settings.reuse_existing_region_backup;
    opts.incremental_autosave = settings.incremental_autosave;
    opts.world_copy_mode = settings.world_copy_zero_write
        ? mmep::world::WorldCopyMode::ReflinkOrCopy
        : mmep::world::WorldCopyMode::FullCopy;
    opts.max_cache_bytes =
        static_cast<std::size_t>(std::clamp(settings.world_cache_mb, 128, 262144)) * 1024ULL * 1024ULL;
    opts.max_undo_bytes = (settings.undo_budget_mb > 0)
        ? (static_cast<std::size_t>(std::clamp(settings.undo_budget_mb, 64, 131072)) * 1024ULL * 1024ULL)
        : ((safe_rss_budget_bytes > 0)
               ? std::clamp<std::size_t>(safe_rss_budget_bytes / 5ULL, 128ULL * 1024ULL * 1024ULL, 2048ULL * 1024ULL * 1024ULL)
               : (512ULL * 1024ULL * 1024ULL));

    auto opened = mmep::world::WorldSession::open(
        world_dir,
        found_dims[static_cast<std::size_t>(target_idx)].id,
        opts);
    if (!opened) {
        log_status(
            StatusSeverity::Error,
            "Ошибка открытия мира: " + opened.error().message);
        if (reuse_active_tab) {
            // Attempt to restore previous dimension cleanly so we never leave a zombie tab (session == nullptr).
            bool restored_prev = false;
            if (!prev_dim_id_for_rollback.empty()) {
                if (auto prev_open = mmep::world::WorldSession::open(world_dir, prev_dim_id_for_rollback, opts)) {
                    session = std::move(prev_open.value());
                    restored_prev = true;
                }
            }
            if (!restored_prev && active_doc_idx >= 0 &&
                active_doc_idx < static_cast<int>(open_docs.size())) {
                open_docs.erase(open_docs.begin() + static_cast<std::ptrdiff_t>(active_doc_idx));
                const int fallback_idx = open_docs.empty() ? -1 : static_cast<int>(open_docs.size()) - 1;
                active_doc_idx = -1;
                restore_doc_to_active(fallback_idx);
            }
        } else if (active_doc_idx >= 0 &&
                   active_doc_idx < static_cast<int>(open_docs.size())) {
            open_docs.erase(open_docs.begin() + static_cast<std::ptrdiff_t>(active_doc_idx));
            const int fallback_idx = open_docs.empty() ? -1 : static_cast<int>(open_docs.size()) - 1;
            active_doc_idx = -1;
            restore_doc_to_active(fallback_idx);
        }
        return false;
    }

    session = std::move(opened.value());
    if (reuse_active_tab) {
        // Clear previous dimension's edit layers so Overworld RuntimeStateIds never corrupt Nether/End!
        edit_layers.clear();
    }
    current_world_dir = world_dir;
    dimensions = std::move(found_dims);
    selected_dimension_idx = target_idx;
    if (active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size())) {
        open_docs[static_cast<std::size_t>(active_doc_idx)]->display_name =
            mmep::io::path_to_utf8(world_dir.filename());
        open_docs[static_cast<std::size_t>(active_doc_idx)]->world_dir = world_dir;
    }
    if (record_recent && !safe_mode_active) {
        record_recent_world(settings, world_dir);
    }

    const int fmt = infer_pack_format(session->world_data_version());
    asset_profile.target_pack_format = fmt;
    if (vfs != nullptr) {
        vfs->set_target_pack_format(fmt);
        vfs_indexed_files = vfs->indexed_file_count();
    }
    reset_editor_asset_caches();

    {
        std::lock_guard lock(job.mutex);
        job.has_mesh_stats = false;
        job.last_mesh_stats = mmep::mesher::MeshStats{};
        job.last_texture_count = 0;
        job.last_export_summary.clear();
        job.stream_batches.clear();
        job.progress_done = 0;
        job.progress_total = 0;
    }
    has_loaded_3d_scene = false;
    has_loaded_3d_bounds = false;
    active_scene_surface_only = false;
    active_scene_clip_xz = false;
    active_scene_whole_world = false;
    active_scene_batched_4x4 = false;
    streaming_scene_initialized = false;
    has_stream_center = false;
    has_lod_upgrade_check = false;
    std::set<mmep::world::ChunkPos>{}.swap(loaded_3d_chunks);
    std::set<mmep::world::ChunkPos>{}.swap(loaded_3d_detailed_chunks);
    std::set<mmep::world::ChunkPos>{}.swap(loaded_3d_lod_chunks);
    std::map<mmep::world::ChunkPos, std::vector<mmep::world::ChunkPos>>{}.swap(detailed_super_members_);
    std::map<mmep::world::ChunkPos, std::vector<mmep::world::ChunkPos>>{}.swap(lod_super_members_);
    std::set<mmep::world::ChunkPos>{}.swap(queued_incremental_remesh_);
    map_2d_dirty_needs_refresh = false;
    std::unordered_map<std::string, mmep::render::AtlasUvRect>{}.swap(active_atlas_uvs);
    std::vector<mmep::render::PackedChunkMesh>{}.swap(pending_chunk_updates);
    streaming_atlas_.reset();
    clear_ram_mesh_cache();
    release_unused_heap_memory();
    hover_hit_3d.reset();
    hover_block_label.clear();
    hover_biome_label.clear();
    ghost_preview = mmep::render::GhostPreviewParams{};
    camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
    camera_on_ground = false;
    camera_smooth_step_y = 0.0;
    walk_physics_frozen_loading = false;
    walk_physics_over_void = false;
    ui_goto_xz[0] = 0;
    ui_goto_xz[1] = 0;
    ui_bookmark_name_draft.clear();
    hover_reload_last_time = 0.0;
    hover_reload_last_mouse_x = -1e6f;
    hover_reload_last_mouse_y = -1e6f;
    hovered_selection_face = -1;
    dragging_selection_face = -1;
    viewport_brush_dragging = false;
    last_brush_stamp_pos.reset();
    editor_tool = EditorTool::SelectBox;
    viewport_mode = ViewportMode::Map2D;
    pending_autosave_recovery.reset();
    last_autosave_label.clear();
    last_autosaved_revision = 0;
    session_state_revision = 0;
    last_autosaved_session_revision = 0;
    last_autosave_view_hash_ = 0;
    autosave_view_dirty_ = false;
    autosave_had_dirty_chunks = false;
    last_autosave_time = std::chrono::steady_clock::now();
    active_world_gen_.fetch_add(1, std::memory_order_relaxed);
    current_gpu_geometry_bytes.store(0, std::memory_order_relaxed);
    request_clear_gpu_scene = true;
    request_clear_map_2d = true;

    // 1. Читаем точку спавна из level.dat (поддержка классического SpawnX/Y/Z и 1.21.9+/26.3+ spawn/pos)
    const std::string& dim_id = session->dimension().id;
    const bool is_nether = (dim_id == "minecraft:the_nether");
    const SpawnProbeResult spawn_info = read_level_dat_spawn(world_dir, dim_id);
    if (spawn_info.applies_to_dimension && spawn_info.pos.has_value()) {
        world_spawn = spawn_info.pos;
    }

    // 2. Быстро перечисляем r.X.Z.mca без открытия файлов; для мега-миров 1:1 (>256 регионов)
    //    индексируем заголовки 4 КиБ лениво вокруг спавна/камеры вместо полного скана всех файлов.
    world_region_files = mmep::world::list_region_files(session->dimension().region_dir);
    indexed_regions.clear();
    world_existing_chunks.clear();
    constexpr std::size_t kFullRegionIndexThreshold = 256ULL;
    world_is_partial_region_index = (world_region_files.size() > kFullRegionIndexThreshold);

    const mmep::world::ChunkPos initial_anchor_chunk{
        mmep::world::block_to_chunk(world_spawn.has_value() ? world_spawn->x : 0),
        mmep::world::block_to_chunk(world_spawn.has_value() ? world_spawn->z : 0),
    };
    if (!world_is_partial_region_index) {
        for (const auto& rf : world_region_files) {
            indexed_regions.insert(rf.pos);
            if (auto keys = mmep::world::list_region_chunks(rf.path)) {
                world_existing_chunks.reserve(world_existing_chunks.size() + keys.value().size());
                for (const auto& k : keys.value()) {
                    world_existing_chunks.push_back(mmep::world::ChunkPos{
                        rf.pos.x * 32 + k.local_x,
                        rf.pos.z * 32 + k.local_z,
                    });
                }
            }
        }
        std::sort(world_existing_chunks.begin(), world_existing_chunks.end());
        world_existing_chunks.erase(
            std::unique(world_existing_chunks.begin(), world_existing_chunks.end()),
            world_existing_chunks.end());
    } else {
        ensure_regions_indexed_around(initial_anchor_chunk, 12);
    }

    // 3. Зондируем непустые секции вокруг спавна (или ближайшего существующего чанка) для реальных [min_y..max_y]
    bool auto_bounds_found = false;
    std::int32_t found_min_y = std::numeric_limits<std::int32_t>::max();
    std::int32_t found_max_y = std::numeric_limits<std::int32_t>::min();
    std::int32_t anchor_x = world_spawn.has_value() ? world_spawn->x : 0;
    std::int32_t anchor_z = world_spawn.has_value() ? world_spawn->z : 0;
    std::int32_t cursor_y = world_spawn.has_value() ? world_spawn->y : 64;

    if (!world_existing_chunks.empty()) {
        const mmep::world::ChunkPos target_chunk{
            mmep::world::block_to_chunk(anchor_x),
            mmep::world::block_to_chunk(anchor_z),
        };

        std::vector<mmep::world::ChunkPos> nearest = world_existing_chunks;
        const std::size_t max_probe = std::min<std::size_t>(nearest.size(), 64);
        std::partial_sort(
            nearest.begin(),
            nearest.begin() + static_cast<std::ptrdiff_t>(max_probe),
            nearest.end(),
            [&](const auto& a, const auto& b) {
                const std::int64_t dax = static_cast<std::int64_t>(a.x) - target_chunk.x;
                const std::int64_t daz = static_cast<std::int64_t>(a.z) - target_chunk.z;
                const std::int64_t dbx = static_cast<std::int64_t>(b.x) - target_chunk.x;
                const std::int64_t dbz = static_cast<std::int64_t>(b.z) - target_chunk.z;
                return (dax * dax + daz * daz) < (dbx * dbx + dbz * dbz);
            });

        std::optional<mmep::world::ChunkPos> anchor_chunk;
        for (std::size_t i = 0; i < max_probe; ++i) {
            std::int32_t c_min_y = std::numeric_limits<std::int32_t>::max();
            std::int32_t c_max_y = std::numeric_limits<std::int32_t>::min();
            if (probe_chunk_non_air_y(*session, nearest[i], is_nether, c_min_y, c_max_y)) {
                anchor_chunk = nearest[i];
                found_min_y = c_min_y;
                found_max_y = c_max_y;
                auto_bounds_found = true;
                break;
            }
        }

        if (anchor_chunk.has_value()) {
            // Дозондируем соседние чанки 3x3 вокруг опорного для точного вертикального диапазона
            for (const auto& c : world_existing_chunks) {
                if (c == *anchor_chunk) {
                    continue;
                }
                if (std::abs(c.x - anchor_chunk->x) <= 1 && std::abs(c.z - anchor_chunk->z) <= 1) {
                    (void)probe_chunk_non_air_y(*session, c, is_nether, found_min_y, found_max_y);
                }
            }

            if (!world_spawn.has_value() || *anchor_chunk != target_chunk) {
                anchor_x = anchor_chunk->x * 16 + 8;
                anchor_z = anchor_chunk->z * 16 + 8;
            }

            if (auto surf_y = probe_column_surface_y(*session, anchor_x, anchor_z, is_nether)) {
                cursor_y = *surf_y;
            } else {
                cursor_y = found_max_y;
            }

            const std::int32_t y_lo = found_min_y;
            const std::int32_t y_hi = std::max(found_max_y, found_min_y + 1);
            world_bounds_min_y = y_lo;
            world_bounds_max_y = y_hi;
            const std::int32_t y_span = y_hi - y_lo + 1;
            const std::int32_t half_xz = (y_span > 160) ? 16 : 24;

            // Точный расчёт Y строго по самому высокому/низкому невоздушному блоку внутри начальной области выделения
            std::int32_t sel_lo_y = std::numeric_limits<std::int32_t>::max();
            std::int32_t sel_hi_y = std::numeric_limits<std::int32_t>::min();
            if (probe_box_non_air_y(
                    *session,
                    anchor_x - half_xz,
                    anchor_x + half_xz,
                    anchor_z - half_xz,
                    anchor_z + half_xz,
                    is_nether,
                    sel_lo_y,
                    sel_hi_y)) {
                selection_min = mmep::world::BlockPos{anchor_x - half_xz, sel_lo_y, anchor_z - half_xz};
                selection_max = mmep::world::BlockPos{
                    anchor_x + half_xz,
                    std::max(sel_hi_y, sel_lo_y),
                    anchor_z + half_xz};
            } else {
                selection_min = mmep::world::BlockPos{anchor_x - half_xz, y_lo, anchor_z - half_xz};
                selection_max = mmep::world::BlockPos{anchor_x + half_xz, y_hi, anchor_z + half_xz};
            }
            cursor_block = mmep::world::BlockPos{anchor_x, cursor_y, anchor_z};
        } else {
            const auto first_c = nearest.front();
            anchor_x = first_c.x * 16 + 8;
            anchor_z = first_c.z * 16 + 8;
            world_bounds_min_y = -64;
            world_bounds_max_y = 319;
            selection_min = mmep::world::BlockPos{anchor_x - 16, -64, anchor_z - 16};
            selection_max = mmep::world::BlockPos{anchor_x + 16, 64, anchor_z + 16};
            cursor_block = mmep::world::BlockPos{anchor_x, 0, anchor_z};
        }
    }

    focus_camera_on_selection();
    focus_map_2d_on_selection();

    std::ostringstream oss;
    oss << "Мир открыт: " << mmep::io::path_to_utf8(world_dir.filename())
        << " | Измерение: " << dim_id
        << " | DataVersion: " << session->world_data_version()
        << " | Чанков: " << world_existing_chunks.size();
    if (auto_bounds_found) {
        oss << " | Y:[" << found_min_y << ".." << found_max_y << "]";
    }
    if (world_spawn.has_value()) {
        oss << " | Спавн:(" << world_spawn->x << "," << world_spawn->y << "," << world_spawn->z << ")";
    }
    oss << (session->is_read_only()
                ? " [Read-Only]"
                : (session->is_safe_copy_mode() ? " [Безопасная копия]" : " [Прямая запись]"));
    log_status(StatusSeverity::Success, oss.str());

    // 3b. Сводка мира, per-world привязка JAR/модов (только при первичном открытии, чтобы не дублировать на смене измерения), World Border, игроки и метаданные .mmep
    refresh_world_summary();
    if (!reuse_active_tab) {
        apply_world_asset_binding_on_open(world_dir);
    }
    if (compute_active_session_vfs_sig() != mounted_vfs_session_sig_) {
        rebuild_vfs();
    }
    world_border = mmep::world::read_world_border(world_dir);
    world_border_modified = false;
    refresh_world_players();
    mmep_metadata.world_name = world_summary.level_name.empty()
        ? mmep::io::path_to_utf8(world_dir.filename())
        : world_summary.level_name;
    mmep_metadata.world_path = mmep::io::path_to_utf8(world_dir);
    mmep_metadata.dimension_id = dim_id;
    mmep_metadata.data_version = session->world_data_version();
    mmep_metadata.safe_copy_mode = session->is_safe_copy_mode();
    record_world_history(
        "Открытие мира",
        "Измерение " + dim_id + " (" + std::to_string(world_existing_chunks.size()) + " чанков)");

    // 4. Проверяем наличие снимков автосохранения (.mmepbak + чанки, в т.ч. для Read-Only сессий!)
    {
        const auto versions = scan_autosave_versions_for_active();
        if (!versions.empty()) {
            const auto& latest = versions.front();
            if (!session->is_read_only() || latest.has_session_snapshot) {
                pending_autosave_recovery = latest;
                log_status(
                    StatusSeverity::Warning,
                    "Найдено автосохранение от " +
                        format_unix_datetime(latest.info.saved_at_unix) + " (" +
                        std::to_string(latest.info.chunks.size()) +
                        " чанков" + (latest.has_session_snapshot ? " + .mmepbak" : "") +
                        "). Восстановите через панель над картой или «Файл → Восстановить».");
            }
        }
    }
    last_autosave_view_hash_ = 0;
    last_autosave_time = std::chrono::steady_clock::now();

    // Если мир открыт из экрана «Ресурсы», автоматически возвращаем пользователя на вкладку обзора мира
    if (active_workspace == StudioWorkspace::Resources) {
        set_studio_workspace(StudioWorkspace::Overview);
    }

    // 5. Не запускаем холостой рендер 2D/3D при открытии мира (если автозагрузка не включена пользователем).
    if (settings.auto_load_view_on_open && !world_existing_chunks.empty()) {
        start_map_2d_job();
    }
    return true;
}

void AppState::generate_and_open_bench_world(std::string_view preset, bool force_regenerate) {
    const auto* info = mmep::world::find_bench_world_preset(preset);
    if (info == nullptr) {
        log_status(StatusSeverity::Error, "Неизвестный пресет тестового мира: " + std::string(preset));
        return;
    }

    const std::filesystem::path target_dir = bench_worlds_dir() / mmep::io::path_from_utf8(info->folder_name);
    std::error_code ec;
    const bool already_exists =
        std::filesystem::is_regular_file(target_dir / "level.dat", ec) && !ec;

    // Автоматически пересоздаём устаревшие кэшированные тестовые миры (если маркер версии отличается от v2)
    bool stale_bench = false;
    if (already_exists && !force_regenerate) {
        std::string found_ver;
        if (std::ifstream vin(target_dir / ".mmep_bench_version"); vin) {
            std::getline(vin, found_ver);
            while (!found_ver.empty() && (found_ver.back() == '\r' || found_ver.back() == '\n' || found_ver.back() == ' ')) {
                found_ver.pop_back();
            }
        }
        if (found_ver != mmep::world::kBenchWorldGeneratorVersion) {
            stale_bench = true;
            force_regenerate = true;
        }
    }

    if (force_regenerate && std::filesystem::exists(target_dir, ec)) {
        // Если мир сейчас открыт во вкладке, закрываем его до пересоздания
        for (int i = static_cast<int>(open_docs.size()) - 1; i >= 0; --i) {
            if (open_docs[static_cast<std::size_t>(i)]->world_dir == target_dir) {
                close_doc_tab(i);
            }
        }
        std::filesystem::remove_all(target_dir, ec);
        thumbnails.clear_metadata();
        if (stale_bench) {
            log_status(
                StatusSeverity::Info,
                "Обнаружен устаревший тестовый мир «" + std::string(info->display_name) +
                    "» — автоматически пересоздаётся по новой версии генератора...");
        }
    }

    if (force_regenerate || !already_exists) {
        mmep::world::BenchWorldOptions opts{};
        opts.output_dir = target_dir;
        opts.preset = std::string(info->id);
        auto res = mmep::world::generate_bench_world(opts);
        if (!res) {
            log_status(
                StatusSeverity::Error,
                "Ошибка генерации тестового мира (" + std::string(info->display_name) + "): " +
                    res.error().message);
            return;
        }
        const auto& r = res.value();
        char msg[256];
        std::snprintf(
            msg,
            sizeof(msg),
            "Создан тестовый мир «%.*s»: %zu ч. (%zu рег., MC %s) за %.0f мс -> %s",
            static_cast<int>(info->display_name.size()),
            info->display_name.data(),
            r.chunks_written,
            r.regions_written,
            r.mc_version.c_str(),
            r.elapsed_ms,
            mmep::io::path_to_utf8(target_dir).c_str());
        log_status(StatusSeverity::Success, msg);
    }

    open_world(target_dir);
}

bool AppState::switch_dimension(int dimension_index) {
    if (current_world_dir.empty() ||
        dimension_index < 0 ||
        dimension_index >= static_cast<int>(dimensions.size())) {
        return false;
    }
    if (session != nullptr && (session->dirty_chunk_count() > 0 || world_border_modified)) {
        log_status(
            StatusSeverity::Warning,
            "Есть несохраненные правки (" + std::to_string(session->dirty_chunk_count()) +
                " ч." + (world_border_modified ? " + World Border" : "") +
                "). Сохраните изменения перед переключением измерения.");
        return false;
    }
    const std::string target_id = dimensions[static_cast<std::size_t>(dimension_index)].id;
    return open_world(current_world_dir, target_id, true);
}

void AppState::close_world() {
    if (active_doc_idx >= 0) {
        request_close_doc_tab(active_doc_idx);
    }
}

void AppState::set_viewport_mode(ViewportMode new_mode) noexcept {
    viewport_mode = new_mode;
    viewport_dragging_rmb = false;
    viewport_dragging_mmb = false;
    viewport_brush_dragging = false;
    last_brush_stamp_pos.reset();
    map_2d_view.dragging_pan = false;
    map_2d_view.dragging_select = false;
    camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
    camera_on_ground = false;
    switch (new_mode) {
        case ViewportMode::Map2D:
            break;
        case ViewportMode::Perspective3D:
            camera.set_mode(mmep::render::CameraMode::Perspective);
            break;
        case ViewportMode::TopDownOrtho3D:
            camera.set_mode(mmep::render::CameraMode::TopDownOrtho);
            break;
        case ViewportMode::IsometricIndev:
            camera.set_mode(mmep::render::CameraMode::IsometricOrtho);
            break;
    }
}

void AppState::cycle_viewport_mode() noexcept {
    switch (viewport_mode) {
        case ViewportMode::Map2D:
            set_viewport_mode(ViewportMode::Perspective3D);
            break;
        case ViewportMode::Perspective3D:
            set_viewport_mode(ViewportMode::IsometricIndev);
            break;
        case ViewportMode::TopDownOrtho3D:
        case ViewportMode::IsometricIndev:
            set_viewport_mode(ViewportMode::Map2D);
            break;
    }
}

void AppState::ensure_regions_indexed_around(mmep::world::ChunkPos center_chunk, int radius_regions) {
    if (!world_is_partial_region_index || world_region_files.empty()) {
        return;
    }
    const mmep::world::RegionPos center_r{
        mmep::world::chunk_to_region(center_chunk.x),
        mmep::world::chunk_to_region(center_chunk.z),
    };
    const int rad = std::clamp(radius_regions, 1, 32);

    std::vector<const mmep::world::RegionFileEntry*> candidates;
    candidates.reserve(256);
    for (const auto& rf : world_region_files) {
        if (indexed_regions.contains(rf.pos)) {
            continue;
        }
        if (std::abs(rf.pos.x - center_r.x) <= rad && std::abs(rf.pos.z - center_r.z) <= rad) {
            candidates.push_back(&rf);
        }
    }
    // Если вокруг спавна пусто (мир далеко от 0,0) и ещё ничего не индексировано — берём ближайшие существующие регионы
    if (candidates.empty() && indexed_regions.empty()) {
        candidates.reserve(world_region_files.size());
        for (const auto& rf : world_region_files) {
            candidates.push_back(&rf);
        }
    }
    if (candidates.empty()) {
        return;
    }

    constexpr std::size_t kMaxRegionsPerBatch = 128ULL;
    const std::size_t take_n = std::min(candidates.size(), kMaxRegionsPerBatch);
    std::partial_sort(
        candidates.begin(),
        candidates.begin() + static_cast<std::ptrdiff_t>(take_n),
        candidates.end(),
        [&](const mmep::world::RegionFileEntry* a, const mmep::world::RegionFileEntry* b) {
            const std::int64_t da =
                static_cast<std::int64_t>(a->pos.x - center_r.x) * (a->pos.x - center_r.x) +
                static_cast<std::int64_t>(a->pos.z - center_r.z) * (a->pos.z - center_r.z);
            const std::int64_t db =
                static_cast<std::int64_t>(b->pos.x - center_r.x) * (b->pos.x - center_r.x) +
                static_cast<std::int64_t>(b->pos.z - center_r.z) * (b->pos.z - center_r.z);
            return da < db;
        });

    bool added = false;
    for (std::size_t i = 0; i < take_n; ++i) {
        const auto& rf = *candidates[i];
        indexed_regions.insert(rf.pos);
        if (auto keys = mmep::world::list_region_chunks(rf.path)) {
            world_existing_chunks.reserve(world_existing_chunks.size() + keys.value().size());
            for (const auto& k : keys.value()) {
                world_existing_chunks.push_back(mmep::world::ChunkPos{
                    rf.pos.x * 32 + k.local_x,
                    rf.pos.z * 32 + k.local_z,
                });
                added = true;
            }
        }
    }
    if (added) {
        std::sort(world_existing_chunks.begin(), world_existing_chunks.end());
        world_existing_chunks.erase(
            std::unique(world_existing_chunks.begin(), world_existing_chunks.end()),
            world_existing_chunks.end());
    }
    if (indexed_regions.size() >= world_region_files.size()) {
        world_is_partial_region_index = false;
    }
}

void AppState::index_all_regions_up_to(std::size_t max_regions) {
    if (!world_is_partial_region_index || world_region_files.empty()) {
        return;
    }
    std::vector<const mmep::world::RegionFileEntry*> remaining;
    remaining.reserve(world_region_files.size());
    for (const auto& rf : world_region_files) {
        if (!indexed_regions.contains(rf.pos)) {
            remaining.push_back(&rf);
        }
    }
    if (remaining.empty()) {
        world_is_partial_region_index = false;
        return;
    }
    const std::size_t budget =
        (indexed_regions.size() >= max_regions) ? 0ULL : (max_regions - indexed_regions.size());
    if (budget == 0ULL) {
        return;
    }
    const std::size_t take_n = std::min(remaining.size(), budget);
    bool added = false;
    for (std::size_t i = 0; i < take_n; ++i) {
        const auto& rf = *remaining[i];
        indexed_regions.insert(rf.pos);
        if (auto keys = mmep::world::list_region_chunks(rf.path)) {
            world_existing_chunks.reserve(world_existing_chunks.size() + keys.value().size());
            for (const auto& k : keys.value()) {
                world_existing_chunks.push_back(mmep::world::ChunkPos{
                    rf.pos.x * 32 + k.local_x,
                    rf.pos.z * 32 + k.local_z,
                });
                added = true;
            }
        }
    }
    if (added) {
        std::sort(world_existing_chunks.begin(), world_existing_chunks.end());
        world_existing_chunks.erase(
            std::unique(world_existing_chunks.begin(), world_existing_chunks.end()),
            world_existing_chunks.end());
    }
    if (indexed_regions.size() >= world_region_files.size()) {
        world_is_partial_region_index = false;
    }
}

void AppState::focus_camera_on_selection() {
    const auto [lo, hi] = normalized_selection();
    camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
    camera_on_ground = false;
    camera.focus_box(lo, hi);
}

void AppState::focus_camera_on_block(mmep::world::BlockPos target) {
    camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
    camera_on_ground = false;
    const mmep::world::BlockPos lo{target.x - 4, target.y - 3, target.z - 4};
    const mmep::world::BlockPos hi{target.x + 4, target.y + 3, target.z + 4};
    camera.focus_box(lo, hi);
}

void AppState::focus_map_2d_on_selection(float canvas_w, float canvas_h) noexcept {
    const auto [lo, hi] = normalized_selection();
    const double span_x = std::max(8.0, static_cast<double>(hi.x - lo.x + 1));
    const double span_z = std::max(8.0, static_cast<double>(hi.z - lo.z + 1));
    map_2d_view.center_x = (static_cast<double>(lo.x) + static_cast<double>(hi.x + 1)) * 0.5;
    map_2d_view.center_z = (static_cast<double>(lo.z) + static_cast<double>(hi.z + 1)) * 0.5;

    const double safe_w = std::max(120.0, static_cast<double>(canvas_w));
    const double safe_h = std::max(120.0, static_cast<double>(canvas_h));
    const double fit_x = (safe_w * 0.62) / span_x;
    const double fit_z = (safe_h * 0.62) / span_z;
    map_2d_view.pixels_per_block = std::clamp(std::min(fit_x, fit_z), 0.15, 16.0);
}

void AppState::fit_map_2d_to_world(float canvas_w, float canvas_h) noexcept {
    if (!map_2d_meta.valid || map_2d_meta.width <= 0 || map_2d_meta.height <= 0) {
        focus_map_2d_on_selection(canvas_w, canvas_h);
        return;
    }
    const double x0 = static_cast<double>(map_2d_meta.origin_block_x());
    const double z0 = static_cast<double>(map_2d_meta.origin_block_z());
    const double bpp = static_cast<double>(std::max(1, map_2d_meta.blocks_per_pixel));
    const double w = static_cast<double>(map_2d_meta.width) * bpp;
    const double h = static_cast<double>(map_2d_meta.height) * bpp;
    map_2d_view.center_x = x0 + w * 0.5;
    map_2d_view.center_z = z0 + h * 0.5;

    const double safe_w = std::max(120.0, static_cast<double>(canvas_w));
    const double safe_h = std::max(120.0, static_cast<double>(canvas_h));
    const double fit_x = (safe_w * 0.88) / std::max(16.0, w);
    const double fit_z = (safe_h * 0.88) / std::max(16.0, h);
    map_2d_view.pixels_per_block = std::clamp(std::min(fit_x, fit_z), 0.015, 16.0);
}

void AppState::save_world_changes(bool confirm_direct_overwrite) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    cancel_and_join_map_worker();
    if (is_active_doc_temp_structure()) {
        log_status(
            StatusSeverity::Warning,
            "Это временное рабочее пространство структуры (.litematic/.schem). "
            "Используйте «Экспорт» или «Файл → Сохранить копию мира...» вместо прямого сохранения.");
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме Read-Only, сохранение недоступно.");
        return;
    }
    if (session->dirty_chunk_count() == 0 && !world_border_modified) {
        log_status(StatusSeverity::Info, "Нет несохраненных изменений.");
        return;
    }

    mmep::world::SaveStats s{};
    if (session->dirty_chunk_count() > 0) {
        auto res = session->save_dirty_chunks(confirm_direct_overwrite);
        if (!res) {
            log_status(StatusSeverity::Error, "Ошибка сохранения мира: " + res.error().message);
            return;
        }
        s = res.value();
    } else if (session->is_safe_copy_mode() && !confirm_direct_overwrite) {
        log_status(
            StatusSeverity::Warning,
            "Режим безопасной копии: подтвердите прямую перезапись или сохраните копию мира.");
        return;
    }

    if (world_border_modified) {
        if (session->holds_session_lock()) {
            if (auto lv = session->verify_session_lock(); !lv) {
                log_status(StatusSeverity::Error, "Ошибка проверки session.lock: " + lv.error().message);
                return;
            }
        }
        auto wb = mmep::world::write_world_border(
            current_world_dir, world_border, !session->holds_session_lock());
        if (!wb) {
            log_status(StatusSeverity::Error, "Ошибка записи World Border: " + wb.error().message);
            return;
        }
        world_border.present_in_level_dat = true;
        world_border_modified = false;
    }
    const auto root = current_autosave_world_root();
    if (!root.empty()) {
        mmep::world::clear_autosave_snapshot(root);
    }
    pending_autosave_recovery.reset();
    autosave_had_dirty_chunks = false;
    last_autosaved_revision = session->edit_revision();
    last_autosave_time = std::chrono::steady_clock::now();
    refresh_global_autosaves();

    record_world_history(
        "Сохранение в мир",
        "Регионов: " + std::to_string(s.regions_written) + ", бэкапов: " + std::to_string(s.backups_created),
        0,
        s.chunks_written);
    session_modified = false;

    std::ostringstream oss;
    oss << "Мир сохранен: регионов " << s.regions_written
        << ", чанков " << s.chunks_written
        << ", бэкапов (.mmep.bak) " << s.backups_created;
    log_status(StatusSeverity::Success, oss.str());
}

void AppState::save_world_as_copy(const std::filesystem::path& dest_world_dir) {
    if (session == nullptr || is_job_running()) {
        close_tab_after_copy_save = false;
        exit_after_copy_save = false;
        return;
    }
    cancel_and_join_map_worker();
    if (dest_world_dir.empty()) {
        close_tab_after_copy_save = false;
        exit_after_copy_save = false;
        return;
    }
    auto res = session->save_as_world_copy(dest_world_dir);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка сохранения копии мира: " + res.error().message);
        close_tab_after_copy_save = false;
        exit_after_copy_save = false;
        return;
    }
    if (world_border_modified) {
        if (auto wb_res = mmep::world::write_world_border(dest_world_dir, world_border); !wb_res) {
            log_status(StatusSeverity::Warning, "Не удалось записать World Border в копию: " + wb_res.error().message);
        }
    }
    const auto& s = res.value();
    record_world_history(
        "Сохранение копии мира",
        mmep::io::path_to_utf8(dest_world_dir),
        0,
        s.chunks_written);
    std::ostringstream oss;
    oss << "Копия мира сохранена в \"" << mmep::io::path_to_utf8(dest_world_dir)
        << "\" (регионов: " << s.regions_written << ", чанков: " << s.chunks_written
        << "). Исходный мир не изменён!";
    log_status(StatusSeverity::Success, oss.str());

    if (close_tab_after_copy_save) {
        close_tab_after_copy_save = false;
        int idx = find_doc_index_by_id(pending_close_doc_id);
        if (idx < 0) {
            idx = (pending_close_doc_idx >= 0) ? pending_close_doc_idx : active_doc_idx;
        }
        pending_close_doc_idx = -1;
        pending_close_doc_id = 0;
        // Close ONLY if it matches the tab we just exported a copy of, and pass discard_unsaved=true
        // so we don't leave a stale quit/ recovery snapshot for the source world.
        if (idx == active_doc_idx && idx >= 0 && idx < static_cast<int>(open_docs.size())) {
            close_doc_tab(idx, true);
        }
    }
    if (exit_after_copy_save) {
        exit_after_copy_save = false;
        force_exit_confirmed = true;
        SDL_Event qe{};
        qe.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&qe);
    }
}

std::optional<std::int32_t> AppState::probe_surface_y_at(std::int32_t world_x, std::int32_t world_z) {
    if (auto sy = map_2d_meta.surface_y_at(world_x, world_z)) {
        return sy;
    }
    if (session == nullptr || is_job_running()) {
        return std::nullopt;
    }
    const bool is_nether = (session->dimension().id == "minecraft:the_nether");
    return probe_column_surface_y(*session, world_x, world_z, is_nether);
}

unsigned int AppState::resolved_worker_thread_count() const noexcept {
    if (settings.worker_threads > 0) {
        return static_cast<unsigned int>(std::clamp(settings.worker_threads, 1, 32));
    }
    const unsigned int hw = std::thread::hardware_concurrency();
    if (hw <= 2) {
        return std::max(1U, hw);
    }
    return std::clamp(hw - 1U, 2U, 16U);
}

bool AppState::is_job_running() const {
    std::lock_guard lock(job.mutex);
    return job.running;
}

bool AppState::is_streaming_3d_running() const {
    std::lock_guard lock(job.mutex);
    return job.running && job.is_streaming_3d;
}

bool AppState::is_map_2d_on_worker_running() const {
    std::lock_guard lock(job.mutex);
    return job.running && job.is_map_2d_on_worker;
}

bool AppState::is_bulk_edit_running() const {
    std::lock_guard lock(job.mutex);
    return job.running && job.is_bulk_edit;
}

bool AppState::is_map_job_running() const {
    std::lock_guard lock(map_job.mutex);
    return map_job.running;
}

void AppState::cancel_background_job() {
    job.cancel_requested.store(true, std::memory_order_relaxed);
    spdlog::info("Запрошена отмена текущей фоновой задачи.");
}

void AppState::join_worker_if_needed() {
    bool can_join = false;
    {
        std::lock_guard lock(job.mutex);
        can_join = (!job.running || job.worker_finished);
    }
    if (can_join && worker_thread_.joinable()) {
        worker_thread_.join();
        std::lock_guard lock(job.mutex);
        job.worker_finished = false;
    }
}

void AppState::cancel_and_join_worker() {
    job.cancel_requested.store(true, std::memory_order_relaxed);
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    std::lock_guard lock(job.mutex);
    // КРИТИЧНО (P0-2): до очистки отложенных батчей возвращаем их dirty-строки обратно в DynamicTextureAtlas,
    // иначе следующие инкрементальные патчи потеряют текстуры, и блоки на GPU станут навсегда чёрными!
    if (streaming_atlas_ != nullptr) {
        for (const auto& b : job.stream_batches) {
            if (!b.reset_scene && b.dirty_y_height > 0) {
                streaming_atlas_->mark_dirty_rows(b.dirty_y_start, b.dirty_y_start + b.dirty_y_height);
            }
        }
    }
    job.running = false;
    job.worker_finished = false;
    job.is_streaming_3d = false;
    job.is_bulk_edit = false;
    job.post_edit_remesh_needed = false;
    job.post_edit_refresh_map = false;
    job.has_completion_notice = false;
    job.completion_message.clear();
    job.stage.clear();
    job.progress_done = 0;
    job.progress_total = 0;
    job.stream_batches.clear();
    job.cancel_requested.store(false, std::memory_order_relaxed);
}

void AppState::join_map_worker_if_needed() {
    bool can_join = false;
    {
        std::lock_guard lock(map_job.mutex);
        can_join = (!map_job.running || map_job.worker_finished);
    }
    if (can_join && map_worker_thread_.joinable()) {
        map_worker_thread_.join();
        std::lock_guard lock(map_job.mutex);
        map_job.worker_finished = false;
    }
}

void AppState::cancel_and_join_map_worker() {
    map_job.cancel_requested.store(true, std::memory_order_relaxed);
    if (map_worker_thread_.joinable()) {
        map_worker_thread_.join();
    }
    std::lock_guard lock(map_job.mutex);
    map_job.running = false;
    map_job.worker_finished = false;
    map_job.stage.clear();
    map_job.ready_map.reset();
    map_job.has_completion_notice = false;
    map_job.cancel_requested.store(false, std::memory_order_relaxed);
}

void AppState::poll_background_job() {
    join_worker_if_needed();
    join_map_worker_if_needed();
    join_modrinth_worker_if_needed();
    join_modrinth_icon_worker_if_needed();
    join_player_lookup_worker_if_needed();
    join_mojang_worker_if_needed();

    bool has_notice = false;
    StatusSeverity severity = StatusSeverity::Info;
    std::string msg;
    bool need_post_remesh = false;
    bool need_post_map = false;
    mmep::world::BlockPos post_lo{0, 0, 0};
    mmep::world::BlockPos post_hi{0, 0, 0};
    {
        std::lock_guard lock(job.mutex);
        if (job.has_completion_notice) {
            has_notice = true;
            severity = job.completion_severity;
            msg = std::move(job.completion_message);
            job.has_completion_notice = false;
        }
        if (!job.running && job.post_edit_remesh_needed) {
            need_post_remesh = true;
            need_post_map = job.post_edit_refresh_map;
            post_lo = job.post_edit_lo;
            post_hi = job.post_edit_hi;
            job.post_edit_remesh_needed = false;
            job.post_edit_refresh_map = false;
        }
    }
    if (has_notice) {
        if (severity == StatusSeverity::Success && !msg.empty() &&
            (msg.find("Экспорт") != std::string::npos ||
             msg.find("сохран") != std::string::npos ||
             msg.find("PNG") != std::string::npos ||
             msg.find(".glb") != std::string::npos ||
             msg.find(".obj") != std::string::npos ||
             msg.find(".schem") != std::string::npos)) {
            std::filesystem::path open_dir;
            if (!last_export_path.empty()) {
                open_dir = last_export_path.parent_path();
            }
            show_toast(msg, std::move(open_dir));
        }
        log_status(severity, std::move(msg));
    }
    if (need_post_remesh && session != nullptr) {
        if (has_loaded_3d_scene) {
            remesh_dirty_bounds(post_lo, post_hi);
        } else {
            // Always invalidate RAM mesh cache even when editing from 2D map!
            const std::int32_t cx0 = mmep::world::block_to_chunk(std::min(post_lo.x, post_hi.x));
            const std::int32_t cx1 = mmep::world::block_to_chunk(std::max(post_lo.x, post_hi.x));
            const std::int32_t cz0 = mmep::world::block_to_chunk(std::min(post_lo.z, post_hi.z));
            const std::int32_t cz1 = mmep::world::block_to_chunk(std::max(post_lo.z, post_hi.z));
            const std::int64_t span = static_cast<std::int64_t>(cx1 - cx0 + 1) * static_cast<std::int64_t>(cz1 - cz0 + 1);
            if (span > 0 && span <= 4096) {
                std::vector<mmep::world::ChunkPos> inv_chunks;
                inv_chunks.reserve(static_cast<std::size_t>(span));
                for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
                    for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
                        inv_chunks.push_back(mmep::world::ChunkPos{cx, cz});
                    }
                }
                invalidate_ram_mesh_cache_chunks(inv_chunks);
            } else {
                clear_ram_mesh_cache();
            }
        }
        if (need_post_map) {
            if (viewport_mode == ViewportMode::Map2D && !is_job_running()) {
                map_2d_dirty_needs_refresh = false;
                start_map_2d_job();
            } else {
                map_2d_dirty_needs_refresh = true;
            }
        }
    }

    // Дренаж накопленных мазков кисти (coalescing) и отложенного обновления 2D-карты при переключении в 2D
    if (!is_job_running() && session != nullptr) {
        if (!queued_incremental_remesh_.empty() && has_loaded_3d_scene) {
            std::vector<mmep::world::ChunkPos> pending(
                queued_incremental_remesh_.begin(), queued_incremental_remesh_.end());
            queued_incremental_remesh_.clear();
            remesh_chunks_incremental(pending, true);
        } else if (viewport_mode == ViewportMode::Map2D &&
                   map_2d_dirty_needs_refresh &&
                   !is_map_job_running() &&
                   !world_existing_chunks.empty()) {
            map_2d_dirty_needs_refresh = false;
            start_map_2d_job();
        }
    }

    bool has_map_notice = false;
    StatusSeverity map_sev = StatusSeverity::Info;
    std::string map_msg;
    {
        std::lock_guard lock(map_job.mutex);
        if (map_job.has_completion_notice) {
            has_map_notice = true;
            map_sev = map_job.completion_severity;
            map_msg = std::move(map_job.completion_message);
            map_job.has_completion_notice = false;
        }
    }
    if (has_map_notice) {
        log_status(map_sev, std::move(map_msg));
    }

    // Дренаж результатов фоновых запросов Modrinth API v2 / .mrpack
    bool has_mr_notice = false;
    StatusSeverity mr_sev = StatusSeverity::Info;
    std::string mr_msg;
    std::optional<mmep::net::ModrinthSearchResult> ready_search;
    std::optional<std::pair<std::string, std::vector<mmep::net::ModrinthVersion>>> ready_versions;
    std::vector<std::filesystem::path> mount_mods;
    std::vector<std::filesystem::path> mount_rps;
    {
        std::lock_guard lock(modrinth.mutex);
        if (modrinth.has_completion_notice) {
            has_mr_notice = true;
            mr_sev = modrinth.completion_severity;
            mr_msg = std::move(modrinth.completion_message);
            modrinth.has_completion_notice = false;
        }
        if (modrinth.ready_search.has_value()) {
            ready_search = std::move(modrinth.ready_search);
            modrinth.ready_search.reset();
        }
        if (modrinth.ready_versions.has_value()) {
            ready_versions = std::move(modrinth.ready_versions);
            modrinth.ready_versions.reset();
        }
        if (!modrinth.ready_mount_mods.empty()) {
            mount_mods = std::move(modrinth.ready_mount_mods);
            modrinth.ready_mount_mods.clear();
        }
        if (!modrinth.ready_mount_resource_packs.empty()) {
            mount_rps = std::move(modrinth.ready_mount_resource_packs);
            modrinth.ready_mount_resource_packs.clear();
        }
    }

    // Дренаж готовых иконок проектов Modrinth -> загрузка текстур на GPU
    {
        std::vector<std::pair<std::string, std::vector<std::uint8_t>>> ready_icons;
        {
            std::lock_guard ilock(modrinth.icon_mutex);
            if (!modrinth.ready_icons.empty()) {
                ready_icons = std::move(modrinth.ready_icons);
                modrinth.ready_icons.clear();
            }
        }
        for (const auto& [url, bytes] : ready_icons) {
            if (bytes.empty()) {
                thumbnails.mark_remote_icon_failed(url);
            } else {
                thumbnails.store_remote_icon_bytes(url, bytes);
            }
        }
    }

    // Дренаж выделенного фонового потока скана игроков и Mojang/PlayerDB резолва (с проверкой active_world_gen_)
    {
        bool has_pl_notice = false;
        StatusSeverity pl_sev = StatusSeverity::Info;
        std::string pl_msg;
        std::uint64_t pl_gen = 0;
        std::optional<std::vector<mmep::world::WorldPlayerInfo>> scanned_players;
        bool trigger_online = false;
        std::unordered_map<std::string, std::string> resolved_players;
        {
            std::lock_guard plock(player_lookup.mutex);
            pl_gen = player_lookup.world_gen;
            if (player_lookup.has_completion_notice) {
                has_pl_notice = true;
                pl_sev = player_lookup.completion_severity;
                pl_msg = std::move(player_lookup.completion_message);
                player_lookup.has_completion_notice = false;
            }
            if (player_lookup.ready_scanned_players.has_value()) {
                scanned_players = std::move(player_lookup.ready_scanned_players);
                player_lookup.ready_scanned_players.reset();
                trigger_online = player_lookup.trigger_online_lookup_after_scan;
                player_lookup.trigger_online_lookup_after_scan = false;
            }
            if (!player_lookup.ready_resolved_names.empty()) {
                resolved_players = std::move(player_lookup.ready_resolved_names);
                player_lookup.ready_resolved_names.clear();
            }
        }
        const std::uint64_t cur_gen = active_world_gen_.load(std::memory_order_relaxed);
        if (pl_gen == cur_gen) {
            if (scanned_players.has_value()) {
                world_players = std::move(*scanned_players);
                if (trigger_online && settings.auto_lookup_online_player_names) {
                    bool has_unresolved_online = false;
                    for (const auto& p : world_players) {
                        if (!p.name_resolved && p.is_online_license() &&
                            !p.is_offline_pirate() && !p.is_bedrock_floodgate()) {
                            has_unresolved_online = true;
                            break;
                        }
                    }
                    if (has_unresolved_online) {
                        start_resolve_player_names_online();
                    }
                }
            }
            if (!resolved_players.empty()) {
                auto norm_u = [](std::string_view s) {
                    std::string out;
                    out.reserve(32);
                    for (unsigned char c : s) {
                        if (c != '-' && c != ' ') out.push_back(static_cast<char>(std::tolower(c)));
                    }
                    return out;
                };
                for (auto& p : world_players) {
                    const std::string key = norm_u(p.uuid);
                    if (auto it = resolved_players.find(key); it != resolved_players.end() && !it->second.empty()) {
                        p.name = it->second;
                        p.original_name = it->second;
                        p.name_resolved = true;
                    }
                }
                mmep::world::deduplicate_world_players(world_players);
            }
            if (has_pl_notice) {
                log_status(pl_sev, std::move(pl_msg));
            }
        }
    }

    if (ready_search.has_value()) {
        if (modrinth.append_next_results) {
            for (auto& hit : ready_search->hits) {
                const bool dup = std::any_of(
                    modrinth.hits.begin(),
                    modrinth.hits.end(),
                    [&](const auto& ex) {
                        return !hit.project_id.empty() && ex.project_id == hit.project_id;
                    });
                if (!dup) {
                    modrinth.hits.push_back(std::move(hit));
                }
            }
            modrinth.total_hits = ready_search->total_hits;
            modrinth.append_next_results = false;
        } else {
            modrinth.hits = std::move(ready_search->hits);
            modrinth.total_hits = ready_search->total_hits;
            modrinth.selected_hit_idx = modrinth.hits.empty() ? -1 : 0;
            modrinth.versions.clear();
            modrinth.versions_project_id.clear();
            modrinth.selected_version_idx = 0;
            if (!modrinth.hits.empty() && !is_modrinth_job_running()) {
                start_modrinth_fetch_versions(0);
            }
        }
        std::vector<std::string> icon_urls;
        icon_urls.reserve(modrinth.hits.size());
        for (const auto& h : modrinth.hits) {
            if (!h.icon_url.empty()) {
                icon_urls.push_back(h.icon_url);
            }
        }
        if (!icon_urls.empty()) {
            queue_modrinth_icon_downloads(icon_urls);
        }
    }
    if (ready_versions.has_value()) {
        modrinth.versions_project_id = std::move(ready_versions->first);
        modrinth.versions = std::move(ready_versions->second);
        modrinth.selected_version_idx = 0;
    }

    bool vfs_changed = false;
    bool target_is_active_tab = true;
    const bool mount_to_session = modrinth.target_mount_into_session;
    const std::uint64_t active_id =
        (active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size()) &&
         open_docs[static_cast<std::size_t>(active_doc_idx)] != nullptr)
            ? open_docs[static_cast<std::size_t>(active_doc_idx)]->id
            : 0ULL;

    std::vector<mmep::assets::SourceDescriptor>* target_mods_ptr = nullptr;
    std::vector<mmep::assets::SourceDescriptor>* target_rps_ptr = nullptr;
    WorldDocument* stashed_target_doc = nullptr;

    if (!mount_to_session) {
        target_mods_ptr = &asset_profile.mods;
        target_rps_ptr = &asset_profile.resource_packs;
    } else if (session != nullptr && modrinth.target_doc_id != 0 && active_id == modrinth.target_doc_id) {
        target_mods_ptr = &local_mods;
        target_rps_ptr = &local_resource_packs;
    } else if (modrinth.target_doc_id != 0) {
        // User switched tabs while Modrinth download was running: route assets to the ORIGINAL tab!
        for (auto& d : open_docs) {
            if (d != nullptr && d->id == modrinth.target_doc_id) {
                stashed_target_doc = d.get();
                target_mods_ptr = &d->local_mods;
                target_rps_ptr = &d->local_resource_packs;
                target_is_active_tab = false;
                break;
            }
        }
    }

    const std::string_view mod_prefix = mount_to_session ? "lmod" : "mod";
    const std::string_view rp_prefix = mount_to_session ? "lrp" : "rp";

    if (target_mods_ptr != nullptr && target_rps_ptr != nullptr) {
        auto& target_mods = *target_mods_ptr;
        auto& target_rps = *target_rps_ptr;
        for (const auto& mod_path : mount_mods) {
            const bool already_present = std::any_of(
                target_mods.begin(),
                target_mods.end(),
                [&](const auto& existing) { return existing.path == mod_path; });
            if (already_present) {
                continue;
            }
            const std::string filename = mmep::io::path_to_utf8(mod_path.filename());
            mmep::assets::SourceDescriptor desc{};
            desc.id = make_unique_source_id(target_mods, mod_prefix, filename);
            desc.display_name = filename;
            desc.layer = mmep::assets::SourceLayer::Mod;
            desc.path = mod_path;
            desc.enabled = true;
            desc.order_in_layer = static_cast<int>(target_mods.size());
            target_mods.push_back(std::move(desc));
            vfs_changed = true;
        }
        for (const auto& rp_path : mount_rps) {
            const bool already_present = std::any_of(
                target_rps.begin(),
                target_rps.end(),
                [&](const auto& existing) { return existing.path == rp_path; });
            if (already_present) {
                continue;
            }
            const std::string filename = mmep::io::path_to_utf8(rp_path.filename());
            mmep::assets::SourceDescriptor desc{};
            desc.id = make_unique_source_id(target_rps, rp_prefix, filename);
            desc.display_name = filename;
            desc.layer = mmep::assets::SourceLayer::ResourcePack;
            desc.path = rp_path;
            desc.enabled = true;
            // Вставляем в начало списка (наивысший приоритет, как в Minecraft)
            target_rps.insert(target_rps.begin(), std::move(desc));
            vfs_changed = true;
        }
    }
    if (vfs_changed) {
        if (stashed_target_doc != nullptr) {
            stashed_target_doc->session_modified = true;
            ++stashed_target_doc->session_state_revision;
        } else if (mount_to_session) {
            mark_session_modified();
        } else {
            persist_asset_stack_if_enabled();
        }
        if (target_is_active_tab) {
            if (is_streaming_3d_running()) {
                cancel_and_join_worker();
            }
            if (!is_job_running()) {
                rebuild_vfs();
            } else {
                deferred_vfs_rebuild_needed = true;
            }
        }
    } else if (deferred_vfs_rebuild_needed && !is_job_running()) {
        deferred_vfs_rebuild_needed = false;
        rebuild_vfs();
    }

    if (!mount_mods.empty() || !mount_rps.empty()) {
        std::lock_guard lock(modrinth.mutex);
        modrinth.target_mount_into_session = false;
        modrinth.target_doc_id = 0;
    }
    if (has_mr_notice) {
        log_status(mr_sev, std::move(mr_msg));
    }

    // Дренаж результатов фоновой загрузки Mojang client.jar
    bool has_mj_notice = false;
    StatusSeverity mj_sev = StatusSeverity::Info;
    std::string mj_msg;
    std::optional<mmep::net::ManifestFetchResult> ready_manifest;
    std::optional<std::filesystem::path> ready_client_jar;
    std::optional<std::filesystem::path> ready_pa_zip;
    std::uint64_t mojang_target_doc_id = 0;
    {
        std::lock_guard lock(mojang.mutex);
        if (mojang.has_completion_notice) {
            has_mj_notice = true;
            mj_sev = mojang.completion_severity;
            mj_msg = std::move(mojang.completion_message);
            mojang.has_completion_notice = false;
        }
        if (mojang.ready_manifest.has_value()) {
            ready_manifest = std::move(mojang.ready_manifest);
            mojang.ready_manifest.reset();
        }
        if (mojang.ready_client_jar.has_value()) {
            ready_client_jar = std::move(mojang.ready_client_jar);
            mojang_target_doc_id = mojang.target_doc_id;
            mojang.ready_client_jar.reset();
            mojang.target_doc_id = 0;
        }
        if (mojang.ready_programmer_art_zip.has_value()) {
            ready_pa_zip = std::move(mojang.ready_programmer_art_zip);
            mojang.ready_programmer_art_zip.reset();
        }
    }
    if (ready_manifest.has_value()) {
        mojang.manifest_source = ready_manifest->source;
        mojang.manifest_source_note = std::move(ready_manifest->diagnostic_note);
        mojang.all_versions = std::move(ready_manifest->versions);
        if (mojang.selected_version_id.empty()) {
            for (const auto& v : mojang.all_versions) {
                if (v.type == "release") {
                    mojang.selected_version_id = v.id;
                    break;
                }
            }
        }
    }
    if (has_mj_notice) {
        log_status(mj_sev, std::move(mj_msg));
    }
    if (ready_pa_zip.has_value()) {
        if (std::find(discovered_programmer_art_packs.begin(), discovered_programmer_art_packs.end(), *ready_pa_zip) ==
            discovered_programmer_art_packs.end()) {
            discovered_programmer_art_packs.insert(discovered_programmer_art_packs.begin(), *ready_pa_zip);
        }
        programmer_art_path = *ready_pa_zip;
        settings.programmer_art_path = mmep::io::path_to_utf8(*ready_pa_zip);
    }
    if (ready_client_jar.has_value()) {
        if (std::find(discovered_client_jars.begin(), discovered_client_jars.end(), *ready_client_jar) ==
            discovered_client_jars.end()) {
            discovered_client_jars.insert(discovered_client_jars.begin(), *ready_client_jar);
        }
        if (mojang_target_doc_id == 0) {
            // Started outside a world tab -> update global default client.jar
            set_vanilla_jar(*ready_client_jar, true);
        } else if (session != nullptr && active_id == mojang_target_doc_id) {
            set_vanilla_jar(*ready_client_jar, false);
        } else {
            // Route client.jar strictly to the original stashed tab so another world isn't overwritten!
            for (auto& d : open_docs) {
                if (d != nullptr && d->id == mojang_target_doc_id) {
                    d->session_client_jar = *ready_client_jar;
                    WorldAssetBinding b{};
                    if (const auto* existing = find_world_asset_binding(d->world_dir)) {
                        b = *existing;
                    }
                    b.world_path = mmep::io::path_to_utf8(d->world_dir);
                    b.client_jar = mmep::io::path_to_utf8(*ready_client_jar);
                    upsert_world_asset_binding(d->world_dir, b);
                    save_settings();
                    log_status(
                        StatusSeverity::Success,
                        "Подключен client.jar для вкладки \"" + d->display_name + "\": " +
                            format_client_jar_label(*ready_client_jar));
                    break;
                }
            }
        }
    }
}

// ============================================================================
// Сводка карты, метаданные .mmep и история изменений
// ============================================================================

void AppState::refresh_world_summary() {
    if (current_world_dir.empty()) {
        world_summary = mmep::world::WorldSummary{};
        return;
    }
    const std::string active_dim = (session != nullptr) ? session->dimension().id : "minecraft:overworld";
    world_summary = mmep::world::inspect_world_summary(
        current_world_dir, active_dim, world_existing_chunks.size());
}

void AppState::refresh_world_players() {
    if (current_world_dir.empty()) {
        world_players.clear();
        return;
    }
    // Сканируем игроков в выделенном фоновом потоке, чтобы мега-мир на 1000+ игроков
    // никогда не фризил UI при открытии!
    cancel_and_join_player_lookup_worker();
    const std::filesystem::path wdir = current_world_dir;
    const std::uint64_t gen = active_world_gen_.load(std::memory_order_relaxed);
    const bool auto_online = settings.auto_lookup_online_player_names;

    {
        std::lock_guard lock(player_lookup.mutex);
        player_lookup.running = true;
        player_lookup.worker_finished = false;
        player_lookup.cancel_requested.store(false, std::memory_order_relaxed);
        player_lookup.world_gen = gen;
        player_lookup.stage = "Сканирование игроков мира...";
        player_lookup.progress_now = 0;
        player_lookup.progress_total = 0;
        player_lookup.ready_scanned_players.reset();
        player_lookup.trigger_online_lookup_after_scan = false;
    }

    player_lookup_worker_thread_ = std::thread([this, wdir, gen, auto_online]() {
        auto players = mmep::world::scan_world_players(wdir);
        {
            std::lock_guard lock(player_lookup.mutex);
            if (!player_lookup.cancel_requested.load(std::memory_order_relaxed) &&
                gen == active_world_gen_.load(std::memory_order_relaxed)) {
                player_lookup.ready_scanned_players = std::move(players);
                player_lookup.trigger_online_lookup_after_scan = auto_online;
                player_lookup.world_gen = gen;
            }
            player_lookup.running = false;
            player_lookup.worker_finished = true;
            player_lookup.stage.clear();
        }
        wake_ui_loop();
    });
}

void AppState::apply_world_border_to_disk() {
    if (session == nullptr || current_world_dir.empty()) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме Read-Only: запись World Border невозможна.");
        return;
    }
    if (session->is_safe_copy_mode()) {
        world_border_modified = true;
        log_status(
            StatusSeverity::Info,
            "Режим безопасной копии: изменения World Border будут записаны при «Сохранить копию мира...». "
            "Исходный level.dat защищён.");
        return;
    }
    if (session->holds_session_lock()) {
        if (auto lv = session->verify_session_lock(); !lv) {
            log_status(StatusSeverity::Error, "Ошибка проверки session.lock: " + lv.error().message);
            return;
        }
    }
    auto wr = mmep::world::write_world_border(
        current_world_dir, world_border, !session->holds_session_lock());
    if (!wr) {
        log_status(StatusSeverity::Error, "Ошибка записи World Border в level.dat: " + wr.error().message);
        return;
    }
    world_border.present_in_level_dat = true;
    world_border_modified = false;
    record_world_history(
        "Изменение World Border",
        "Центр (" + std::to_string(static_cast<long long>(std::llround(world_border.center_x))) + ", " +
            std::to_string(static_cast<long long>(std::llround(world_border.center_z))) +
            "), размер " + std::to_string(static_cast<long long>(std::llround(world_border.size))));
    log_status(StatusSeverity::Success, "Граница мира (World Border) сохранена в level.dat.");
}

void AppState::teleport_to_player(std::size_t player_index) {
    if (player_index >= world_players.size() || session == nullptr) {
        return;
    }
    const mmep::world::WorldPlayerInfo p = world_players[player_index];
    // Автоматически переключаем измерение, если игрок находится в Nether/End
    if (!p.dimension.empty() && session->dimension().id != p.dimension) {
        for (int i = 0; i < static_cast<int>(dimensions.size()); ++i) {
            if (dimensions[static_cast<std::size_t>(i)].id == p.dimension) {
                if (!switch_dimension(i)) {
                    log_status(
                        StatusSeverity::Warning,
                        "Не удалось переключить измерение на " + p.dimension +
                            " (сначала сохраните правки или закройте несохранённые изменения).");
                    return;
                }
                break;
            }
        }
    }

    const double tx = mmep::world::clamp_to_packed_pos_limit_d(p.x);
    const double ty = p.y + 2.2;
    const double tz = mmep::world::clamp_to_packed_pos_limit_d(p.z);
    camera.set_position(glm::dvec3(tx, ty, tz));
    camera.set_iso_target(glm::dvec3(tx, p.y, tz));
    map_2d_view.center_x = tx;
    map_2d_view.center_z = tz;
    ensure_regions_indexed_around(
        mmep::world::ChunkPos{
            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(tx))),
            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(tz))),
        },
        6);
    cursor_block = mmep::world::BlockPos{
        static_cast<std::int32_t>(std::floor(tx)),
        static_cast<std::int32_t>(std::floor(p.y)),
        static_cast<std::int32_t>(std::floor(tz)),
    };
    camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
    log_status(
        StatusSeverity::Info,
        "Телепорт к игроку " + p.name + " (" +
            std::to_string(static_cast<long long>(std::llround(p.x))) + ", " +
            std::to_string(static_cast<long long>(std::llround(p.y))) + ", " +
            std::to_string(static_cast<long long>(std::llround(p.z))) +
            ", " + p.dimension + ")");
    if (viewport_mode != ViewportMode::Map2D && session != nullptr && stream_auto_follow_camera) {
        start_viewport_mesh_around_camera(false);
    }
}

void AppState::record_world_history(
    std::string action,
    std::string detail,
    std::size_t blocks_changed,
    std::size_t chunks_touched) {
    const std::int64_t now_unix = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    mmep::world::WorldHistoryEntry entry{};
    entry.timestamp_unix = now_unix;
    entry.action = std::move(action);
    entry.detail = std::move(detail);
    if (const auto* layer = edit_layers.active_layer()) {
        entry.layer_name = layer->name;
    }
    entry.blocks_changed = blocks_changed;
    entry.chunks_touched = chunks_touched;
    if (mmep_metadata.created_unix == 0) {
        mmep_metadata.created_unix = now_unix;
    }
    mmep_metadata.updated_unix = now_unix;
    ++mmep_metadata.total_edits;
    mmep_metadata.history.push_back(std::move(entry));
    if (mmep_metadata.history.size() > 200) {
        mmep_metadata.history.erase(mmep_metadata.history.begin());
    }
}

mmep::world::MmepProjectMetadata AppState::build_mmep_metadata_snapshot(
    bool include_edit_layers) const {
    mmep::world::MmepProjectMetadata meta = mmep_metadata;
    if (session == nullptr) {
        return meta;
    }
    const std::int64_t now_unix = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    if (meta.created_unix == 0) {
        meta.created_unix = now_unix;
    }
    meta.updated_unix = now_unix;
    meta.format_version = 2;
    meta.world_path = mmep::io::path_to_utf8(current_world_dir);
    meta.dimension_id = session->dimension().id;
    meta.data_version = session->world_data_version();
    meta.safe_copy_mode = session->is_safe_copy_mode();
    meta.local_mods.clear();
    for (const auto& m : local_mods) {
        meta.local_mods.push_back({mmep::io::path_to_utf8(m.path), m.enabled});
    }
    meta.local_resource_packs.clear();
    for (const auto& rp : local_resource_packs) {
        meta.local_resource_packs.push_back({mmep::io::path_to_utf8(rp.path), rp.enabled});
    }

    // Полный снимок рабочей сессии (.mmep v2)
    meta.has_session_state = true;
    {
        auto& sc = meta.session_camera;
        sc.viewport_mode = static_cast<int>(viewport_mode);
        const glm::dvec3 p = camera.position();
        sc.pos[0] = p.x;
        sc.pos[1] = p.y;
        sc.pos[2] = p.z;
        sc.yaw_deg = camera.yaw_deg();
        sc.pitch_deg = camera.pitch_deg();
        sc.top_down_yaw_deg = camera.top_down_yaw_deg();
        sc.fov_y_deg = camera.fov_y_deg();
        const glm::dvec3 it = camera.iso_target();
        sc.iso_target[0] = it.x;
        sc.iso_target[1] = it.y;
        sc.iso_target[2] = it.z;
        sc.ortho_height = camera.ortho_height();
        sc.camera_speed = camera_speed;
        sc.walk_physics = camera_walk_physics;
        sc.map_center_x = map_2d_view.center_x;
        sc.map_center_z = map_2d_view.center_z;
        sc.map_pixels_per_block = map_2d_view.pixels_per_block;
    }
    {
        auto& sv = meta.session_viewport;
        sv.selection_min = selection_min;
        sv.selection_max = selection_max;
        sv.cursor_block = cursor_block;
        sv.stream_radius_chunks = stream_radius_chunks;
        sv.surface_render_mode = static_cast<int>(surface_render_mode);
        sv.stream_auto_follow_camera = stream_auto_follow_camera;
        sv.active_scene_whole_world = active_scene_whole_world;
        sv.has_loaded_3d_scene = has_loaded_3d_scene;
        sv.was_map_2d_loaded = map_2d_meta.valid;
        sv.show_grid = viewport_show_grid;
        sv.show_selection_box = viewport_show_selection_box;
        sv.enable_fog = viewport_enable_fog;
        sv.enable_distant_lod = settings.enable_distant_lod;
        sv.lod_distance_chunks = settings.lod_distance_chunks;
        sv.include_fluids = mesh_options.include_fluids;
        sv.show_barrier_blocks = mesh_options.show_barrier_blocks;
        sv.hide_plants = mesh_options.hide_plants;
        sv.hide_stone_and_deepslate = mesh_options.hide_stone_and_deepslate;
        sv.surface_margin_below = mesh_options.surface_margin_below;
        sv.only_block_substring = mesh_options.only_block_substring;
        sv.excluded_block_ids.assign(
            mesh_options.excluded_block_ids.begin(),
            mesh_options.excluded_block_ids.end());
    }
    {
        auto& sa = meta.session_assets;
        const auto& effective_jar = !session_client_jar.empty()
            ? session_client_jar
            : asset_profile.vanilla_client_jar;
        sa.vanilla_client_jar = mmep::io::path_to_utf8(effective_jar);
        sa.use_programmer_art = session_use_programmer_art.value_or(use_programmer_art);
        sa.programmer_art_path = mmep::io::path_to_utf8(programmer_art_path);
        sa.global_mods.clear();
        for (const auto& m : asset_profile.mods) {
            sa.global_mods.push_back({mmep::io::path_to_utf8(m.path), m.enabled});
        }
        sa.global_resource_packs.clear();
        for (const auto& rp : asset_profile.resource_packs) {
            sa.global_resource_packs.push_back({mmep::io::path_to_utf8(rp.path), rp.enabled});
        }
    }
    {
        auto& se = meta.session_export;
        se.export_format = static_cast<int>(export_format);
        se.export_preset = static_cast<int>(export_preset);
        se.glb_scale = glb_options.scale;
        se.glb_gutter_px = glb_options.atlas_gutter_px;
        se.glb_embed_textures = glb_options.embed_textures;
        se.glb_double_sided = glb_options.double_sided_transparent;
        se.glb_split_mode = static_cast<int>(glb_options.split_mode);
        se.glb_texture_mode = static_cast<int>(glb_options.texture_mode);
        se.glb_rotate_y_turns = glb_options.rotate_y_turns;
        se.glb_up_axis_z = glb_options.up_axis_z;
        se.obj_scale = obj_options.scale;
        se.obj_export_textures = obj_options.export_textures;
        se.obj_flip_v = obj_options.flip_v;
        se.obj_split_groups = obj_options.split_groups_by_material;
        se.obj_split_mode = static_cast<int>(obj_options.split_mode);
        se.obj_texture_mode = static_cast<int>(obj_options.texture_mode);
        se.obj_atlas_gutter_px = obj_options.atlas_gutter_px;
        se.obj_rotate_y_turns = obj_options.rotate_y_turns;
        se.obj_up_axis_z = obj_options.up_axis_z;
        se.schem_vanilla_only = schem_options.vanilla_only;
        se.schem_include_be = schem_options.include_block_entities;
        se.schem_name = schem_options.schematic_name;
        se.hd_width = hd_screenshot.width;
        se.hd_height = hd_screenshot.height;
        se.hd_camera_mode = static_cast<int>(hd_screenshot.camera_mode);
        se.hd_target_bounds = static_cast<int>(hd_screenshot.target_bounds);
        se.hd_quarter_turn = hd_screenshot.ind_quarter_turn;
        se.hd_transparent_bg = hd_screenshot.transparent_bg;
    }

    // Сохраняем слои правок пользователя (с палитрой BlockState, до 500k блоков на слой)
    meta.active_edit_layer_id = edit_layers.active_layer_id();
    meta.edit_layers.clear();
    if (include_edit_layers) {
        const auto& interner = session->block_interner();
        constexpr std::size_t kMaxSavedDeltasPerLayer = 500'000ULL;
        for (const auto& layer : edit_layers.layers()) {
            mmep::world::MmepSavedEditLayer sl{};
            sl.id = layer.id;
            sl.name = layer.name;
            sl.visible = layer.visible;
            sl.locked = layer.locked;
            sl.has_clip_box = layer.has_clip_box;
            sl.clip_min = layer.clip_min;
            sl.clip_max = layer.clip_max;

            std::unordered_map<mmep::world::RuntimeStateId, std::uint32_t> sid_to_idx;
            auto get_pal_idx = [&](mmep::world::RuntimeStateId sid) -> std::uint32_t {
                if (auto it = sid_to_idx.find(sid); it != sid_to_idx.end()) {
                    return it->second;
                }
                const auto idx = static_cast<std::uint32_t>(sl.state_palette.size());
                sl.state_palette.push_back(interner.get(sid).canonical_key());
                sid_to_idx.emplace(sid, idx);
                return idx;
            };

            sl.deltas.reserve(std::min<std::size_t>(layer.delta_count(), kMaxSavedDeltasPerLayer));
            for (const auto& [cp, cmap] : layer.chunk_deltas) {
                for (const auto& [packed, delta] : cmap) {
                    if (sl.deltas.size() >= kMaxSavedDeltasPerLayer) {
                        break;
                    }
                    const mmep::world::BlockPos bp = mmep::world::unpack_layer_local_pos(cp, packed);
                    sl.deltas.push_back(mmep::world::MmepSavedLayerDelta{
                        bp.x, bp.y, bp.z,
                        get_pal_idx(delta.base_state),
                        get_pal_idx(delta.layer_state),
                    });
                }
                if (sl.deltas.size() >= kMaxSavedDeltasPerLayer) {
                    break;
                }
            }
            meta.edit_layers.push_back(std::move(sl));
        }
    }
    return meta;
}

void AppState::save_mmep_project(const std::filesystem::path& mmep_path) {
    if (session == nullptr || mmep_path.empty()) {
        return;
    }
    record_world_history("Сохранение сессии .mmep", mmep::io::path_to_utf8(mmep_path.filename()));
    mmep_metadata = build_mmep_metadata_snapshot(true);

    auto res = mmep::world::save_mmep_project_file(mmep_path, mmep_metadata);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка записи .mmep: " + res.error().message);
        close_tab_after_mmep_save = false;
        exit_after_mmep_save = false;
        return;
    }
    session_modified = false;
    last_autosaved_session_revision = session_state_revision;
    log_status(
        StatusSeverity::Success,
        "Полная сессия проекта сохранена: " + mmep::io::path_to_utf8(mmep_path) +
            " (слоёв: " + std::to_string(mmep_metadata.edit_layers.size()) + ")");

    if (close_tab_after_mmep_save) {
        close_tab_after_mmep_save = false;
        int idx = find_doc_index_by_id(pending_close_doc_id);
        if (idx < 0) {
            idx = (pending_close_doc_idx >= 0) ? pending_close_doc_idx : active_doc_idx;
        }
        pending_close_doc_idx = -1;
        pending_close_doc_id = 0;
        if (idx == active_doc_idx && idx >= 0 && idx < static_cast<int>(open_docs.size())) {
            close_doc_tab(idx);
        }
    }
    if (exit_after_mmep_save) {
        exit_after_mmep_save = false;
        force_exit_confirmed = true;
        SDL_Event qe{};
        qe.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&qe);
    }
}

void AppState::apply_mmep_session_state(
    const mmep::world::MmepProjectMetadata& loaded,
    bool restore_assets,
    bool restore_edit_layers) {
    mmep_metadata = loaded;

    std::error_code ec;
    bool need_vfs_rebuild = false;

    // 1. Восстанавливаем ассеты СТРОГО в контексте вкладки (session_client_jar / local_mods / local_resource_packs),
    // НЕ перезаписывая глобальный asset_profile и settings.default_vanilla_client_jar других вкладок!
    if (restore_assets) {
        auto has_path_in = [](const std::vector<mmep::assets::SourceDescriptor>& vec,
                              const std::filesystem::path& p) -> bool {
            for (const auto& d : vec) {
                if (d.path == p) return true;
            }
            return false;
        };

        if (loaded.has_session_state) {
            const auto& sa = loaded.session_assets;
            if (!sa.vanilla_client_jar.empty()) {
                const auto jp = mmep::io::path_from_utf8(sa.vanilla_client_jar);
                if (std::filesystem::is_regular_file(jp, ec) && !ec && jp != asset_profile.vanilla_client_jar) {
                    session_client_jar = jp;
                    need_vfs_rebuild = true;
                }
            }
            if (!sa.programmer_art_path.empty() && programmer_art_path.empty()) {
                const auto pap = mmep::io::path_from_utf8(sa.programmer_art_path);
                if (std::filesystem::is_regular_file(pap, ec) && !ec) {
                    programmer_art_path = pap;
                }
            }
            if (programmer_art_path.empty() && !discovered_programmer_art_packs.empty()) {
                programmer_art_path = discovered_programmer_art_packs.front();
            }
            const bool next_pa = sa.use_programmer_art && !programmer_art_path.empty();
            if (next_pa != use_programmer_art) {
                session_use_programmer_art = next_pa;
                need_vfs_rebuild = true;
            }
        }

        if (!local_mods.empty() || !local_resource_packs.empty()) {
            need_vfs_rebuild = true;
        }
        local_mods.clear();
        local_resource_packs.clear();
        auto add_local_mod = [&](const std::string& pstr, bool enabled) {
            const auto p = mmep::io::path_from_utf8(pstr);
            if (!p.empty() && std::filesystem::exists(p, ec) && !ec && !has_path_in(local_mods, p)) {
                mmep::assets::SourceDescriptor d{};
                const std::string fname = mmep::io::path_to_utf8(p.filename());
                d.id = make_unique_source_id(local_mods, "lmod", fname);
                d.display_name = fname;
                d.layer = mmep::assets::SourceLayer::Mod;
                d.path = p;
                d.enabled = enabled;
                local_mods.push_back(std::move(d));
                need_vfs_rebuild = true;
            }
        };
        auto add_local_rp = [&](const std::string& pstr, bool enabled) {
            const auto p = mmep::io::path_from_utf8(pstr);
            if (!p.empty() && std::filesystem::exists(p, ec) && !ec && !has_path_in(local_resource_packs, p)) {
                mmep::assets::SourceDescriptor d{};
                const std::string fname = mmep::io::path_to_utf8(p.filename());
                d.id = make_unique_source_id(local_resource_packs, "lrp", fname);
                d.display_name = fname;
                d.layer = mmep::assets::SourceLayer::ResourcePack;
                d.path = p;
                d.enabled = enabled;
                local_resource_packs.push_back(std::move(d));
                need_vfs_rebuild = true;
            }
        };
        for (const auto& m : loaded.local_mods) {
            add_local_mod(m.path, m.enabled);
        }
        for (const auto& rp : loaded.local_resource_packs) {
            add_local_rp(rp.path, rp.enabled);
        }
        if (loaded.has_session_state) {
            for (const auto& m : loaded.session_assets.global_mods) {
                const auto p = mmep::io::path_from_utf8(m.path);
                if (m.enabled && !has_path_in(asset_profile.mods, p)) {
                    add_local_mod(m.path, true);
                }
            }
            for (const auto& rp : loaded.session_assets.global_resource_packs) {
                const auto p = mmep::io::path_from_utf8(rp.path);
                if (rp.enabled && !has_path_in(asset_profile.resource_packs, p)) {
                    add_local_rp(rp.path, true);
                }
            }
        }
        if (need_vfs_rebuild) {
            rebuild_vfs();
        }
    }

    // 2. Восстанавливаем камеру, выделение, фильтры 3D, настройки экспорта и слои правок
    if (loaded.has_session_state) {
        const auto& sc = loaded.session_camera;
        const int vm = std::clamp(sc.viewport_mode, 0, 3);
        viewport_mode = static_cast<ViewportMode>(vm);
        switch (viewport_mode) {
            case ViewportMode::Map2D:
            case ViewportMode::Perspective3D:
                camera.set_mode_raw(mmep::render::CameraMode::Perspective);
                break;
            case ViewportMode::TopDownOrtho3D:
                camera.set_mode_raw(mmep::render::CameraMode::TopDownOrtho);
                break;
            case ViewportMode::IsometricIndev:
                camera.set_mode_raw(mmep::render::CameraMode::IsometricOrtho);
                break;
        }
        camera.set_position(glm::dvec3(sc.pos[0], sc.pos[1], sc.pos[2]));
        camera.set_iso_target(glm::dvec3(sc.iso_target[0], sc.iso_target[1], sc.iso_target[2]));
        camera.set_yaw_pitch_deg(sc.yaw_deg, sc.pitch_deg);
        camera.set_top_down_yaw_deg(sc.top_down_yaw_deg);
        camera.set_fov_y_deg(sc.fov_y_deg);
        camera.set_ortho_height(sc.ortho_height);
        camera_speed = std::clamp(sc.camera_speed, 0.5f, 50000.0f);
        camera_walk_physics = sc.walk_physics;
        map_2d_view.center_x = sc.map_center_x;
        map_2d_view.center_z = sc.map_center_z;
        map_2d_view.pixels_per_block = std::clamp(sc.map_pixels_per_block, 0.015, 32.0);

        const auto& sv = loaded.session_viewport;
        selection_min = sv.selection_min;
        selection_max = sv.selection_max;
        cursor_block = sv.cursor_block;
        stream_radius_chunks = std::clamp(sv.stream_radius_chunks, 4, 128);
        surface_render_mode = static_cast<SurfaceRenderMode>(std::clamp(sv.surface_render_mode, 0, 2));
        stream_auto_follow_camera = sv.stream_auto_follow_camera;
        active_scene_whole_world = sv.active_scene_whole_world;
        viewport_show_grid = sv.show_grid;
        viewport_show_selection_box = sv.show_selection_box;
        viewport_enable_fog = sv.enable_fog;
        mesh_options.include_fluids = sv.include_fluids;
        mesh_options.show_barrier_blocks = sv.show_barrier_blocks;
        mesh_options.hide_plants = sv.hide_plants;
        mesh_options.hide_stone_and_deepslate = sv.hide_stone_and_deepslate;
        mesh_options.surface_margin_below = std::clamp(sv.surface_margin_below, 2, 384);
        mesh_options.only_block_substring = sv.only_block_substring;
        mesh_options.excluded_block_ids.clear();
        for (const auto& bid : sv.excluded_block_ids) {
            mesh_options.excluded_block_ids.insert(bid);
        }

        const auto& se = loaded.session_export;
        export_format = static_cast<ExportFormat>(std::clamp(se.export_format, 0, 2));
        export_preset = static_cast<ExportPreset>(std::clamp(se.export_preset, 0, 3));
        glb_options.scale = std::isfinite(se.glb_scale) ? std::clamp(se.glb_scale, 0.001f, 100.0f) : 1.0f;
        glb_options.atlas_gutter_px = std::clamp(se.glb_gutter_px, 0, 8);
        glb_options.embed_textures = se.glb_embed_textures;
        glb_options.double_sided_transparent = se.glb_double_sided;
        glb_options.split_mode = static_cast<mmep::exporter::GeometrySplitMode>(std::clamp(se.glb_split_mode, 0, 2));
        glb_options.texture_mode = static_cast<mmep::exporter::TextureExportMode>(std::clamp(se.glb_texture_mode, 0, 2));
        glb_options.rotate_y_turns = ((se.glb_rotate_y_turns % 4) + 4) % 4;
        glb_options.up_axis_z = se.glb_up_axis_z;
        obj_options.scale = std::isfinite(se.obj_scale) ? std::clamp(se.obj_scale, 0.001f, 100.0f) : 1.0f;
        obj_options.flip_v = se.obj_flip_v;
        obj_options.split_mode = static_cast<mmep::exporter::GeometrySplitMode>(std::clamp(se.obj_split_mode, 0, 2));
        obj_options.texture_mode = static_cast<mmep::exporter::TextureExportMode>(std::clamp(se.obj_texture_mode, 0, 2));
        obj_options.export_textures = (obj_options.texture_mode != mmep::exporter::TextureExportMode::SolidColors);
        obj_options.split_groups_by_material =
            (obj_options.split_mode == mmep::exporter::GeometrySplitMode::SplitByMaterial);
        obj_options.atlas_gutter_px = std::clamp(se.obj_atlas_gutter_px, 0, 8);
        obj_options.rotate_y_turns = ((se.obj_rotate_y_turns % 4) + 4) % 4;
        obj_options.up_axis_z = se.obj_up_axis_z;
        schem_options.vanilla_only = se.schem_vanilla_only;
        schem_options.include_block_entities = se.schem_include_be;
        schem_options.schematic_name = se.schem_name;
        hd_screenshot.width = std::clamp(se.hd_width, 64U, 8192U);
        hd_screenshot.height = std::clamp(se.hd_height, 64U, 8192U);
        hd_screenshot.camera_mode = static_cast<HdScreenshotCameraMode>(std::clamp(se.hd_camera_mode, 0, 2));
        hd_screenshot.target_bounds = static_cast<HdScreenshotTargetBounds>(std::clamp(se.hd_target_bounds, 0, 1));
        hd_screenshot.ind_quarter_turn = std::clamp(se.hd_quarter_turn, 0, 3);
        hd_screenshot.transparent_bg = se.hd_transparent_bg;

        if (restore_edit_layers && session != nullptr && !loaded.edit_layers.empty()) {
            edit_layers.clear();
            auto& interner = session->block_interner();
            const bool can_write = !session->is_read_only();
            if (can_write) {
                session->begin_transaction("Восстановление слоёв из .mmep");
            }
            for (const auto& sl : loaded.edit_layers) {
                std::vector<mmep::world::RuntimeStateId> pal_ids;
                pal_ids.reserve(sl.state_palette.size());
                for (const auto& key : sl.state_palette) {
                    pal_ids.push_back(interner.intern(mmep::world::BlockState::from_canonical_key(key)));
                }
                mmep::world::EditLayer layer{};
                layer.id = sl.id;
                layer.name = sl.name;
                layer.visible = sl.visible;
                layer.locked = sl.locked;
                layer.has_clip_box = sl.has_clip_box;
                layer.clip_min = sl.clip_min;
                layer.clip_max = sl.clip_max;
                for (const auto& d : sl.deltas) {
                    if (d.base_idx >= pal_ids.size() || d.layer_idx >= pal_ids.size()) {
                        continue;
                    }
                    const mmep::world::BlockPos bp{d.x, d.y, d.z};
                    const mmep::world::ChunkPos cp{
                        mmep::world::block_to_chunk(bp.x),
                        mmep::world::block_to_chunk(bp.z),
                    };
                    const std::uint32_t pk = mmep::world::pack_layer_local_pos(
                        mmep::world::block_local_in_section(bp.x), bp.y, mmep::world::block_local_in_section(bp.z));
                    layer.chunk_deltas[cp][pk] = mmep::world::BlockLayerDelta{
                        pal_ids[d.base_idx], pal_ids[d.layer_idx]};
                    ++layer.total_delta_count;
                    if (can_write && layer.visible) {
                        (void)session->set_block(bp, pal_ids[d.layer_idx]);
                    }
                }
                edit_layers.restore_layer(std::move(layer), sl.id == loaded.active_edit_layer_id);
            }
            if (can_write) {
                session->commit_transaction();
            }
            edit_layers.set_active_layer(loaded.active_edit_layer_id);
        }

        if (session != nullptr && !world_existing_chunks.empty()) {
            clear_ram_mesh_cache();
            const bool want_3d_now = (sv.has_loaded_3d_scene && viewport_mode != ViewportMode::Map2D);
            if (want_3d_now) {
                map_2d_dirty_needs_refresh = true;
                if (sv.active_scene_whole_world) {
                    start_viewport_mesh_whole_world_surface();
                } else {
                    start_viewport_mesh_around_camera(false);
                }
            } else if (sv.was_map_2d_loaded || viewport_mode == ViewportMode::Map2D) {
                start_map_2d_job();
            }
        }
    }
}

void AppState::load_mmep_project(const std::filesystem::path& mmep_path) {
    auto res = mmep::world::load_mmep_project_file(mmep_path);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка чтения .mmep: " + res.error().message);
        return;
    }
    const auto loaded = std::move(res.value());
    if (!loaded.world_path.empty()) {
        const auto wpath = mmep::io::path_from_utf8(loaded.world_path);
        std::error_code ec;
        if (std::filesystem::is_directory(wpath, ec) && !ec) {
            if (!open_world(wpath, loaded.dimension_id)) {
                return;
            }
        }
    }
    apply_mmep_session_state(loaded, true, true);

    log_status(
        StatusSeverity::Success,
        std::string(loaded.has_session_state ? "Полная сессия .mmep восстановлена ("
                                             : "Проект .mmep загружен (") +
            "записей истории: " + std::to_string(mmep_metadata.history.size()) +
            ", слоёв: " + std::to_string(edit_layers.layers().size()) + ")");
}

// ============================================================================
// Встроенная командная строка во вьюпорте (/help, /tp, /gm, /load)
// ============================================================================

void AppState::execute_console_command(std::string_view raw_cmd) {
    std::string line(raw_cmd);
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
        line.erase(line.begin());
    }
    while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) {
        line.pop_back();
    }
    if (line.empty()) {
        return;
    }

    auto push_out = [&](std::string msg) {
        command_bar_output.push_back(std::move(msg));
        while (command_bar_output.size() > 8) {
            command_bar_output.pop_front();
        }
    };

    if (line.front() == '/') {
        line.erase(line.begin());
    }
    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;
    std::transform(cmd.begin(), cmd.end(), cmd.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });

    if (cmd == "help" || cmd == "?") {
        push_out("Команды MMEP:");
        push_out("  /tp <x> <y> <z>     — телепорт камеры (учёт ±30M и ±33.5M лимитов MC)");
        push_out("  /tp <x> <z>         — телепорт на поверхность в точке (X, Z)");
        push_out("  /tp spawn | @p | <игрок> — к спавну или к игроку мира");
        push_out("  /border             — показать параметры World Border");
        push_out("  /gm <fly|walk|1|0>  — переключить полёт или ходьбу с физикой");
        push_out("  /load               — загрузить 3D-область вокруг текущей камеры");
        return;
    }

    if (cmd == "border" || cmd == "worldborder") {
        double new_sz = 0.0;
        if (iss >> new_sz && new_sz >= 1.0) {
            world_border.size = std::clamp(new_sz, 1.0, mmep::world::kMinecraftWorldBorderDefaultSize);
            world_border_modified = true;
            mark_session_modified();
            push_out("World Border изменён (в памяти): размер " +
                     std::to_string(static_cast<long long>(std::llround(world_border.size))) +
                     " бл. Сохраните в панели «Границы мира» или level.dat.");
            return;
        }
        push_out("World Border: центр (" +
                 std::to_string(static_cast<long long>(std::llround(world_border.center_x))) + ", " +
                 std::to_string(static_cast<long long>(std::llround(world_border.center_z))) +
                 "), размер " + std::to_string(static_cast<long long>(std::llround(world_border.size))) +
                 " бл. (границы X:[" +
                 std::to_string(static_cast<long long>(std::llround(world_border.min_x()))) + ".." +
                 std::to_string(static_cast<long long>(std::llround(world_border.max_x()))) + "])");
        return;
    }

    if (cmd == "tp" || cmd == "teleport") {
        std::string arg1;
        if (!(iss >> arg1)) {
            push_out("Использование: /tp <x> <y> <z> | /tp <x> <z> | /tp spawn | /tp @p | /tp <игрок>");
            return;
        }
        std::string low1 = arg1;
        std::transform(low1.begin(), low1.end(), low1.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (low1 == "spawn") {
            if (!world_spawn.has_value()) {
                push_out("Точка спавна не найдена в level.dat.");
                return;
            }
            const glm::dvec3 p(
                static_cast<double>(world_spawn->x) + 0.5,
                static_cast<double>(world_spawn->y) + 2.0,
                static_cast<double>(world_spawn->z) + 0.5);
            camera.set_position(p);
            camera.set_iso_target(glm::dvec3(
                static_cast<double>(world_spawn->x) + 0.5,
                static_cast<double>(world_spawn->y),
                static_cast<double>(world_spawn->z) + 0.5));
            map_2d_view.center_x = p.x;
            map_2d_view.center_z = p.z;
            cursor_block = *world_spawn;
            camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
            push_out("Телепорт на спавн: (" + std::to_string(world_spawn->x) + ", " +
                     std::to_string(world_spawn->y) + ", " + std::to_string(world_spawn->z) + ")");
            log_status(StatusSeverity::Info, "Телепорт на спавн выполнен.");
            return;
        }
        if (low1 == "@p") {
            if (world_players.empty()) {
                push_out("Игроки в мире не найдены (нет level.dat/Player и playerdata/*.dat).");
                return;
            }
            teleport_to_player(0);
            push_out("Телепорт к игроку: " + world_players[0].name);
            return;
        }
        // Проверяем совпадение с именем или UI-меткой игрока (без учёта регистра, точное или префиксное)
        if (!world_players.empty() && !(arg1[0] == '-' || (arg1[0] >= '0' && arg1[0] <= '9') || arg1[0] == '+')) {
            int match_idx = -1;
            for (std::size_t pi = 0; pi < world_players.size(); ++pi) {
                auto to_low = [](std::string s) {
                    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
                        return static_cast<char>(std::tolower(c));
                    });
                    return s;
                };
                const std::string pn = to_low(world_players[pi].name);
                const std::string pd = to_low(world_players[pi].display_name());
                if (pn == low1 || pd == low1) {
                    match_idx = static_cast<int>(pi);
                    break;
                }
                if (match_idx < 0 && (pn.starts_with(low1) || pd.starts_with(low1))) {
                    match_idx = static_cast<int>(pi);
                }
            }
            if (match_idx >= 0) {
                teleport_to_player(static_cast<std::size_t>(match_idx));
                push_out("Телепорт к игроку: " + world_players[static_cast<std::size_t>(match_idx)].display_name());
                return;
            }
        }

        try {
            const double a = std::stod(arg1);
            double b = 0.0;
            double c = 0.0;
            if (!(iss >> b)) {
                push_out("Недостаточно координат. Пример: /tp 120 72 -45 или /tp 120 -45 или /tp @p");
                return;
            }
            double tx = a;
            double ty = 72.0;
            double tz = b;
            if (iss >> c) {
                ty = b;
                tz = c;
            } else {
                const auto sy = probe_surface_y_at(
                    static_cast<std::int32_t>(std::floor(mmep::world::clamp_to_packed_pos_limit_d(tx))),
                    static_cast<std::int32_t>(std::floor(mmep::world::clamp_to_packed_pos_limit_d(tz))));
                ty = sy.has_value() ? static_cast<double>(*sy + 3) : static_cast<double>(world_bounds_max_y);
            }

            // Проверка всех 3 уровней координатных лимитов Minecraft (±29,999,984 / ±30,000,000 / ±33,554,432)
            const auto tier = mmep::world::classify_coordinate_xz(
                tx, tz, world_border.center_x, world_border.center_z, world_border.size);
            if (tier == mmep::world::CoordinateTier::BeyondPackedPosLimit) {
                tx = mmep::world::clamp_to_packed_pos_limit_d(tx);
                tz = mmep::world::clamp_to_packed_pos_limit_d(tz);
                push_out("Предупреждение: координаты ограничены аппаратным 26-бит пределом MC (±33,554,432).");
            } else if (tier == mmep::world::CoordinateTier::BeyondHardBuildLimit) {
                push_out("Примечание: точка за жёстким пределом строительства Minecraft (±30,000,000) — только просмотр.");
            } else if (tier == mmep::world::CoordinateTier::OutsideBorderWithinBuild) {
                push_out("Примечание: точка находится за активной границей World Border.");
            }

            camera.set_position(glm::dvec3(tx, ty, tz));
            camera.set_iso_target(glm::dvec3(tx, ty - 2.0, tz));
            map_2d_view.center_x = tx;
            map_2d_view.center_z = tz;
            ensure_regions_indexed_around(
                mmep::world::ChunkPos{
                    mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(tx))),
                    mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(tz))),
                },
                6);
            cursor_block = mmep::world::BlockPos{
                static_cast<std::int32_t>(std::floor(tx)),
                static_cast<std::int32_t>(std::floor(ty)),
                static_cast<std::int32_t>(std::floor(tz)),
            };
            camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
            push_out("Телепорт: (" + std::to_string(static_cast<long long>(std::llround(tx))) + ", " +
                     std::to_string(static_cast<long long>(std::llround(ty))) + ", " +
                     std::to_string(static_cast<long long>(std::llround(tz))) + ")");
            if (viewport_mode != ViewportMode::Map2D && session != nullptr && stream_auto_follow_camera) {
                start_viewport_mesh_around_camera(false);
            }
        } catch (...) {
            push_out("Некорректные координаты или игрок не найден. Пример: /tp 0 80 0 или /tp @p");
        }
        return;
    }

    if (cmd == "gm" || cmd == "gamemode") {
        std::string mode_arg;
        if (!(iss >> mode_arg)) {
            camera_walk_physics = !camera_walk_physics;
            push_out(std::string("Режим камеры: ") + (camera_walk_physics ? "Ходьба (физика)" : "Свободный полёт"));
            return;
        }
        std::transform(mode_arg.begin(), mode_arg.end(), mode_arg.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (mode_arg == "0" || mode_arg == "s" || mode_arg == "survival" || mode_arg == "walk") {
            camera_walk_physics = true;
            camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
            if (viewport_mode != ViewportMode::Perspective3D) {
                set_viewport_mode(ViewportMode::Perspective3D);
            }
            push_out("Режим: Ходьба с физикой (Survival).");
        } else if (mode_arg == "1" || mode_arg == "c" || mode_arg == "creative" ||
                   mode_arg == "3" || mode_arg == "sp" || mode_arg == "spectator" || mode_arg == "fly") {
            camera_walk_physics = false;
            camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
            push_out("Режим: Свободный полёт (Creative / Spectator).");
        } else {
            push_out("Неизвестный режим. Используйте: /gm fly | /gm walk | /gm 1 | /gm 0 | /gm 3");
        }
        return;
    }

    if (cmd == "load" || cmd == "stream") {
        if (session == nullptr) {
            push_out("Сначала откройте мир.");
            return;
        }
        if (viewport_mode == ViewportMode::Map2D) {
            set_viewport_mode(ViewportMode::Perspective3D);
        }
        start_viewport_mesh_around_camera(false);
        push_out("Запущена 3D-прогрузка вокруг камеры.");
        return;
    }

    push_out("Неизвестная команда: /" + cmd + ". Введите /help для списка команд.");
}


} // namespace mmep::desktop
