// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_logging.hpp"
#include "app_state.hpp"

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"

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

namespace {

void wake_ui_loop() {
    SDL_Event wake{};
    wake.type = SDL_EVENT_USER;
    SDL_PushEvent(&wake);
}

std::string get_env_str(const char* name) {
#ifdef _MSC_VER
    char* buf = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&buf, &len, name) == 0 && buf != nullptr) {
        std::string val(buf);
        std::free(buf);
        return val;
    }
    return {};
#else
    const char* v = std::getenv(name);
    return (v != nullptr) ? std::string(v) : std::string{};
#endif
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
    bool* was_clamped = nullptr) noexcept {
    const std::int32_t min_y = session.min_valid_y();
    const std::int32_t max_y = session.max_valid_y();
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

struct SpawnProbeResult {
    std::optional<mmep::world::BlockPos> pos;
    bool applies_to_dimension = false;
};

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

std::vector<mmep::world::ChunkPos> scan_existing_chunks_in_region_dir(
    const std::filesystem::path& region_dir) {
    std::vector<mmep::world::ChunkPos> chunks;
    std::error_code ec;
    if (!std::filesystem::is_directory(region_dir, ec) || ec) {
        return chunks;
    }

    for (const auto& entry : std::filesystem::directory_iterator(region_dir, ec)) {
        if (ec) {
            break;
        }
        if (!entry.is_regular_file(ec) || ec) {
            continue;
        }
        const auto rpos = mmep::world::parse_region_filename(entry.path());
        if (!rpos.has_value()) {
            continue;
        }
        auto keys = mmep::world::list_region_chunks(entry.path());
        if (!keys) {
            continue;
        }
        chunks.reserve(chunks.size() + keys.value().size());
        for (const auto& k : keys.value()) {
            chunks.push_back(mmep::world::ChunkPos{
                rpos->x * 32 + k.local_x,
                rpos->z * 32 + k.local_z,
            });
        }
    }

    std::sort(chunks.begin(), chunks.end());
    chunks.erase(std::unique(chunks.begin(), chunks.end()), chunks.end());
    return chunks;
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
    auto chunk_res = session.get_chunk(cpos);
    if (!chunk_res || chunk_res.value() == nullptr) {
        return false;
    }

    const auto& interner = session.block_interner();
    bool found_any = false;

    for (const auto& [sec_y, sec] : chunk_res.value()->sections) {
        if (!sec || !sec->has_block_states()) {
            continue;
        }
        const std::int32_t base_y = static_cast<std::int32_t>(sec_y) * 16;
        if (nether_mode && base_y > 126) {
            continue;
        }
        const int max_ly = (nether_mode && base_y + 15 > 126) ? (126 - base_y) : 15;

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
    std::size_t max_chunks = 256) {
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

            auto chunk_res = session.get_chunk(mmep::world::ChunkPos{cx, cz});
            if (!chunk_res || chunk_res.value() == nullptr) {
                continue;
            }
            for (const auto& [sec_y, sec] : chunk_res.value()->sections) {
                if (!sec || !sec->has_block_states()) {
                    continue;
                }
                const std::int32_t base_y = static_cast<std::int32_t>(sec_y) * 16;
                if (nether_mode && base_y > 126) {
                    continue;
                }
                const int max_ly = (nether_mode && base_y + 15 > 126) ? (126 - base_y) : 15;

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
    auto chunk_res = session.get_chunk(cpos);
    if (!chunk_res || chunk_res.value() == nullptr) {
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

} // namespace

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
    const std::int64_t lx = static_cast<std::int64_t>(world_x) - static_cast<std::int64_t>(origin_block_x());
    const std::int64_t lz = static_cast<std::int64_t>(world_z) - static_cast<std::int64_t>(origin_block_z());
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

    const std::int64_t ox = origin_block_x();
    const std::int64_t oz = origin_block_z();
    const std::int64_t lx0 = std::clamp<std::int64_t>(static_cast<std::int64_t>(std::min(min_x, max_x)) - ox, 0, width - 1);
    const std::int64_t lx1 = std::clamp<std::int64_t>(static_cast<std::int64_t>(std::max(min_x, max_x)) - ox, 0, width - 1);
    const std::int64_t lz0 = std::clamp<std::int64_t>(static_cast<std::int64_t>(std::min(min_z, max_z)) - oz, 0, height - 1);
    const std::int64_t lz1 = std::clamp<std::int64_t>(static_cast<std::int64_t>(std::max(min_z, max_z)) - oz, 0, height - 1);

    if (static_cast<std::int64_t>(std::max(min_x, max_x)) < ox ||
        static_cast<std::int64_t>(std::min(min_x, max_x)) >= ox + width ||
        static_cast<std::int64_t>(std::max(min_z, max_z)) < oz ||
        static_cast<std::int64_t>(std::min(min_z, max_z)) >= oz + height ||
        lx0 > lx1 || lz0 > lz1) {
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
    settings = load_user_settings();
    apply_export_preset(ExportPreset::BlenderGlb);
    apply_settings_to_runtime();
    vfs_block_ids = default_fallback_block_ids();
    discovered_client_jars = discover_local_client_jars();
    refresh_local_instances();

    // Автоматически восстанавливаем сохранённый client.jar и (при включённой опции) стек модов/ресурспаков
    bool need_initial_vfs = false;
    if (!settings.default_vanilla_client_jar.empty()) {
        std::error_code ec;
        const auto jar_p = mmep::io::path_from_utf8(settings.default_vanilla_client_jar);
        if (std::filesystem::is_regular_file(jar_p, ec) && !ec) {
            asset_profile.vanilla_client_jar = jar_p;
            need_initial_vfs = true;
        }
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
    if (!asset_profile.vanilla_client_jar.empty()) {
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
    request_swapchain_sync = true;
    const float min_spd = std::clamp(settings.camera_speed_min, 0.5f, 50.0f);
    const float max_spd = std::clamp(settings.camera_speed_max, std::max(min_spd + 1.0f, 50.0f), 5000.0f);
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
        ? mmep::world::WorldCopyMode::HardlinkOrReflink
        : mmep::world::WorldCopyMode::FullCopy;

    if (session != nullptr && !is_job_running()) {
        session->set_max_cache_bytes(cache_bytes);
        session->set_max_undo_bytes(undo_bytes);
        session->set_world_copy_mode(copy_mode);
        session->set_incremental_autosave(settings.incremental_autosave);
        session->set_reuse_existing_region_backup(settings.reuse_existing_region_backup);
        if (!session->is_read_only()) {
            session->set_safe_copy_mode(settings.safe_world_copy_mode);
        }
    }

    autosave_enabled = settings.autosave_enabled;
    autosave_interval_sec = std::clamp(settings.autosave_interval_min, 1, 60) * 60;
    autosave_max_versions = std::clamp(settings.autosave_max_versions, 1, 20);
    autosave_write_directly_to_world = settings.autosave_write_directly;

    spdlog::set_level(settings.verbose_debug_logs ? spdlog::level::debug : spdlog::level::info);
}

void AppState::save_settings() {
    settings.theme = theme;
    settings.accent = accent;
    settings.ui_rounding = ui_rounding;
    settings.default_stream_radius = stream_radius_chunks;
    settings.max_gpu_vram_mb = static_cast<int>(stream_max_gpu_mb);
    settings.auto_cull_caves = stream_cull_caves_auto;
    settings.colorize_without_client_jar = mesh_options.colorize_missing_blocks;
    settings.autosave_enabled = autosave_enabled;
    settings.autosave_interval_min = std::max(1, autosave_interval_sec / 60);
    settings.autosave_max_versions = autosave_max_versions;
    settings.autosave_write_directly = autosave_write_directly_to_world;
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
    start_map_2d_job();
    if (viewport_mode != ViewportMode::Map2D && has_loaded_3d_scene) {
        if (active_scene_whole_world) {
            start_viewport_mesh_whole_world_surface();
        } else if (active_scene_clip_xz) {
            start_viewport_mesh_job_for_bounds(active_scene_clip_lo, active_scene_clip_hi);
        } else {
            start_viewport_mesh_around_camera(false);
        }
    }
}

AppState::~AppState() {
    cancel_and_join_map_worker();
    cancel_and_join_worker();
    if (modrinth_worker_thread_.joinable()) {
        modrinth_worker_thread_.join();
    }
    if (mojang_worker_thread_.joinable()) {
        mojang_worker_thread_.join();
    }
}

void AppState::log_status(StatusSeverity severity, std::string message) {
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

const StatusEntry* AppState::latest_status() const noexcept {
    if (status_log.empty()) {
        return nullptr;
    }
    return &status_log.back();
}

void AppState::refresh_local_instances() {
    local_instances = mmep::assets::discover_local_instances();
    if (selected_instance_idx >= static_cast<int>(local_instances.size())) {
        selected_instance_idx = local_instances.empty() ? -1 : 0;
    }
    log_status(
        StatusSeverity::Info,
        "Найдено локальных инстансов: " + std::to_string(local_instances.size()));
}

void AppState::scan_and_add_instance(const std::filesystem::path& dir) {
    auto scanned = mmep::assets::scan_instance_directory(dir);
    if (!scanned) {
        log_status(
            StatusSeverity::Error,
            "Не удалось просканировать инстанс: " + scanned.error().message);
        return;
    }

    auto inst = std::move(scanned.value());
    const std::string name = inst.name;
    local_instances.push_back(std::move(inst));
    selected_instance_idx = static_cast<int>(local_instances.size()) - 1;
    apply_instance_assets(local_instances.back());
    log_status(StatusSeverity::Success, "Инстанс добавлен и смонтирован в VFS: " + name);
}

void AppState::apply_instance_assets(const mmep::assets::DiscoveredInstance& inst) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущего экспорта перед сменой VFS.");
        return;
    }

    const std::filesystem::path prev_vanilla_jar = asset_profile.vanilla_client_jar;
    asset_profile = mmep::assets::build_profile_from_instance(inst);
    if (asset_profile.vanilla_client_jar.empty() && !prev_vanilla_jar.empty()) {
        asset_profile.vanilla_client_jar = prev_vanilla_jar;
    }
    if (!asset_profile.vanilla_client_jar.empty()) {
        settings.default_vanilla_client_jar = mmep::io::path_to_utf8(asset_profile.vanilla_client_jar);
    }
    if (session != nullptr) {
        asset_profile.target_pack_format = infer_pack_format(session->world_data_version());
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
    log_status(
        StatusSeverity::Success,
        "Ассеты инстанса \"" + inst.name + "\" подключены: модов " +
            std::to_string(asset_profile.mods.size()) + ", ресурспаков " +
            std::to_string(asset_profile.resource_packs.size()));
}

void AppState::clear_active_world_fields() {
    session.reset();
    current_world_dir.clear();
    dimensions.clear();
    selected_dimension_idx = 0;
    world_spawn.reset();
    world_region_files.clear();
    indexed_regions.clear();
    world_is_partial_region_index = false;
    world_existing_chunks.clear();
    map_2d_meta = ActiveMap2DMetadata{};
    {
        std::lock_guard lock(job.mutex);
        job.has_mesh_stats = false;
        job.last_export_summary.clear();
        job.ready_chunked_scene.reset();
        job.stream_batches.clear();
        job.progress_done = 0;
        job.progress_total = 0;
    }
    has_loaded_3d_scene = false;
    has_loaded_3d_bounds = false;
    active_scene_surface_only = false;
    active_scene_clip_xz = false;
    active_scene_whole_world = false;
    streaming_scene_initialized = false;
    has_stream_center = false;
    loaded_3d_chunks.clear();
    queued_incremental_remesh_.clear();
    map_2d_dirty_needs_refresh = false;
    active_atlas_uvs.clear();
    pending_chunk_updates.clear();
    streaming_atlas_.reset();
    hover_hit_3d.reset();
    hover_block_label.clear();
    hover_biome_label.clear();
    ghost_preview = mmep::render::GhostPreviewParams{};
    camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
    camera_on_ground = false;
    camera_smooth_step_y = 0.0;
    hovered_selection_face = -1;
    dragging_selection_face = -1;
    viewport_brush_dragging = false;
    last_brush_stamp_pos.reset();
    editor_tool = EditorTool::SelectBox;
    world_summary = mmep::world::WorldSummary{};
    mmep_metadata = mmep::world::MmepProjectMetadata{};
    edit_layers.clear();
    local_mods.clear();
    local_resource_packs.clear();
    selected_local_mod_idx = -1;
    hd_screenshot.show_frame_overlay = false;
    pending_autosave_recovery.reset();
    show_autosave_restore_modal = false;
    last_autosave_label.clear();
    last_autosaved_revision = 0;
    autosave_had_dirty_chunks = false;
    last_autosave_time = std::chrono::steady_clock::now();
    request_clear_gpu_scene = true;
    request_clear_map_2d = true;
}

void AppState::stash_active_doc() {
    if (active_doc_idx < 0 || active_doc_idx >= static_cast<int>(open_docs.size())) {
        return;
    }
    auto& doc = *open_docs[static_cast<std::size_t>(active_doc_idx)];
    doc.world_dir = current_world_dir;
    doc.read_only = (session != nullptr) ? session->is_read_only() : open_read_only;
    doc.session = std::move(session);
    doc.dimensions = dimensions;
    doc.selected_dimension_idx = selected_dimension_idx;
    doc.world_spawn = world_spawn;
    doc.world_region_files = world_region_files;
    doc.indexed_regions = indexed_regions;
    doc.world_is_partial_region_index = world_is_partial_region_index;
    doc.world_existing_chunks = world_existing_chunks;
    doc.world_bounds_min_y = world_bounds_min_y;
    doc.world_bounds_max_y = world_bounds_max_y;
    doc.world_summary = world_summary;
    doc.mmep_metadata = mmep_metadata;
    doc.edit_layers = std::move(edit_layers);
    doc.local_mods = local_mods;
    doc.local_resource_packs = local_resource_packs;
    doc.viewport_mode = viewport_mode;
    doc.camera = camera;
    doc.map_2d_view = map_2d_view;
    doc.cursor_block = cursor_block;
    doc.selection_min = selection_min;
    doc.selection_max = selection_max;
    doc.last_autosaved_revision = last_autosaved_revision;
    doc.last_autosave_time = last_autosave_time;
    doc.autosave_had_dirty_chunks = autosave_had_dirty_chunks;
    doc.last_autosave_label = last_autosave_label;
    doc.pending_autosave_recovery = pending_autosave_recovery;
}

void AppState::restore_doc_to_active(int doc_index) {
    const bool had_local_assets = !local_mods.empty() || !local_resource_packs.empty();
    clear_active_world_fields();
    if (doc_index < 0 || doc_index >= static_cast<int>(open_docs.size())) {
        active_doc_idx = -1;
        if (had_local_assets) {
            rebuild_vfs();
        }
        return;
    }
    active_doc_idx = doc_index;
    auto& doc = *open_docs[static_cast<std::size_t>(doc_index)];
    session = std::move(doc.session);
    current_world_dir = doc.world_dir;
    dimensions = doc.dimensions;
    selected_dimension_idx = doc.selected_dimension_idx;
    world_spawn = doc.world_spawn;
    world_region_files = doc.world_region_files;
    indexed_regions = doc.indexed_regions;
    world_is_partial_region_index = doc.world_is_partial_region_index;
    world_existing_chunks = doc.world_existing_chunks;
    world_bounds_min_y = doc.world_bounds_min_y;
    world_bounds_max_y = doc.world_bounds_max_y;
    world_summary = doc.world_summary;
    mmep_metadata = doc.mmep_metadata;
    edit_layers = std::move(doc.edit_layers);
    local_mods = doc.local_mods;
    local_resource_packs = doc.local_resource_packs;
    // При переключении вкладок не запускаем тяжёлый авто-рендер 3D сразу — безопасно возвращаем 2D-карту
    viewport_mode = ViewportMode::Map2D;
    camera = doc.camera;
    map_2d_view = doc.map_2d_view;
    cursor_block = doc.cursor_block;
    selection_min = doc.selection_min;
    selection_max = doc.selection_max;
    last_autosaved_revision = doc.last_autosaved_revision;
    last_autosave_time = doc.last_autosave_time;
    autosave_had_dirty_chunks = doc.autosave_had_dirty_chunks;
    last_autosave_label = doc.last_autosave_label;
    pending_autosave_recovery = doc.pending_autosave_recovery;

    const bool has_local_assets = !local_mods.empty() || !local_resource_packs.empty();
    if (session != nullptr) {
        const int fmt = infer_pack_format(session->world_data_version());
        asset_profile.target_pack_format = fmt;
        if (had_local_assets || has_local_assets) {
            rebuild_vfs();
        } else if (vfs != nullptr) {
            vfs->set_target_pack_format(fmt);
            vfs_indexed_files = vfs->indexed_file_count();
        }
        if (settings.auto_load_view_on_open && !world_existing_chunks.empty()) {
            start_map_2d_job();
        }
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

std::size_t AppState::total_dirty_chunk_count() const noexcept {
    std::size_t total = 0;
    for (int i = 0; i < static_cast<int>(open_docs.size()); ++i) {
        total += doc_dirty_chunk_count(i);
    }
    return total;
}

bool AppState::has_any_unsaved_docs() const noexcept {
    return total_dirty_chunk_count() > 0;
}

void AppState::request_close_doc_tab(int doc_index) {
    if (doc_index < 0 || doc_index >= static_cast<int>(open_docs.size())) {
        return;
    }
    if (doc_dirty_chunk_count(doc_index) > 0) {
        pending_close_doc_idx = doc_index;
        show_unsaved_close_tab_modal = true;
        return;
    }
    close_doc_tab(doc_index);
}

void AppState::save_doc_tab_and_close(int doc_index) {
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
        save_world_changes(true);
        if (session != nullptr && session->dirty_chunk_count() > 0) {
            return;
        }
        close_doc_tab(doc_index);
        return;
    }

    auto& doc = *open_docs[static_cast<std::size_t>(doc_index)];
    if (doc.session != nullptr && !doc.session->is_read_only() && doc.session->dirty_chunk_count() > 0) {
        auto res = doc.session->save_dirty_chunks(true);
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
    close_doc_tab(doc_index);
}

bool AppState::save_all_unsaved_docs() {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед сохранением.");
        return false;
    }
    bool all_ok = true;
    for (int i = 0; i < static_cast<int>(open_docs.size()); ++i) {
        if (doc_dirty_chunk_count(i) == 0) {
            continue;
        }
        if (i == active_doc_idx) {
            save_world_changes(true);
            if (session != nullptr && session->dirty_chunk_count() > 0) {
                all_ok = false;
            }
        } else {
            auto& doc = *open_docs[static_cast<std::size_t>(i)];
            if (doc.session != nullptr && !doc.session->is_read_only()) {
                auto res = doc.session->save_dirty_chunks(true);
                if (!res) {
                    log_status(
                        StatusSeverity::Error,
                        "Ошибка сохранения \"" + doc.display_name + "\": " + res.error().message);
                    all_ok = false;
                } else {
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

void AppState::close_doc_tab(int doc_index) {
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
    if (doc.session != nullptr && !doc.session->is_read_only()) {
        const auto root = autosave_world_root_for(doc.world_dir, doc.session->dimension().id);
        if (!root.empty() && autosave_enabled && !autosave_write_directly_to_world &&
            doc.session->dirty_chunk_count() > 0 && !doc.pending_autosave_recovery.has_value()) {
            (void)doc.session->write_autosave_snapshot(root / "quit");
        }
    }

    const std::string closed_title = doc.display_name;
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

    log_status(StatusSeverity::Info, "Вкладка закрыта: " + closed_title);
}

bool AppState::open_world(
    const std::filesystem::path& world_dir,
    std::string_view preferred_dimension_id,
    bool reuse_active_tab) {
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
                if (preferred_dimension_id.empty()) {
                    activate_doc_tab(i);
                    return true;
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

    if (reuse_active_tab && active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size())) {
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
    opts.create_region_backup_on_save = true;
    opts.reuse_existing_region_backup = settings.reuse_existing_region_backup;
    opts.incremental_autosave = settings.incremental_autosave;
    opts.world_copy_mode = settings.world_copy_zero_write
        ? mmep::world::WorldCopyMode::HardlinkOrReflink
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
        if (!reuse_active_tab && active_doc_idx >= 0 &&
            active_doc_idx < static_cast<int>(open_docs.size())) {
            open_docs.erase(open_docs.begin() + static_cast<std::ptrdiff_t>(active_doc_idx));
            const int fallback_idx = open_docs.empty() ? -1 : static_cast<int>(open_docs.size()) - 1;
            active_doc_idx = -1;
            restore_doc_to_active(fallback_idx);
        }
        return false;
    }

    session = std::move(opened.value());
    current_world_dir = world_dir;
    dimensions = std::move(found_dims);
    selected_dimension_idx = target_idx;
    if (active_doc_idx >= 0 && active_doc_idx < static_cast<int>(open_docs.size())) {
        open_docs[static_cast<std::size_t>(active_doc_idx)]->display_name =
            mmep::io::path_to_utf8(world_dir.filename());
        open_docs[static_cast<std::size_t>(active_doc_idx)]->world_dir = world_dir;
    }
    record_recent_world(settings, world_dir);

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
        job.last_export_summary.clear();
        job.ready_chunked_scene.reset();
        job.stream_batches.clear();
        job.progress_done = 0;
        job.progress_total = 0;
    }
    has_loaded_3d_scene = false;
    has_loaded_3d_bounds = false;
    active_scene_surface_only = false;
    active_scene_clip_xz = false;
    active_scene_whole_world = false;
    streaming_scene_initialized = false;
    has_stream_center = false;
    loaded_3d_chunks.clear();
    queued_incremental_remesh_.clear();
    map_2d_dirty_needs_refresh = false;
    active_atlas_uvs.clear();
    pending_chunk_updates.clear();
    streaming_atlas_.reset();
    hover_hit_3d.reset();
    hover_block_label.clear();
    hover_biome_label.clear();
    ghost_preview = mmep::render::GhostPreviewParams{};
    camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
    camera_on_ground = false;
    camera_smooth_step_y = 0.0;
    hovered_selection_face = -1;
    dragging_selection_face = -1;
    viewport_brush_dragging = false;
    last_brush_stamp_pos.reset();
    editor_tool = EditorTool::SelectBox;
    viewport_mode = ViewportMode::Map2D;
    pending_autosave_recovery.reset();
    show_autosave_restore_modal = false;
    last_autosave_label.clear();
    last_autosaved_revision = 0;
    autosave_had_dirty_chunks = false;
    last_autosave_time = std::chrono::steady_clock::now();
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

    // 3b. Сводка мира и метаданные .mmep (история изменений)
    refresh_world_summary();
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

    // 4. Проверяем наличие снимков автосохранения (неблокирующий баннер — без принудительного модала!)
    if (!session->is_read_only()) {
        const auto versions = scan_autosave_versions_for_active();
        if (!versions.empty()) {
            pending_autosave_recovery = versions.front();
            show_autosave_restore_modal = false;
            log_status(
                StatusSeverity::Warning,
                "Найдено автосохранение от " +
                    format_unix_datetime(versions.front().info.saved_at_unix) + " (" +
                    std::to_string(versions.front().info.chunks.size()) +
                    " чанков). Восстановите через панель над картой или «Файл → Восстановить».");
        }
    }

    // 5. Не запускаем холостой рендер 2D/3D при открытии мира (если автозагрузка не включена пользователем).
    if (settings.auto_load_view_on_open && !world_existing_chunks.empty()) {
        start_map_2d_job();
    }
    return true;
}

bool AppState::switch_dimension(int dimension_index) {
    if (current_world_dir.empty() ||
        dimension_index < 0 ||
        dimension_index >= static_cast<int>(dimensions.size())) {
        return false;
    }
    if (session != nullptr && session->dirty_chunk_count() > 0) {
        log_status(
            StatusSeverity::Warning,
            "Есть несохраненные чанки (" + std::to_string(session->dirty_chunk_count()) +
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

void AppState::set_vanilla_jar(const std::filesystem::path& jar_path) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед сменой client.jar.");
        return;
    }
    asset_profile.vanilla_client_jar = jar_path;
    dismiss_missing_jar_banner = false;
    settings.default_vanilla_client_jar = mmep::io::path_to_utf8(jar_path);
    save_settings();
    rebuild_vfs();
    log_status(
        StatusSeverity::Success,
        "Подключен client.jar: " + mmep::io::path_to_utf8(jar_path.filename()));
}

void AppState::add_mod_source(const std::filesystem::path& path) {
    add_mod_sources_batch({path});
}

void AppState::add_mod_sources_batch(const std::vector<std::filesystem::path>& paths) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед добавлением модов.");
        return;
    }
    if (paths.empty()) {
        return;
    }

    std::size_t added = 0;
    std::string last_name;
    for (const auto& path : paths) {
        if (path.empty()) {
            continue;
        }
        const bool already_present = std::any_of(
            asset_profile.mods.begin(),
            asset_profile.mods.end(),
            [&](const auto& existing) { return existing.path == path; });
        if (already_present) {
            continue;
        }
        const std::string filename = mmep::io::path_to_utf8(path.filename());
        const std::string lower = to_lower_ascii(filename);

        mmep::assets::SourceDescriptor desc{};
        desc.id = make_unique_source_id(asset_profile.mods, "mod", filename);
        desc.display_name = filename;
        desc.layer = mmep::assets::SourceLayer::Mod;
        desc.path = path;
        desc.enabled = !lower.ends_with(".disabled");
        desc.order_in_layer = static_cast<int>(asset_profile.mods.size());

        asset_profile.mods.push_back(std::move(desc));
        last_name = filename;
        ++added;
    }

    if (added == 0) {
        log_status(StatusSeverity::Info, "Выбранные моды уже присутствуют в списке.");
        return;
    }

    persist_asset_stack_if_enabled();
    rebuild_vfs();
    if (added == 1) {
        log_status(StatusSeverity::Success, "Добавлен мод: " + last_name);
    } else {
        log_status(
            StatusSeverity::Success,
            "Добавлено локальных модов: " + std::to_string(added) +
                " (всего: " + std::to_string(asset_profile.mods.size()) + ")");
    }
}

void AppState::set_all_mods_enabled(bool enabled) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    if (asset_profile.mods.empty()) {
        return;
    }
    for (auto& m : asset_profile.mods) {
        m.enabled = enabled;
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
    log_status(
        StatusSeverity::Info,
        enabled ? "Все моды включены." : "Все моды отключены.");
}

void AppState::clear_all_mods() {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    if (asset_profile.mods.empty()) {
        return;
    }
    asset_profile.mods.clear();
    selected_mod_idx = -1;
    persist_asset_stack_if_enabled();
    rebuild_vfs();
    log_status(StatusSeverity::Info, "Список локальных модов очищен.");
}

void AppState::move_mod(std::size_t idx, int delta) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running() || idx >= asset_profile.mods.size()) {
        return;
    }
    const int target = static_cast<int>(idx) + delta;
    if (target < 0 || target >= static_cast<int>(asset_profile.mods.size())) {
        return;
    }
    std::swap(asset_profile.mods[idx], asset_profile.mods[static_cast<std::size_t>(target)]);
    for (std::size_t i = 0; i < asset_profile.mods.size(); ++i) {
        asset_profile.mods[i].order_in_layer = static_cast<int>(i);
    }
    if (selected_mod_idx == static_cast<int>(idx)) {
        selected_mod_idx = target;
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
}

void AppState::add_mods_from_directory(const std::filesystem::path& dir_path) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед добавлением папки модов.");
        return;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(dir_path, ec) || ec) {
        log_status(StatusSeverity::Error, "Папка модов не найдена: " + mmep::io::path_to_utf8(dir_path));
        return;
    }

    auto collect_mod_files = [](const std::filesystem::path& scan_dir) {
        std::vector<std::filesystem::path> found;
        std::error_code scan_ec;
        if (!std::filesystem::is_directory(scan_dir, scan_ec) || scan_ec) {
            return found;
        }
        for (const auto& entry : std::filesystem::directory_iterator(scan_dir, scan_ec)) {
            if (scan_ec) {
                break;
            }
            if (!entry.is_regular_file(scan_ec) || scan_ec) {
                continue;
            }
            const std::string lower = to_lower_ascii(mmep::io::path_to_utf8(entry.path().filename()));
            if (lower.ends_with(".jar") || lower.ends_with(".zip") || lower.ends_with(".jar.disabled")) {
                found.push_back(entry.path());
            }
        }
        std::sort(found.begin(), found.end());
        return found;
    };

    std::filesystem::path effective_dir = dir_path;
    std::vector<std::filesystem::path> files = collect_mod_files(dir_path);
    if (files.empty()) {
        const std::array<std::filesystem::path, 3> candidates = {
            dir_path / "mods",
            dir_path / "minecraft" / "mods",
            dir_path / ".minecraft" / "mods",
        };
        for (const auto& cand : candidates) {
            auto sub_files = collect_mod_files(cand);
            if (!sub_files.empty()) {
                effective_dir = cand;
                files = std::move(sub_files);
                break;
            }
        }
    }

    if (files.empty()) {
        log_status(
            StatusSeverity::Warning,
            "В папке «" + mmep::io::path_to_utf8(dir_path.filename()) +
                "» (и подпапках mods/) не найдено файлов .jar / .zip.");
        return;
    }

    std::size_t added = 0;
    for (const auto& file_path : files) {
        const bool already_present = std::any_of(
            asset_profile.mods.begin(),
            asset_profile.mods.end(),
            [&](const auto& existing) { return existing.path == file_path; });
        if (already_present) {
            continue;
        }

        const std::string filename = mmep::io::path_to_utf8(file_path.filename());
        const std::string lower = to_lower_ascii(filename);

        mmep::assets::SourceDescriptor desc{};
        desc.id = make_unique_source_id(asset_profile.mods, "mod", filename);
        desc.display_name = filename;
        desc.layer = mmep::assets::SourceLayer::Mod;
        desc.path = file_path;
        desc.enabled = !lower.ends_with(".disabled");
        desc.order_in_layer = static_cast<int>(asset_profile.mods.size());
        asset_profile.mods.push_back(std::move(desc));
        ++added;
    }

    if (added == 0) {
        log_status(
            StatusSeverity::Info,
            "Все найденные моды (" + std::to_string(files.size()) + ") уже присутствуют в списке.");
        return;
    }

    persist_asset_stack_if_enabled();
    rebuild_vfs();
    const std::string sub_hint =
        (effective_dir != dir_path)
            ? (" (из подпапки " + mmep::io::path_to_utf8(effective_dir.filename()) + "/)")
            : "";
    log_status(
        StatusSeverity::Success,
        "Добавлено модов из папки" + sub_hint + ": " + std::to_string(added) +
            " (всего в стеке: " + std::to_string(asset_profile.mods.size()) + ")");
}

void AppState::add_resource_pack_source(const std::filesystem::path& path) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    const std::string filename = mmep::io::path_to_utf8(path.filename());

    mmep::assets::SourceDescriptor desc{};
    desc.id = make_unique_source_id(asset_profile.resource_packs, "rp", filename);
    desc.display_name = filename;
    desc.layer = mmep::assets::SourceLayer::ResourcePack;
    desc.path = path;
    desc.enabled = true;

    // Вставляем в начало списка (наивысший приоритет, как в Minecraft)
    asset_profile.resource_packs.insert(asset_profile.resource_packs.begin(), std::move(desc));
    persist_asset_stack_if_enabled();
    rebuild_vfs();
    log_status(StatusSeverity::Success, "Добавлен ресурспак: " + filename);
}

void AppState::set_mod_enabled(std::size_t idx, bool enabled) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running() || idx >= asset_profile.mods.size()) {
        return;
    }
    if (idx >= asset_profile.mods.size()) {
        return;
    }
    cancel_and_join_map_worker();
    asset_profile.mods[idx].enabled = enabled;
    persist_asset_stack_if_enabled();
    if (vfs != nullptr && vfs->set_source_enabled(asset_profile.mods[idx].id, enabled)) {
        vfs_indexed_files = vfs->indexed_file_count();
        reset_editor_asset_caches();
        rebuild_vfs_block_index();
        refresh_views_after_vfs_change();
    } else {
        rebuild_vfs();
    }
}

void AppState::set_resource_pack_enabled(std::size_t idx, bool enabled) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running() || idx >= asset_profile.resource_packs.size()) {
        return;
    }
    if (idx >= asset_profile.resource_packs.size()) {
        return;
    }
    cancel_and_join_map_worker();
    asset_profile.resource_packs[idx].enabled = enabled;
    persist_asset_stack_if_enabled();
    if (vfs != nullptr && vfs->set_source_enabled(asset_profile.resource_packs[idx].id, enabled)) {
        vfs_indexed_files = vfs->indexed_file_count();
        reset_editor_asset_caches();
        rebuild_vfs_block_index();
        refresh_views_after_vfs_change();
    } else {
        rebuild_vfs();
    }
}

void AppState::move_resource_pack(std::size_t idx, int delta) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running() || idx >= asset_profile.resource_packs.size()) {
        return;
    }
    if (idx >= asset_profile.resource_packs.size()) {
        return;
    }
    const int target = static_cast<int>(idx) + delta;
    if (target < 0 || target >= static_cast<int>(asset_profile.resource_packs.size())) {
        return;
    }
    std::swap(
        asset_profile.resource_packs[idx],
        asset_profile.resource_packs[static_cast<std::size_t>(target)]);
    persist_asset_stack_if_enabled();
    rebuild_vfs();
}

void AppState::remove_mod(std::size_t idx) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running() || idx >= asset_profile.mods.size()) {
        return;
    }
    if (idx >= asset_profile.mods.size()) {
        return;
    }
    asset_profile.mods.erase(asset_profile.mods.begin() + static_cast<std::ptrdiff_t>(idx));
    if (selected_mod_idx >= static_cast<int>(asset_profile.mods.size())) {
        selected_mod_idx = static_cast<int>(asset_profile.mods.size()) - 1;
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
}

void AppState::remove_resource_pack(std::size_t idx) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running() || idx >= asset_profile.resource_packs.size()) {
        return;
    }
    if (idx >= asset_profile.resource_packs.size()) {
        return;
    }
    asset_profile.resource_packs.erase(
        asset_profile.resource_packs.begin() + static_cast<std::ptrdiff_t>(idx));
    if (selected_rp_idx >= static_cast<int>(asset_profile.resource_packs.size())) {
        selected_rp_idx = static_cast<int>(asset_profile.resource_packs.size()) - 1;
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
}

void AppState::rebuild_vfs() {
    if (is_job_running()) {
        return;
    }

    // Объединяем Общие ресурсы (Ванила + глобальные моды/паки) и Локальные ресурсы текущей карты
    // Локальные ресурсы карты имеют более высокий приоритет, чем общие!
    mmep::assets::AssetProfile combined = asset_profile;

    const int global_mod_cnt = static_cast<int>(combined.mods.size());
    for (int i = 0; i < global_mod_cnt; ++i) {
        combined.mods[static_cast<std::size_t>(i)].layer = mmep::assets::SourceLayer::Mod;
        combined.mods[static_cast<std::size_t>(i)].order_in_layer = i;
    }
    for (std::size_t i = 0; i < local_mods.size(); ++i) {
        auto copy = local_mods[i];
        copy.layer = mmep::assets::SourceLayer::Mod;
        copy.order_in_layer = global_mod_cnt + static_cast<int>(i);
        combined.mods.push_back(std::move(copy));
    }

    const int global_rp_cnt = static_cast<int>(combined.resource_packs.size());
    const int local_rp_cnt = static_cast<int>(local_resource_packs.size());
    for (int i = 0; i < global_rp_cnt; ++i) {
        asset_profile.resource_packs[static_cast<std::size_t>(i)].layer =
            mmep::assets::SourceLayer::ResourcePack;
        asset_profile.resource_packs[static_cast<std::size_t>(i)].order_in_layer = global_rp_cnt - i;
        combined.resource_packs[static_cast<std::size_t>(i)].layer =
            mmep::assets::SourceLayer::ResourcePack;
        combined.resource_packs[static_cast<std::size_t>(i)].order_in_layer = global_rp_cnt - i;
    }
    for (int i = 0; i < local_rp_cnt; ++i) {
        auto copy = local_resource_packs[static_cast<std::size_t>(i)];
        copy.layer = mmep::assets::SourceLayer::ResourcePack;
        copy.order_in_layer = global_rp_cnt + (local_rp_cnt - i);
        combined.resource_packs.push_back(std::move(copy));
    }
    for (std::size_t i = 0; i < asset_profile.mods.size(); ++i) {
        asset_profile.mods[i].layer = mmep::assets::SourceLayer::Mod;
        asset_profile.mods[i].order_in_layer = static_cast<int>(i);
    }

    auto fresh_vfs = std::make_shared<mmep::assets::AssetVfs>();
    fresh_vfs->set_target_pack_format(combined.target_pack_format);

    auto res = mmep::assets::apply_profile_to_vfs(combined, *fresh_vfs);
    if (!res) {
        log_status(
            StatusSeverity::Warning,
            "Предупреждение при монтировании Asset VFS: " + res.error().message);
    }

    vfs = std::move(fresh_vfs);
    vfs_indexed_files = vfs->indexed_file_count();
    reset_editor_asset_caches();
    rebuild_vfs_block_index();

    refresh_views_after_vfs_change();
}

void AppState::reset_editor_asset_caches() {
    editor_models_.reset();
    editor_textures_.reset();
    editor_biomes_.reset();
    streaming_atlas_.reset();
    streaming_scene_initialized = false;
}

void AppState::ensure_editor_asset_caches() {
    if (vfs == nullptr) {
        return;
    }
    if (!editor_models_) {
        editor_models_ = std::make_unique<mmep::assets::ModelResolver>(*vfs);
    }
    if (!editor_textures_) {
        editor_textures_ = std::make_unique<mmep::assets::TextureRegistry>(*vfs);
    }
    if (!editor_biomes_) {
        editor_biomes_ = std::make_unique<mmep::assets::BiomeColorRegistry>(*vfs);
    }
}

void AppState::ensure_streaming_atlas() {
    if (!streaming_atlas_) {
        streaming_atlas_ = std::make_unique<mmep::render::DynamicTextureAtlas>(2048, 2048, 1);
    }
}

void AppState::rebuild_vfs_block_index() {
    if (vfs == nullptr || vfs_indexed_files == 0) {
        vfs_block_ids = default_fallback_block_ids();
        return;
    }

    const auto paths = vfs->list_paths("assets/", ".json");
    std::set<std::string> unique_blocks;
    unique_blocks.insert("minecraft:air");

    constexpr std::string_view kAssetsPrefix = "assets/";
    constexpr std::string_view kBlockstatesSeg = "/blockstates/";
    constexpr std::string_view kJsonExt = ".json";

    for (const auto& p : paths) {
        const std::string_view sv(p);
        if (!sv.starts_with(kAssetsPrefix) || !sv.ends_with(kJsonExt)) {
            continue;
        }
        const std::size_t seg_pos = sv.find(kBlockstatesSeg, kAssetsPrefix.size());
        if (seg_pos == std::string_view::npos) {
            continue;
        }
        const std::string_view ns = sv.substr(kAssetsPrefix.size(), seg_pos - kAssetsPrefix.size());
        const std::size_t name_start = seg_pos + kBlockstatesSeg.size();
        const std::size_t name_len = sv.size() - name_start - kJsonExt.size();
        if (ns.empty() || name_len == 0) {
            continue;
        }
        const std::string_view block_name = sv.substr(name_start, name_len);
        if (block_name.find('/') != std::string_view::npos) {
            continue;
        }
        unique_blocks.insert(std::string(ns) + ":" + std::string(block_name));
    }

    if (unique_blocks.size() <= 1) {
        vfs_block_ids = default_fallback_block_ids();
        return;
    }

    vfs_block_ids.assign(unique_blocks.begin(), unique_blocks.end());
}

void AppState::save_asset_profile(const std::filesystem::path& json_path) {
    auto serialized = mmep::assets::serialize_asset_profile(asset_profile);
    if (!serialized) {
        log_status(
            StatusSeverity::Error,
            "Ошибка сериализации профиля ассетов: " + serialized.error().message);
        return;
    }

    std::ofstream out(json_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        log_status(
            StatusSeverity::Error,
            "Не удалось открыть файл для записи: " + mmep::io::path_to_utf8(json_path));
        return;
    }

    out.write(serialized.value().data(), static_cast<std::streamsize>(serialized.value().size()));
    if (!out.good()) {
        log_status(StatusSeverity::Error, "Ошибка записи файла профиля.");
        return;
    }

    log_status(
        StatusSeverity::Success,
        "Профиль ассетов сохранён: " + mmep::io::path_to_utf8(json_path.filename()));
}

void AppState::load_asset_profile(const std::filesystem::path& json_path) {
    if (is_job_running()) {
        return;
    }

    std::ifstream in(json_path, std::ios::binary);
    if (!in) {
        log_status(
            StatusSeverity::Error,
            "Не удалось открыть файл профиля: " + mmep::io::path_to_utf8(json_path));
        return;
    }

    std::ostringstream buffer;
    buffer << in.rdbuf();
    auto parsed = mmep::assets::parse_asset_profile(buffer.str());
    if (!parsed) {
        log_status(
            StatusSeverity::Error,
            "Ошибка разбора JSON профиля: " + parsed.error().message);
        return;
    }

    asset_profile = std::move(parsed.value());
    if (!asset_profile.vanilla_client_jar.empty()) {
        settings.default_vanilla_client_jar = mmep::io::path_to_utf8(asset_profile.vanilla_client_jar);
    }
    persist_asset_stack_if_enabled();
    rebuild_vfs();
    log_status(
        StatusSeverity::Success,
        "Профиль ассетов загружен: " + mmep::io::path_to_utf8(json_path.filename()));
}

std::pair<mmep::world::BlockPos, mmep::world::BlockPos> AppState::normalized_selection() const noexcept {
    mmep::world::BlockPos lo{
        std::min(selection_min.x, selection_max.x),
        std::min(selection_min.y, selection_max.y),
        std::min(selection_min.z, selection_max.z),
    };
    mmep::world::BlockPos hi{
        std::max(selection_min.x, selection_max.x),
        std::max(selection_min.y, selection_max.y),
        std::max(selection_min.z, selection_max.z),
    };
    return {lo, hi};
}

mmep::world::BlockState AppState::build_active_block_state() const {
    mmep::world::BlockState state{};
    if (active_block_id.find('[') != std::string::npos) {
        if (auto parsed = mmep::world::parse_blockstate_string(active_block_id); parsed.ok()) {
            state = std::move(parsed.value());
            state.id = normalize_block_id(state.id);
        } else {
            state.id = normalize_block_id(active_block_id);
        }
    } else {
        state.id = normalize_block_id(active_block_id);
    }
    for (const auto& prop : active_block_props) {
        if (!prop.key.empty() && !prop.value.empty()) {
            state.properties[prop.key] = prop.value;
        }
    }
    return state;
}

mmep::world::BrushMask AppState::build_active_brush_mask() const {
    mmep::world::BrushMask mask{};
    mask.only_air = mask_only_air;
    mask.only_non_air = mask_only_non_air;
    mask.clip_to_box = mask_clip_to_selection;
    if (mask_clip_to_selection) {
        const auto [lo, hi] = normalized_selection();
        mask.clip_min = lo;
        mask.clip_max = hi;
    }
    if (mask_use_target_block && !replace_target_block_id.empty()) {
        mask.target_block_id = normalize_block_id(replace_target_block_id);
    }
    return mask;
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
    const double w = static_cast<double>(map_2d_meta.width);
    const double h = static_cast<double>(map_2d_meta.height);
    map_2d_view.center_x = x0 + w * 0.5;
    map_2d_view.center_z = z0 + h * 0.5;

    const double safe_w = std::max(120.0, static_cast<double>(canvas_w));
    const double safe_h = std::max(120.0, static_cast<double>(canvas_h));
    const double fit_x = (safe_w * 0.88) / std::max(16.0, w);
    const double fit_z = (safe_h * 0.88) / std::max(16.0, h);
    map_2d_view.pixels_per_block = std::clamp(std::min(fit_x, fit_z), 0.06, 16.0);
}

void AppState::pick_eyedropper_at(mmep::world::BlockPos pos) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    auto blk_res = session->get_block(pos);
    if (!blk_res) {
        return;
    }
    const mmep::world::BlockState& st = session->block_interner().get(blk_res.value());
    active_block_id = st.id;
    active_block_props.clear();
    for (const auto& [k, v] : st.properties) {
        active_block_props.push_back(BlockPropertyDraft{k, v});
    }

    std::string picked_biome;
    if (auto bio_res = session->get_biome(pos)) {
        active_biome_id = session->biome_interner().get(bio_res.value());
        picked_biome = active_biome_id;
    }

    cursor_block = pos;
    log_status(
        StatusSeverity::Info,
        "Пипетка: " + st.display_key() +
            (picked_biome.empty() ? "" : (" | Биом: " + picked_biome)));
}

void AppState::place_single_block_at(mmep::world::BlockPos pos) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    std::string layer_reason;
    if (!edit_layers.can_edit_pos(pos, &layer_reason)) {
        log_status(StatusSeverity::Warning, "Слой правок: " + layer_reason);
        return;
    }
    const mmep::world::BlockState st = build_active_block_state();
    if (auto v = mmep::world::normalize_and_validate_resource_id(st.id); !v) {
        log_status(StatusSeverity::Error, "Некорректный ID блока «" + active_block_id + "»: " + v.error().message);
        return;
    }
    if (pos.y < session->min_valid_y() || pos.y > session->max_valid_y()) {
        log_status(
            StatusSeverity::Warning,
            "Координата Y=" + std::to_string(pos.y) + " вне диапазона измерения (" +
                std::to_string(session->min_valid_y()) + ".." + std::to_string(session->max_valid_y()) + ").");
        return;
    }
    mmep::world::RuntimeStateId prev_sid = mmep::world::kAirStateId;
    if (edit_layers.active_layer() != nullptr) {
        if (auto prev_res = session->get_block(pos)) {
            prev_sid = prev_res.value();
        }
    }
    const mmep::world::RuntimeStateId sid = session->block_interner().intern(st);
    auto res = session->set_block(pos, sid);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка установки блока: " + res.error().message);
        return;
    }
    if (res.value()) {
        edit_layers.record_active_edit(pos, prev_sid, sid);
        cursor_block = pos;
        remesh_dirty_bounds(pos, pos, true);
    }
}

void AppState::break_single_block_at(mmep::world::BlockPos pos) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    std::string layer_reason;
    if (!edit_layers.can_edit_pos(pos, &layer_reason)) {
        log_status(StatusSeverity::Warning, "Слой правок: " + layer_reason);
        return;
    }
    mmep::world::RuntimeStateId prev_sid = mmep::world::kAirStateId;
    if (edit_layers.active_layer() != nullptr) {
        if (auto prev_res = session->get_block(pos)) {
            prev_sid = prev_res.value();
        }
    }
    auto res = session->set_block(pos, mmep::world::kAirStateId);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка удаления блока: " + res.error().message);
        return;
    }
    if (res.value()) {
        edit_layers.record_active_edit(pos, prev_sid, mmep::world::kAirStateId);
        cursor_block = pos;
        remesh_dirty_bounds(pos, pos, true);
    }
}

void AppState::begin_brush_stroke() {
    if (session == nullptr || session->is_read_only() || is_job_running()) {
        return;
    }
    if (!session->has_active_transaction()) {
        session->begin_transaction(std::string(editor_tool_label(editor_tool)));
    }
}

void AppState::apply_active_brush_at(mmep::world::BlockPos center, bool erase_mode) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }

    const mmep::world::EditLayer* active_layer = edit_layers.active_layer();
    if (active_layer != nullptr) {
        if (active_layer->locked) {
            log_status(StatusSeverity::Warning, "Активный слой «" + active_layer->name + "» заблокирован.");
            return;
        }
        if (!active_layer->visible) {
            log_status(StatusSeverity::Warning, "Активный слой «" + active_layer->name + "» скрыт.");
            return;
        }
    }

    mmep::world::BrushMask mask = build_active_brush_mask();
    if (active_layer != nullptr && active_layer->has_clip_box) {
        const mmep::world::BlockPos l_lo{
            std::min(active_layer->clip_min.x, active_layer->clip_max.x),
            std::min(active_layer->clip_min.y, active_layer->clip_max.y),
            std::min(active_layer->clip_min.z, active_layer->clip_max.z),
        };
        const mmep::world::BlockPos l_hi{
            std::max(active_layer->clip_min.x, active_layer->clip_max.x),
            std::max(active_layer->clip_min.y, active_layer->clip_max.y),
            std::max(active_layer->clip_min.z, active_layer->clip_max.z),
        };
        if (mask.clip_to_box) {
            mask.clip_min = mmep::world::BlockPos{
                std::max(mask.clip_min.x, l_lo.x),
                std::max(mask.clip_min.y, l_lo.y),
                std::max(mask.clip_min.z, l_lo.z),
            };
            mask.clip_max = mmep::world::BlockPos{
                std::min(mask.clip_max.x, l_hi.x),
                std::min(mask.clip_max.y, l_hi.y),
                std::min(mask.clip_max.z, l_hi.z),
            };
        } else {
            mask.clip_to_box = true;
            mask.clip_min = l_lo;
            mask.clip_max = l_hi;
        }
    }
    mmep::io::Result<mmep::world::BrushResult> res = mmep::world::BrushResult{};

    if (editor_tool == EditorTool::BrushCube || editor_tool == EditorTool::BrushSphere) {
        const auto shape = (editor_tool == EditorTool::BrushSphere)
            ? mmep::world::BrushShape::Sphere
            : mmep::world::BrushShape::Cube;
        mmep::world::RuntimeStateId fill_id = mmep::world::kAirStateId;
        mmep::world::BrushMask effective_mask = mask;
        if (erase_mode) {
            fill_id = mmep::world::kAirStateId;
            effective_mask.only_air = false; // Стирание работает по невоздушным блокам
        } else {
            const mmep::world::BlockState st = build_active_block_state();
            if (auto v = mmep::world::normalize_and_validate_resource_id(st.id); !v) {
                log_status(StatusSeverity::Error, "Некорректный ID блока для кисти: " + v.error().message);
                return;
            }
            fill_id = session->block_interner().intern(st);
        }
        res = mmep::world::apply_shape_brush(*session, center, shape, brush_radius, fill_id, effective_mask);
    } else if (editor_tool == EditorTool::BrushSmooth) {
        res = mmep::world::apply_smooth_brush(*session, center, brush_radius, smooth_iterations, mask);
    } else if (editor_tool == EditorTool::BrushBiome) {
        const std::string biome_str = normalize_block_id(active_biome_id);
        const mmep::world::BiomeId bid = session->biome_interner().intern(biome_str);
        const std::int32_t y_lo = has_loaded_3d_scene ? loaded_3d_min.y : normalized_selection().first.y;
        const std::int32_t y_hi = has_loaded_3d_scene ? loaded_3d_max.y : normalized_selection().second.y;
        res = mmep::world::apply_biome_brush(
            *session, center, brush_radius, bid, biome_full_column, y_lo, y_hi, mask);
    } else {
        return;
    }

    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка кисти: " + res.error().message);
        return;
    }
    if (res.value().has_dirty_bounds && res.value().stats.blocks_changed > 0) {
        cursor_block = center;
        remesh_dirty_bounds(res.value().dirty_min, res.value().dirty_max, true);
    }
}

void AppState::end_brush_stroke() {
    if (session != nullptr && session->has_active_transaction()) {
        session->commit_transaction();
    }
    viewport_brush_dragging = false;
    last_brush_stamp_pos.reset();
    if (!queued_incremental_remesh_.empty() && !is_job_running()) {
        std::vector<mmep::world::ChunkPos> pending(
            queued_incremental_remesh_.begin(), queued_incremental_remesh_.end());
        queued_incremental_remesh_.clear();
        remesh_chunks_incremental(pending, true);
    }
}

void AppState::remesh_dirty_bounds(
    mmep::world::BlockPos dirty_lo,
    mmep::world::BlockPos dirty_hi,
    bool quiet_log) {
    if (!has_loaded_3d_scene || session == nullptr || vfs == nullptr) {
        return;
    }
    if (is_job_running() && !is_streaming_3d_running()) {
        return;
    }

    // Расширяем загруженный диапазон Y, если правки вышли выше/ниже текущего потолка сцены
    const std::int32_t edit_min_y = std::min(dirty_lo.y, dirty_hi.y);
    const std::int32_t edit_max_y = std::max(dirty_lo.y, dirty_hi.y);
    if (has_loaded_3d_bounds) {
        loaded_3d_min.y = std::min(loaded_3d_min.y, edit_min_y);
        loaded_3d_max.y = std::max(loaded_3d_max.y, edit_max_y);
    }
    world_bounds_min_y = std::min(world_bounds_min_y, edit_min_y);
    world_bounds_max_y = std::max(world_bounds_max_y, edit_max_y);

    const std::int32_t cx0 = mmep::world::block_to_chunk(std::min(dirty_lo.x, dirty_hi.x));
    const std::int32_t cx1 = mmep::world::block_to_chunk(std::max(dirty_lo.x, dirty_hi.x));
    const std::int32_t cz0 = mmep::world::block_to_chunk(std::min(dirty_lo.z, dirty_hi.z));
    const std::int32_t cz1 = mmep::world::block_to_chunk(std::max(dirty_lo.z, dirty_hi.z));

    std::vector<mmep::world::ChunkPos> dirty_chunks;
    if (!loaded_3d_chunks.empty()) {
        // Если диапазон правок большой — фильтруем по уже загруженным чанкам O(|loaded|) без перебора пустоты
        const std::int64_t rect_area =
            static_cast<std::int64_t>(cx1 - cx0 + 1) * static_cast<std::int64_t>(cz1 - cz0 + 1);
        if (rect_area <= 0) {
            return;
        }
        if (static_cast<std::size_t>(rect_area) > loaded_3d_chunks.size()) {
            for (const auto& c : loaded_3d_chunks) {
                if (c.x >= cx0 - 1 && c.x <= cx1 + 1 && c.z >= cz0 - 1 && c.z <= cz1 + 1) {
                    dirty_chunks.push_back(c);
                }
            }
        } else {
            dirty_chunks.reserve(static_cast<std::size_t>(rect_area));
            for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
                for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
                    dirty_chunks.push_back(mmep::world::ChunkPos{cx, cz});
                }
            }
        }
    } else {
        const std::int32_t x0 = std::max(loaded_3d_min.x, std::min(dirty_lo.x, dirty_hi.x));
        const std::int32_t x1 = std::min(loaded_3d_max.x, std::max(dirty_lo.x, dirty_hi.x));
        const std::int32_t z0 = std::max(loaded_3d_min.z, std::min(dirty_lo.z, dirty_hi.z));
        const std::int32_t z1 = std::min(loaded_3d_max.z, std::max(dirty_lo.z, dirty_hi.z));
        if (x0 > x1 || z0 > z1) {
            return;
        }
        const std::int32_t lcx0 = mmep::world::block_to_chunk(x0);
        const std::int32_t lcx1 = mmep::world::block_to_chunk(x1);
        const std::int32_t lcz0 = mmep::world::block_to_chunk(z0);
        const std::int32_t lcz1 = mmep::world::block_to_chunk(z1);
        for (std::int32_t cz = lcz0; cz <= lcz1; ++cz) {
            for (std::int32_t cx = lcx0; cx <= lcx1; ++cx) {
                dirty_chunks.push_back(mmep::world::ChunkPos{cx, cz});
            }
        }
    }

    remesh_chunks_incremental(dirty_chunks, quiet_log);
}

void AppState::remesh_chunks_incremental(
    const std::vector<mmep::world::ChunkPos>& dirty_chunks,
    bool quiet_log) {
    if (!has_loaded_3d_scene || session == nullptr || vfs == nullptr || dirty_chunks.empty()) {
        return;
    }

    // Coalescing при зажатой кисти: если 3D-воркер ещё обрабатывает предыдущий мазок,
    // накапливаем грязные чанки в очереди и отдадим их одним батчем без прерывания потока!
    if (is_streaming_3d_running()) {
        for (const auto& c : dirty_chunks) {
            queued_incremental_remesh_.insert(c);
        }
        return;
    }
    if (is_job_running()) {
        return;
    }

    // Собираем только реально загруженные чанки (сами затронутые + 1 кольцо соседей для face-culling)
    std::set<mmep::world::ChunkPos> target_set;
    if (!loaded_3d_chunks.empty()) {
        for (const auto& c : dirty_chunks) {
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const mmep::world::ChunkPos np{c.x + dx, c.z + dz};
                    if (loaded_3d_chunks.contains(np)) {
                        target_set.insert(np);
                    }
                }
            }
        }
    } else {
        const std::int32_t min_cx = mmep::world::block_to_chunk(loaded_3d_min.x);
        const std::int32_t max_cx = mmep::world::block_to_chunk(loaded_3d_max.x);
        const std::int32_t min_cz = mmep::world::block_to_chunk(loaded_3d_min.z);
        const std::int32_t max_cz = mmep::world::block_to_chunk(loaded_3d_max.z);
        for (const auto& c : dirty_chunks) {
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const mmep::world::ChunkPos np{c.x + dx, c.z + dz};
                    if (np.x >= min_cx && np.x <= max_cx && np.z >= min_cz && np.z <= max_cz) {
                        target_set.insert(np);
                    }
                }
            }
        }
    }

    if (target_set.empty()) {
        return;
    }

    std::vector<mmep::world::ChunkPos> targets(target_set.begin(), target_set.end());

    // Для крупных инкрементальных правок (> 16 чанков) обновляем ТОЛЬКО затронутые чанки в многопотоке
    // без сброса всей 3D-сцены и без пересборки остальных тысяч чанков!
    if (streaming_scene_initialized && streaming_atlas_ != nullptr && targets.size() > 16) {
        const double ref_x = camera.is_ortho() ? camera.iso_target().x : camera.position().x;
        const double ref_z = camera.is_ortho() ? camera.iso_target().z : camera.position().z;
        const mmep::world::ChunkPos center_chunk{
            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
            mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
        };
        std::sort(targets.begin(), targets.end(), [&](const auto& a, const auto& b) {
            const std::int64_t da =
                static_cast<std::int64_t>(a.x - center_chunk.x) * (a.x - center_chunk.x) +
                static_cast<std::int64_t>(a.z - center_chunk.z) * (a.z - center_chunk.z);
            const std::int64_t db =
                static_cast<std::int64_t>(b.x - center_chunk.x) * (b.x - center_chunk.x) +
                static_cast<std::int64_t>(b.z - center_chunk.z) * (b.z - center_chunk.z);
            return (da != db) ? (da < db) : (a < b);
        });
        const mmep::world::BlockPos clip_lo = active_scene_clip_xz
            ? active_scene_clip_lo
            : mmep::world::BlockPos{loaded_3d_min.x, world_bounds_min_y, loaded_3d_min.z};
        const mmep::world::BlockPos clip_hi = active_scene_clip_xz
            ? active_scene_clip_hi
            : mmep::world::BlockPos{loaded_3d_max.x, world_bounds_max_y, loaded_3d_max.z};
        start_streaming_3d_chunks(
            std::move(targets),
            {},
            clip_lo,
            clip_hi,
            active_scene_clip_xz,
            false,
            center_chunk,
            active_scene_surface_only,
            quiet_log);
        return;
    }

    if (!streaming_scene_initialized && active_atlas_uvs.empty()) {
        start_viewport_mesh_job_for_bounds(loaded_3d_min, loaded_3d_max);
        return;
    }

    ensure_editor_asset_caches();
    if (!editor_models_ || !editor_textures_ || !editor_biomes_) {
        return;
    }

    const bool is_nether = (session->dimension().id == "minecraft:the_nether");
    mmep::mesher::MeshOptions v_opts = mesh_options;
    v_opts.surface_only = active_scene_surface_only;
    v_opts.surface_skip_nether_ceiling = is_nether;
    if (is_nether && v_opts.surface_only) {
        v_opts.surface_margin_below = std::max(v_opts.surface_margin_below, 6);
    }
    v_opts.cull_caves = false;
    v_opts.center_xz_origin = false;

    std::vector<mmep::render::PackedChunkMesh> updates;
    updates.reserve(targets.size());
    bool needs_atlas_rebuild = false;

    for (const auto& cpos : targets) {
        mmep::world::BlockPos c_lo{};
        mmep::world::BlockPos c_hi{};
        if (active_scene_clip_xz) {
            c_lo = mmep::world::BlockPos{
                std::max(active_scene_clip_lo.x, cpos.x * 16),
                active_scene_clip_lo.y,
                std::max(active_scene_clip_lo.z, cpos.z * 16),
            };
            c_hi = mmep::world::BlockPos{
                std::min(active_scene_clip_hi.x, cpos.x * 16 + 15),
                active_scene_clip_hi.y,
                std::min(active_scene_clip_hi.z, cpos.z * 16 + 15),
            };
        } else {
            std::int32_t c_min_y = std::numeric_limits<std::int32_t>::max();
            std::int32_t c_max_y = std::numeric_limits<std::int32_t>::min();
            if (!probe_chunk_non_air_y(*session, cpos, is_nether, c_min_y, c_max_y)) {
                // Чанк полностью очищен до воздуха — отправляем пустой PackedChunkMesh, чтобы очистить GPU-буфер
                mmep::render::PackedChunkMesh empty_chunk{};
                empty_chunk.chunk_pos = cpos;
                empty_chunk.origin = {cpos.x * 16, 0, cpos.z * 16};
                empty_chunk.has_bounds = false;
                updates.push_back(std::move(empty_chunk));
                continue;
            }
            c_lo = mmep::world::BlockPos{cpos.x * 16, c_min_y, cpos.z * 16};
            c_hi = mmep::world::BlockPos{cpos.x * 16 + 15, c_max_y, cpos.z * 16 + 15};
        }

        auto mesh_res = mmep::mesher::mesh_world_box(
            *session, *editor_models_, *editor_textures_, *editor_biomes_, c_lo, c_hi, v_opts);
        if (!mesh_res) {
            continue;
        }

        if (streaming_scene_initialized && streaming_atlas_ != nullptr) {
            updates.push_back(streaming_atlas_->pack_chunk_mesh(
                cpos, mesh_res.value(), *editor_textures_));
        } else {
            auto remapped = mmep::render::remap_chunk_mesh_with_atlas(
                cpos, mesh_res.value(), active_atlas_uvs);
            if (!remapped.has_value()) {
                needs_atlas_rebuild = true;
                break;
            }
            updates.push_back(std::move(*remapped));
        }
    }

    if (needs_atlas_rebuild) {
        start_viewport_mesh_job_for_bounds(loaded_3d_min, loaded_3d_max);
        return;
    }

    if (streaming_scene_initialized && streaming_atlas_ != nullptr) {
        Stream3DBatch patch{};
        patch.reset_scene = false;
        patch.atlas_w = streaming_atlas_->width();
        patch.atlas_h = streaming_atlas_->height();
        patch.atlas_texture_count = streaming_atlas_->texture_count();
        const auto dirty = streaming_atlas_->take_dirty_rows();
        if (dirty.valid()) {
            patch.dirty_y_start = dirty.y_start;
            patch.dirty_y_height = dirty.y_height;
            const std::size_t row_bytes = static_cast<std::size_t>(streaming_atlas_->width()) * 4ULL;
            const std::size_t off = static_cast<std::size_t>(dirty.y_start) * row_bytes;
            const std::size_t len = static_cast<std::size_t>(dirty.y_height) * row_bytes;
            patch.atlas_rgba_slice.assign(
                streaming_atlas_->rgba().begin() + static_cast<std::ptrdiff_t>(off),
                streaming_atlas_->rgba().begin() + static_cast<std::ptrdiff_t>(off + len));
        }
        patch.chunks = std::move(updates);
        {
            std::lock_guard lock(job.mutex);
            job.stream_batches.push_back(std::move(patch));
        }
        return;
    }

    for (auto& u : updates) {
        pending_chunk_updates.push_back(std::move(u));
    }
}

std::pair<mmep::world::BlockPos, mmep::world::BlockPos> AppState::resolve_hd_screenshot_bounds(
    const mmep::render::VoxelRenderer& renderer) const noexcept {
    if (hd_screenshot.target_bounds == HdScreenshotTargetBounds::SelectionBox) {
        return normalized_selection();
    }
    const auto stats = renderer.scene_stats();
    if (stats.has_geometry_bounds) {
        return {stats.geometry_min, stats.geometry_max};
    }
    if (has_loaded_3d_bounds) {
        return {loaded_3d_min, loaded_3d_max};
    }
    return normalized_selection();
}

void AppState::preview_hd_screenshot_camera(const mmep::render::VoxelRenderer& renderer) {
    hd_screenshot.show_frame_overlay = true;
    if (hd_screenshot.camera_mode == HdScreenshotCameraMode::CurrentView) {
        if (viewport_mode == ViewportMode::Map2D) {
            set_viewport_mode(ViewportMode::Perspective3D);
        }
        return;
    }
    const auto [lo, hi] = resolve_hd_screenshot_bounds(renderer);
    const std::uint32_t w = std::clamp<std::uint32_t>(hd_screenshot.width, 64U, 8192U);
    const std::uint32_t h = std::clamp<std::uint32_t>(hd_screenshot.height, 64U, 8192U);
    const float aspect = static_cast<float>(w) / static_cast<float>(h);

    if (hd_screenshot.camera_mode == HdScreenshotCameraMode::IndevAutoFit) {
        set_viewport_mode(ViewportMode::IsometricIndev);
        camera.snap_to_indev_isometric();
        if (hd_screenshot.ind_quarter_turn != 0) {
            camera.rotate_iso_90(hd_screenshot.ind_quarter_turn);
        }
        camera.fit_box_ortho(lo, hi, aspect, 1.04);
    } else if (hd_screenshot.camera_mode == HdScreenshotCameraMode::TopDownOrtho) {
        set_viewport_mode(ViewportMode::TopDownOrtho3D);
        camera.set_top_down_yaw_deg(static_cast<double>(hd_screenshot.ind_quarter_turn) * 90.0);
        camera.fit_box_ortho(lo, hi, aspect, 1.03);
    }
}

void AppState::execute_fill_selection() {
    if (session == nullptr) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой операции.");
            return;
        }
    }

    const auto [raw_lo, raw_hi] = normalized_selection();
    bool y_clamped = false;
    const auto [lo, hi] = clamp_box_to_session_y(*session, raw_lo, raw_hi, &y_clamped);
    if (lo.y > hi.y) {
        log_status(StatusSeverity::Warning, "Выделение полностью вне диапазона высот измерения.");
        return;
    }
    if (y_clamped) {
        log_status(
            StatusSeverity::Info,
            "Диапазон Y автоматически адаптирован к высоте измерения (" +
                std::to_string(lo.y) + ".." + std::to_string(hi.y) + ").");
    }

    const mmep::world::BlockState state = build_active_block_state();
    if (auto v = mmep::world::normalize_and_validate_resource_id(state.id); !v) {
        log_status(StatusSeverity::Error, "Некорректный ID блока «" + active_block_id + "»: " + v.error().message);
        return;
    }
    const std::string display_key = state.display_key();
    const mmep::world::RuntimeStateId state_id = session->block_interner().intern(state);

    // Перед крупной операцией (> 128 чанков) создаём страховочный авто-снимок, если есть правки
    const std::int64_t sel_chunks_est =
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.x) - mmep::world::block_to_chunk(lo.x) + 1) *
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.z) - mmep::world::block_to_chunk(lo.z) + 1);
    if (autosave_enabled && sel_chunks_est > 128 && session->dirty_chunk_count() > 0) {
        run_manual_autosave_now(true);
    }

    const unsigned int threads = resolved_worker_thread_count();
    mmep::world::WorldSession* session_ptr = session.get();
    const std::vector<mmep::world::ChunkPos> existing_copy = world_existing_chunks;

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = false;
        job.is_bulk_edit = true;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = 0;
        job.post_edit_remesh_needed = false;
        job.post_edit_refresh_map = false;
        job.stage = "Заполнение (" + display_key + ") в " + std::to_string(threads) + " потоков...";
    }

    worker_thread_ = std::thread([this, session_ptr, lo, hi, state_id, display_key, threads, existing_copy]() {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::world::BulkEditOptions b_opts{};
        b_opts.thread_count = threads;
        b_opts.record_undo = true;
        b_opts.existing_chunks_filter = existing_copy.empty() ? nullptr : &existing_copy;
        b_opts.cancel_flag = &job.cancel_requested;
        b_opts.on_progress = [this, &display_key](std::size_t done, std::size_t total, std::size_t changed) {
            std::lock_guard lock(job.mutex);
            job.progress_done = done;
            job.progress_total = total;
            job.stage = "Заполнение (" + display_key + "): " +
                        std::to_string(done) + " / " + std::to_string(total) +
                        " ч. (" + std::to_string(changed) + " бл.)";
            wake_ui_loop();
        };

        auto res = session_ptr->fill_box_parallel(lo, hi, state_id, b_opts);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

        std::lock_guard lock(job.mutex);
        if (!res) {
            job.completion_severity = StatusSeverity::Error;
            job.completion_message = "Ошибка заполнения: " + res.error().message;
        } else if (res.value().cancelled) {
            job.completion_severity = StatusSeverity::Info;
            job.completion_message = "Заполнение отменено пользователем (изменения откачены).";
        } else {
            const auto& st = res.value();
            job.completion_severity = (st.chunks_skipped_errors > 0 && st.blocks_changed == 0)
                ? StatusSeverity::Warning
                : StatusSeverity::Success;
            job.completion_message =
                "Заполнение (" + display_key + ") за " + std::to_string(ms) + " мс (" +
                std::to_string(threads) + " пот.): изменено " +
                std::to_string(st.blocks_changed) + " бл. в " +
                std::to_string(st.chunks_touched) + " ч." +
                (st.chunks_skipped_errors > 0
                     ? (" [пропущено битых ч.: " + std::to_string(st.chunks_skipped_errors) + "]")
                     : "");
            if (st.blocks_changed > 0) {
                job.post_edit_remesh_needed = true;
                job.post_edit_refresh_map = true;
                job.post_edit_lo = lo;
                job.post_edit_hi = hi;
            }
        }
        job.running = false;
        job.worker_finished = true;
        job.is_bulk_edit = false;
        job.stage.clear();
        job.has_completion_notice = true;
        wake_ui_loop();
    });
}

void AppState::execute_clear_selection() {
    if (session == nullptr) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой операции.");
            return;
        }
    }

    const auto [raw_lo, raw_hi] = normalized_selection();
    bool y_clamped = false;
    const auto [lo, hi] = clamp_box_to_session_y(*session, raw_lo, raw_hi, &y_clamped);
    if (lo.y > hi.y) {
        log_status(StatusSeverity::Warning, "Выделение полностью вне диапазона высот измерения.");
        return;
    }
    if (y_clamped) {
        log_status(
            StatusSeverity::Info,
            "Диапазон Y автоматически адаптирован к высоте измерения (" +
                std::to_string(lo.y) + ".." + std::to_string(hi.y) + ").");
    }
    const std::int64_t sel_chunks_est =
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.x) - mmep::world::block_to_chunk(lo.x) + 1) *
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.z) - mmep::world::block_to_chunk(lo.z) + 1);
    if (autosave_enabled && sel_chunks_est > 128 && session->dirty_chunk_count() > 0) {
        run_manual_autosave_now(true);
    }
    const unsigned int threads = resolved_worker_thread_count();
    mmep::world::WorldSession* session_ptr = session.get();
    const std::vector<mmep::world::ChunkPos> existing_copy = world_existing_chunks;

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = false;
        job.is_bulk_edit = true;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = 0;
        job.post_edit_remesh_needed = false;
        job.post_edit_refresh_map = false;
        job.stage = "Очистка области (Воздух) в " + std::to_string(threads) + " потоков...";
    }

    worker_thread_ = std::thread([this, session_ptr, lo, hi, threads, existing_copy]() {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::world::BulkEditOptions b_opts{};
        b_opts.thread_count = threads;
        b_opts.record_undo = true;
        b_opts.existing_chunks_filter = existing_copy.empty() ? nullptr : &existing_copy;
        b_opts.cancel_flag = &job.cancel_requested;
        b_opts.on_progress = [this](std::size_t done, std::size_t total, std::size_t changed) {
            std::lock_guard lock(job.mutex);
            job.progress_done = done;
            job.progress_total = total;
            job.stage = "Очистка (Воздух): " + std::to_string(done) + " / " +
                        std::to_string(total) + " ч. (" + std::to_string(changed) + " бл.)";
            wake_ui_loop();
        };

        auto res = session_ptr->fill_box_parallel(lo, hi, mmep::world::kAirStateId, b_opts);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

        std::lock_guard lock(job.mutex);
        if (!res) {
            job.completion_severity = StatusSeverity::Error;
            job.completion_message = "Ошибка очистки: " + res.error().message;
        } else if (res.value().cancelled) {
            job.completion_severity = StatusSeverity::Info;
            job.completion_message = "Очистка отменена пользователем (изменения откачены).";
        } else {
            const auto& st = res.value();
            job.completion_severity = (st.chunks_skipped_errors > 0 && st.blocks_changed == 0)
                ? StatusSeverity::Warning
                : StatusSeverity::Success;
            job.completion_message =
                "Очистка области за " + std::to_string(ms) + " мс (" +
                std::to_string(threads) + " пот.): удалено " +
                std::to_string(st.blocks_changed) + " бл. в " +
                std::to_string(st.chunks_touched) + " ч." +
                (st.chunks_skipped_errors > 0
                     ? (" [пропущено битых ч.: " + std::to_string(st.chunks_skipped_errors) + "]")
                     : "");
            if (st.blocks_changed > 0) {
                job.post_edit_remesh_needed = true;
                job.post_edit_refresh_map = true;
                job.post_edit_lo = lo;
                job.post_edit_hi = hi;
            }
        }
        job.running = false;
        job.worker_finished = true;
        job.is_bulk_edit = false;
        job.stage.clear();
        job.has_completion_notice = true;
        wake_ui_loop();
    });
}

void AppState::execute_replace_selection() {
    if (session == nullptr) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой операции.");
            return;
        }
    }

    const auto [raw_lo, raw_hi] = normalized_selection();
    const auto [lo, hi] = clamp_box_to_session_y(*session, raw_lo, raw_hi);
    const std::string from_id_str = normalize_block_id(replace_target_block_id);
    if (auto vf = mmep::world::normalize_and_validate_resource_id(from_id_str); !vf) {
        log_status(StatusSeverity::Error, "Некорректный ID исходного блока: " + vf.error().message);
        return;
    }
    const mmep::world::RuntimeStateId exact_from_id = session->block_interner().intern_simple(from_id_str);
    const mmep::world::BlockState to_state = build_active_block_state();
    if (auto vt = mmep::world::normalize_and_validate_resource_id(to_state.id); !vt) {
        log_status(StatusSeverity::Error, "Некорректный ID целевого блока: " + vt.error().message);
        return;
    }
    const std::string to_key = to_state.display_key();
    const mmep::world::RuntimeStateId to_id = session->block_interner().intern(to_state);
    const bool match_any_props = replace_match_any_state;

    const unsigned int threads = resolved_worker_thread_count();
    mmep::world::WorldSession* session_ptr = session.get();
    const std::vector<mmep::world::ChunkPos> existing_copy = world_existing_chunks;

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = false;
        job.is_bulk_edit = true;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = 0;
        job.post_edit_remesh_needed = false;
        job.post_edit_refresh_map = false;
        job.stage = "Замена " + from_id_str + " -> " + to_key + " (" + std::to_string(threads) + " пот.)...";
    }

    worker_thread_ = std::thread(
        [this, session_ptr, lo, hi, from_id_str, exact_from_id, to_key, to_id, match_any_props, threads, existing_copy]() {
            const auto t0 = std::chrono::steady_clock::now();
            mmep::world::BulkEditOptions b_opts{};
            b_opts.thread_count = threads;
            b_opts.record_undo = true;
            b_opts.existing_chunks_filter = existing_copy.empty() ? nullptr : &existing_copy;
            b_opts.cancel_flag = &job.cancel_requested;
            b_opts.on_progress = [this, &from_id_str, &to_key](std::size_t done, std::size_t total, std::size_t changed) {
                std::lock_guard lock(job.mutex);
                job.progress_done = done;
                job.progress_total = total;
                job.stage = "Замена " + from_id_str + " -> " + to_key + ": " +
                            std::to_string(done) + " / " + std::to_string(total) +
                            " ч. (" + std::to_string(changed) + " бл.)";
                wake_ui_loop();
            };

            const auto& interner = session_ptr->block_interner();
            auto pred = [&, exact_from_id, match_any_props](mmep::world::RuntimeStateId sid) -> bool {
                if (!match_any_props) {
                    return sid == exact_from_id;
                }
                return interner.get(sid).id == from_id_str;
            };

            auto res = session_ptr->replace_matching_box_parallel(lo, hi, pred, to_id, b_opts);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();

            std::lock_guard lock(job.mutex);
            if (!res) {
                job.completion_severity = StatusSeverity::Error;
                job.completion_message = "Ошибка замены: " + res.error().message;
            } else if (res.value().cancelled) {
                job.completion_severity = StatusSeverity::Info;
                job.completion_message = "Замена отменена пользователем (изменения откачены).";
            } else {
                const auto& st = res.value();
                job.completion_severity = (st.chunks_skipped_errors > 0 && st.blocks_changed == 0)
                    ? StatusSeverity::Warning
                    : StatusSeverity::Success;
                job.completion_message =
                    "Замена (" + from_id_str + " -> " + to_key + ") за " + std::to_string(ms) +
                    " мс (" + std::to_string(threads) + " пот.): изменено " +
                    std::to_string(st.blocks_changed) + " бл. в " +
                    std::to_string(st.chunks_touched) + " ч." +
                    (st.chunks_skipped_errors > 0
                         ? (" [пропущено битых ч.: " + std::to_string(st.chunks_skipped_errors) + "]")
                         : "");
                if (st.blocks_changed > 0) {
                    job.post_edit_remesh_needed = true;
                    job.post_edit_refresh_map = true;
                    job.post_edit_lo = lo;
                    job.post_edit_hi = hi;
                }
            }
            job.running = false;
            job.worker_finished = true;
            job.is_bulk_edit = false;
            job.stage.clear();
            job.has_completion_notice = true;
            wake_ui_loop();
        });
}

void AppState::execute_set_biome_selection() {
    if (session == nullptr) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой операции.");
            return;
        }
    }

    const auto [lo, hi] = normalized_selection();
    const std::string biome_str = normalize_block_id(active_biome_id);
    const mmep::world::BiomeId biome_id = session->biome_interner().intern(biome_str);
    const unsigned int threads = resolved_worker_thread_count();
    mmep::world::WorldSession* session_ptr = session.get();
    const std::vector<mmep::world::ChunkPos> existing_copy = world_existing_chunks;

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = false;
        job.is_bulk_edit = true;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = 0;
        job.post_edit_remesh_needed = false;
        job.post_edit_refresh_map = false;
        job.stage = "Назначение биома " + biome_str + " (" + std::to_string(threads) + " пот.)...";
    }

    worker_thread_ = std::thread([this, session_ptr, lo, hi, biome_id, biome_str, threads, existing_copy]() {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::world::BulkEditOptions b_opts{};
        b_opts.thread_count = threads;
        b_opts.record_undo = true;
        b_opts.existing_chunks_filter = existing_copy.empty() ? nullptr : &existing_copy;
        b_opts.cancel_flag = &job.cancel_requested;
        b_opts.on_progress = [this, &biome_str](std::size_t done, std::size_t total, std::size_t) {
            std::lock_guard lock(job.mutex);
            job.progress_done = done;
            job.progress_total = total;
            job.stage = "Биом " + biome_str + ": " + std::to_string(done) + " / " + std::to_string(total) + " ч.";
            wake_ui_loop();
        };

        auto res = session_ptr->set_biome_box_parallel(lo, hi, biome_id, b_opts);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

        std::lock_guard lock(job.mutex);
        if (!res) {
            job.completion_severity = StatusSeverity::Error;
            job.completion_message = "Ошибка назначения биома: " + res.error().message;
        } else if (res.value().cancelled) {
            job.completion_severity = StatusSeverity::Info;
            job.completion_message = "Назначение биома отменено пользователем.";
        } else {
            const auto& st = res.value();
            job.completion_severity = (st.chunks_skipped_errors > 0 && st.blocks_changed == 0)
                ? StatusSeverity::Warning
                : StatusSeverity::Success;
            job.completion_message =
                "Биом (" + biome_str + ") задан за " + std::to_string(ms) + " мс: чанков " +
                std::to_string(st.chunks_touched) +
                (st.chunks_skipped_errors > 0
                     ? (" [пропущено битых ч.: " + std::to_string(st.chunks_skipped_errors) + "]")
                     : "");
            if (st.blocks_changed > 0) {
                job.post_edit_remesh_needed = true;
                job.post_edit_refresh_map = true;
                job.post_edit_lo = lo;
                job.post_edit_hi = hi;
            }
        }
        job.running = false;
        job.worker_finished = true;
        job.is_bulk_edit = false;
        job.stage.clear();
        job.has_completion_notice = true;
        wake_ui_loop();
    });
}

void AppState::execute_quick_clean_selection(int preset) {
    if (session == nullptr) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой операции.");
            return;
        }
    }

    const auto [raw_lo, raw_hi] = normalized_selection();
    bool y_clamped = false;
    const auto [lo, hi] = clamp_box_to_session_y(*session, raw_lo, raw_hi, &y_clamped);
    if (lo.y > hi.y) {
        log_status(StatusSeverity::Warning, "Выделение полностью вне диапазона высот измерения.");
        return;
    }
    if (y_clamped) {
        log_status(
            StatusSeverity::Info,
            "Диапазон Y автоматически адаптирован к высоте измерения (" +
                std::to_string(lo.y) + ".." + std::to_string(hi.y) + ").");
    }
    const std::int64_t sel_chunks_est =
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.x) - mmep::world::block_to_chunk(lo.x) + 1) *
        static_cast<std::int64_t>(mmep::world::block_to_chunk(hi.z) - mmep::world::block_to_chunk(lo.z) + 1);
    if (autosave_enabled && sel_chunks_est > 128 && session->dirty_chunk_count() > 0) {
        run_manual_autosave_now(true);
    }
    const unsigned int threads = resolved_worker_thread_count();
    mmep::world::WorldSession* session_ptr = session.get();
    const std::vector<mmep::world::ChunkPos> existing_copy = world_existing_chunks;
    const std::string label =
        (preset == 0) ? "Осушение (вода и лава)"
                      : ((preset == 1) ? "Очистка растительности" : "Очистка снега");

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = false;
        job.is_bulk_edit = true;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.progress_done = 0;
        job.progress_total = 0;
        job.post_edit_remesh_needed = false;
        job.post_edit_refresh_map = false;
        job.stage = label + " в " + std::to_string(threads) + " потоков...";
    }

    worker_thread_ = std::thread([this, session_ptr, lo, hi, preset, label, threads, existing_copy]() {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::world::BulkEditOptions b_opts{};
        b_opts.thread_count = threads;
        b_opts.record_undo = true;
        b_opts.existing_chunks_filter = existing_copy.empty() ? nullptr : &existing_copy;
        b_opts.cancel_flag = &job.cancel_requested;
        b_opts.on_progress = [this, &label](std::size_t done, std::size_t total, std::size_t changed) {
            std::lock_guard lock(job.mutex);
            job.progress_done = done;
            job.progress_total = total;
            job.stage = label + ": " + std::to_string(done) + " / " + std::to_string(total) +
                        " ч. (" + std::to_string(changed) + " бл.)";
            wake_ui_loop();
        };

        const auto& interner = session_ptr->block_interner();
        auto pred = [&, preset](mmep::world::RuntimeStateId sid) -> bool {
            if (sid == mmep::world::kAirStateId) {
                return false;
            }
            const std::string_view id = interner.get(sid).id;
            if (preset == 0) {
                return id == "minecraft:water" || id == "minecraft:lava" ||
                       id == "minecraft:bubble_column" || id == "minecraft:seagrass" ||
                       id == "minecraft:tall_seagrass" || id == "minecraft:kelp" ||
                       id == "minecraft:kelp_plant";
            }
            if (preset == 1) {
                return classify_block_category(id) == BlockCategory::Plants;
            }
            return id == "minecraft:snow" || id == "minecraft:snow_block" || id == "minecraft:powder_snow";
        };

        auto res = session_ptr->replace_matching_box_parallel(lo, hi, pred, mmep::world::kAirStateId, b_opts);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

        std::lock_guard lock(job.mutex);
        if (!res) {
            job.completion_severity = StatusSeverity::Error;
            job.completion_message = "Ошибка операции \"" + label + "\": " + res.error().message;
        } else if (res.value().cancelled) {
            job.completion_severity = StatusSeverity::Info;
            job.completion_message = label + " отменено пользователем.";
        } else {
            const auto& st = res.value();
            job.completion_severity = (st.chunks_skipped_errors > 0 && st.blocks_changed == 0)
                ? StatusSeverity::Warning
                : StatusSeverity::Success;
            job.completion_message =
                label + " за " + std::to_string(ms) + " мс: удалено " +
                std::to_string(st.blocks_changed) + " бл. в " +
                std::to_string(st.chunks_touched) + " ч." +
                (st.chunks_skipped_errors > 0
                     ? (" [пропущено битых ч.: " + std::to_string(st.chunks_skipped_errors) + "]")
                     : "");
            if (st.blocks_changed > 0) {
                job.post_edit_remesh_needed = true;
                job.post_edit_refresh_map = true;
                job.post_edit_lo = lo;
                job.post_edit_hi = hi;
            }
        }
        job.running = false;
        job.worker_finished = true;
        job.is_bulk_edit = false;
        job.stage.clear();
        job.has_completion_notice = true;
        wake_ui_loop();
    });
}

void AppState::perform_undo() {
    if (session == nullptr || is_job_running() || !session->can_undo()) {
        return;
    }
    auto res = session->undo();
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка Undo: " + res.error().message);
        return;
    }
    log_status(StatusSeverity::Info, "Отмена (Undo) выполнена.");
    if (has_loaded_3d_scene) {
        const auto& touched = session->last_undo_redo_chunks();
        if (!touched.empty()) {
            remesh_chunks_incremental(touched);
        } else if (has_loaded_3d_bounds) {
            remesh_dirty_bounds(loaded_3d_min, loaded_3d_max);
        }
    }
}

void AppState::perform_redo() {
    if (session == nullptr || is_job_running() || !session->can_redo()) {
        return;
    }
    auto res = session->redo();
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка Redo: " + res.error().message);
        return;
    }
    log_status(StatusSeverity::Info, "Повтор (Redo) выполнен.");
    if (has_loaded_3d_scene) {
        const auto& touched = session->last_undo_redo_chunks();
        if (!touched.empty()) {
            remesh_chunks_incremental(touched);
        } else if (has_loaded_3d_bounds) {
            remesh_dirty_bounds(loaded_3d_min, loaded_3d_max);
        }
    }
}

void AppState::save_world_changes(bool confirm_direct_overwrite) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме Read-Only, сохранение недоступно.");
        return;
    }
    if (session->dirty_chunk_count() == 0) {
        log_status(StatusSeverity::Info, "Нет несохраненных изменений.");
        return;
    }

    auto res = session->save_dirty_chunks(confirm_direct_overwrite);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка сохранения мира: " + res.error().message);
        return;
    }

    const auto& s = res.value();
    const auto root = current_autosave_world_root();
    if (!root.empty()) {
        mmep::world::clear_autosave_snapshot(root);
    }
    pending_autosave_recovery.reset();
    show_autosave_restore_modal = false;
    autosave_had_dirty_chunks = false;
    last_autosaved_revision = session->edit_revision();
    last_autosave_time = std::chrono::steady_clock::now();
    refresh_global_autosaves();

    record_world_history(
        "Сохранение в мир",
        "Регионов: " + std::to_string(s.regions_written) + ", бэкапов: " + std::to_string(s.backups_created),
        0,
        s.chunks_written);

    std::ostringstream oss;
    oss << "Мир сохранен: регионов " << s.regions_written
        << ", чанков " << s.chunks_written
        << ", бэкапов (.mmep.bak) " << s.backups_created;
    log_status(StatusSeverity::Success, oss.str());
}

void AppState::save_world_as_copy(const std::filesystem::path& dest_world_dir) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    if (dest_world_dir.empty()) {
        return;
    }
    auto res = session->save_as_world_copy(dest_world_dir);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка сохранения копии мира: " + res.error().message);
        return;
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
}

void AppState::autofit_selection_y_to_blocks() {
    if (session == nullptr) {
        return;
    }
    if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи для расчёта высоты Y.");
        return;
    }

    const auto [lo, hi] = normalized_selection();
    const bool is_nether = (session->dimension().id == "minecraft:the_nether");

    std::int32_t found_min_y = std::numeric_limits<std::int32_t>::max();
    std::int32_t found_max_y = std::numeric_limits<std::int32_t>::min();
    if (probe_box_non_air_y(*session, lo.x, hi.x, lo.z, hi.z, is_nether, found_min_y, found_max_y, 256)) {
        selection_min.y = found_min_y;
        selection_max.y = std::max(found_max_y, found_min_y);
        world_bounds_min_y = std::min(world_bounds_min_y, found_min_y);
        world_bounds_max_y = std::max(world_bounds_max_y, found_max_y);
        log_status(
            StatusSeverity::Success,
            "Высота выделения пересчитана по блокам (минуя воздух): Y:[" +
                std::to_string(selection_min.y) + ".." + std::to_string(selection_max.y) + "]");
        return;
    }

    // Для гигантских областей (>256 чанков) используем карту высот 2D-карты
    if (auto surf_range = map_2d_meta.surface_y_range_in_box(lo.x, lo.z, hi.x, hi.z)) {
        selection_min.y = std::min(world_bounds_min_y, surf_range->first);
        selection_max.y = surf_range->second;
        world_bounds_max_y = std::max(world_bounds_max_y, surf_range->second);
        log_status(
            StatusSeverity::Info,
            "Высота крупной области обновлена по карте высот (минуя воздух): Y:[" +
                std::to_string(selection_min.y) + ".." + std::to_string(selection_max.y) + "]");
        return;
    }

    log_status(StatusSeverity::Warning, "В выделенной области не найдено невоздушных блоков.");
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

std::filesystem::path AppState::autosave_world_root_for(
    const std::filesystem::path& world_dir,
    std::string_view dim_id) const {
    if (world_dir.empty()) {
        return {};
    }
    const std::filesystem::path base =
        !settings.autosave_custom_dir.empty()
            ? mmep::io::path_from_utf8(settings.autosave_custom_dir)
            : resolve_autosave_root_dir();
    return base / mmep::io::path_from_utf8(make_autosave_dir_key(world_dir, dim_id));
}

std::filesystem::path AppState::current_autosave_world_root() const {
    if (session == nullptr || current_world_dir.empty()) {
        return {};
    }
    return autosave_world_root_for(current_world_dir, session->dimension().id);
}

std::vector<AutosaveVersionEntry> AppState::scan_autosave_versions_for_active() const {
    std::vector<AutosaveVersionEntry> out;
    const auto root = current_autosave_world_root();
    if (root.empty() || session == nullptr) {
        return out;
    }
    const std::string& dim_id = session->dimension().id;
    std::error_code ec;

    auto try_add = [&](const std::filesystem::path& dir, std::string kind_label) {
        auto res = mmep::world::inspect_autosave_snapshot(dir);
        if (res && res.value().has_value()) {
            const auto& info = *res.value();
            if ((info.dimension_id.empty() || info.dimension_id == dim_id) && !info.chunks.empty()) {
                out.push_back(AutosaveVersionEntry{dir, std::move(kind_label), info});
            }
        }
    };

    // 1. Обратная совместимость со снимком в корневой папке мира
    try_add(root, "Автосохранение");

    // 2. Кольцевые версии и quit-сеанс (в стиле Blender)
    if (std::filesystem::is_directory(root, ec) && !ec) {
        for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
            if (ec) {
                break;
            }
            if (!entry.is_directory(ec) || ec) {
                continue;
            }
            const std::string name = mmep::io::path_to_utf8(entry.path().filename());
            if (name == "quit") {
                try_add(entry.path(), "Последний сеанс (выход)");
            } else if (name.starts_with("autosave_")) {
                try_add(entry.path(), "Автосохранение");
            }
        }
    }

    std::sort(out.begin(), out.end(), [](const AutosaveVersionEntry& a, const AutosaveVersionEntry& b) {
        return a.info.saved_at_unix > b.info.saved_at_unix;
    });
    return out;
}

void AppState::refresh_recovery_versions() {
    recovery_versions = scan_autosave_versions_for_active();
}

void AppState::tick_autosave() {
    if (!autosave_enabled ||
        autosave_interval_sec <= 0 ||
        session == nullptr ||
        is_job_running() ||
        session->is_read_only() ||
        show_autosave_restore_modal ||
        pending_autosave_recovery.has_value()) {
        return;
    }

    const std::size_t dirty = session->dirty_chunk_count();
    const std::uint64_t rev = session->edit_revision();
    const auto now = std::chrono::steady_clock::now();
    if (dirty == 0) {
        autosave_had_dirty_chunks = false;
        last_autosaved_revision = rev;
        last_autosave_time = now;
        return;
    }
    // Как в Blender: если с прошлого снимка НЕ было новых правок — ничего лишнего на диск не пишем!
    if (rev == last_autosaved_revision) {
        last_autosave_time = now;
        return;
    }
    if (!autosave_had_dirty_chunks) {
        autosave_had_dirty_chunks = true;
        last_autosave_time = now;
        return;
    }

    if (session->has_active_transaction() || is_job_running() || viewport_brush_dragging) {
        return;
    }

    const auto elapsed_sec =
        std::chrono::duration_cast<std::chrono::seconds>(now - last_autosave_time).count();
    if (elapsed_sec < autosave_interval_sec) {
        return;
    }

    // Тихое фоновое автосохранение без спама в строке состояния (как в Blender)
    run_manual_autosave_now(true);
}

void AppState::run_manual_autosave_now(bool quiet) {
    if (session == nullptr || session->is_read_only()) {
        return;
    }
    if (session->has_active_transaction() || is_job_running()) {
        if (!quiet) {
            log_status(StatusSeverity::Warning, "Невозможно выполнить автосохранение во время активной операции.");
        }
        return;
    }
    if (session->dirty_chunk_count() == 0) {
        last_autosave_time = std::chrono::steady_clock::now();
        last_autosaved_revision = session->edit_revision();
        if (!quiet) {
            log_status(StatusSeverity::Info, "Автосохранение не требуется: нет несохранённых правок.");
        }
        return;
    }

    const auto t0 = std::chrono::steady_clock::now();
    const std::int64_t now_unix = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());

    if (autosave_write_directly_to_world) {
        save_world_changes(true);
        last_autosave_time = std::chrono::steady_clock::now();
        last_autosave_label = format_unix_time_hms(now_unix) + " (в мир)";
        return;
    }

    const auto root = current_autosave_world_root();
    if (root.empty()) {
        return;
    }

    // Находим самый свежий предыдущий снимок для инкрементального переиспользования нетронутых чанков (экономия SSD)
    std::filesystem::path prev_snap_dir;
    {
        std::error_code pec;
        if (std::filesystem::is_directory(root, pec) && !pec) {
            for (const auto& entry : std::filesystem::directory_iterator(root, pec)) {
                if (pec) break;
                if (entry.is_directory(pec) && !pec) {
                    const std::string name = mmep::io::path_to_utf8(entry.path().filename());
                    if (name.starts_with("autosave_") &&
                        (prev_snap_dir.empty() || entry.path() > prev_snap_dir)) {
                        prev_snap_dir = entry.path();
                    }
                }
            }
        }
    }

    const std::filesystem::path snap_dir = root / ("autosave_" + std::to_string(now_unix));

    auto res = session->write_autosave_snapshot(snap_dir, prev_snap_dir);
    last_autosave_time = std::chrono::steady_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        last_autosave_time - t0)
                        .count();
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка автосохранения: " + res.error().message);
        return;
    }

    // Сохраняем метаданные мира рядом со снимком для списка автосейвов на Стартовом экране
    {
        nlohmann::json meta = {
            {"world_name", mmep::io::path_to_utf8(current_world_dir.filename())},
            {"world_dir", mmep::io::path_to_utf8(current_world_dir)},
            {"dimension_id", session->dimension().id},
        };
        const std::string dumped = meta.dump(2);
        const std::span<const std::uint8_t> raw(
            reinterpret_cast<const std::uint8_t*>(dumped.data()), dumped.size());
        (void)mmep::io::write_file_atomic_durable(root / "world_meta.json", raw);
    }

    last_autosaved_revision = session->edit_revision();
    last_autosave_label = format_unix_time_hms(now_unix);

    // Кольцевая очистка старых автосохранений (оставляем не более autosave_max_versions, как в Blender)
    std::error_code ec;
    std::vector<std::filesystem::path> autosave_dirs;
    if (std::filesystem::is_directory(root, ec) && !ec) {
        for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
            if (ec) {
                break;
            }
            if (entry.is_directory(ec) && !ec) {
                const std::string name = mmep::io::path_to_utf8(entry.path().filename());
                if (name.starts_with("autosave_")) {
                    autosave_dirs.push_back(entry.path());
                }
            }
        }
    }
    std::sort(autosave_dirs.begin(), autosave_dirs.end(), std::greater<>());
    const std::size_t keep = static_cast<std::size_t>(std::clamp(autosave_max_versions, 1, 20));
    for (std::size_t i = keep; i < autosave_dirs.size(); ++i) {
        mmep::world::clear_autosave_snapshot(autosave_dirs[i]);
    }

    spdlog::info(
        "Автосохранение (Blender-версия {}): {} ч. за {} мс",
        mmep::io::path_to_utf8(snap_dir.filename()),
        res.value(),
        ms);
    if (!quiet) {
        log_status(
            StatusSeverity::Success,
            "Снимок автосохранения записан: " + std::to_string(res.value()) + " ч. (" +
                std::to_string(ms) + " мс)");
    }
}

void AppState::flush_emergency_autosave_on_exit() {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    }
    cancel_and_join_map_worker();
    if (is_job_running()) {
        return;
    }

    stash_active_doc();
    for (auto& doc_ptr : open_docs) {
        auto& doc = *doc_ptr;
        if (!autosave_enabled ||
            autosave_write_directly_to_world ||
            doc.session == nullptr ||
            doc.session->is_read_only() ||
            doc.pending_autosave_recovery.has_value()) {
            continue;
        }
        if (doc.session->has_active_transaction()) {
            doc.session->commit_transaction();
        }
        const auto root = autosave_world_root_for(doc.world_dir, doc.session->dimension().id);
        if (root.empty()) {
            continue;
        }
        if (doc.session->dirty_chunk_count() > 0) {
            std::filesystem::path latest_auto;
            std::error_code pec;
            if (std::filesystem::is_directory(root, pec) && !pec) {
                for (const auto& entry : std::filesystem::directory_iterator(root, pec)) {
                    if (pec) break;
                    if (entry.is_directory(pec) && !pec) {
                        const std::string name = mmep::io::path_to_utf8(entry.path().filename());
                        if (name.starts_with("autosave_") &&
                            (latest_auto.empty() || entry.path() > latest_auto)) {
                            latest_auto = entry.path();
                        }
                    }
                }
            }
            auto res = doc.session->write_autosave_snapshot(root / "quit", latest_auto);
            if (res) {
                nlohmann::json meta = {
                    {"world_name", doc.display_name},
                    {"world_dir", mmep::io::path_to_utf8(doc.world_dir)},
                    {"dimension_id", doc.session->dimension().id},
                };
                const std::string dumped = meta.dump(2);
                const std::span<const std::uint8_t> raw(
                    reinterpret_cast<const std::uint8_t*>(dumped.data()), dumped.size());
                (void)mmep::io::write_file_atomic_durable(root / "world_meta.json", raw);
                spdlog::info(
                    "Quit-снимок при выходе ({}): {} чанков",
                    doc.display_name,
                    res.value());
            }
        }
    }
}

void AppState::restore_autosave_from_dir(const std::filesystem::path& snap_dir) {
    if (session == nullptr || session->is_read_only() || snap_dir.empty()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи для восстановления.");
        return;
    }

    auto res = session->restore_autosave_snapshot(snap_dir);
    show_autosave_restore_modal = false;
    show_recovery_browser_modal = false;
    if (!res) {
        log_status(
            StatusSeverity::Error,
            "Не удалось восстановить автосохранение: " + res.error().message);
        return;
    }

    pending_autosave_recovery.reset();
    autosave_had_dirty_chunks = (session->dirty_chunk_count() > 0);
    last_autosaved_revision = session->edit_revision();
    last_autosave_time = std::chrono::steady_clock::now();
    log_status(
        StatusSeverity::Success,
        "Восстановлено из автосохранения: " + std::to_string(res.value()) +
            " чанков. Нажмите «Сохранить» (Ctrl+S), чтобы записать их в мир.");

    if (viewport_mode != ViewportMode::Map2D || has_loaded_3d_scene) {
        map_2d_dirty_needs_refresh = true;
        start_viewport_mesh_around_camera(false);
    } else if (!world_existing_chunks.empty()) {
        map_2d_dirty_needs_refresh = false;
        start_map_2d_job();
    }
}

void AppState::recover_last_session() {
    refresh_recovery_versions();
    if (recovery_versions.empty()) {
        log_status(StatusSeverity::Info, "Для этого мира нет доступных автосохранений.");
        return;
    }
    restore_autosave_from_dir(recovery_versions.front().dir);
}

void AppState::restore_pending_autosave() {
    if (!pending_autosave_recovery.has_value()) {
        show_autosave_restore_modal = false;
        return;
    }
    restore_autosave_from_dir(pending_autosave_recovery->dir);
}

void AppState::discard_pending_autosave() {
    const auto root = current_autosave_world_root();
    if (!root.empty()) {
        mmep::world::clear_autosave_snapshot(root);
    }
    pending_autosave_recovery.reset();
    recovery_versions.clear();
    show_autosave_restore_modal = false;
    log_status(StatusSeverity::Info, "Снимки автосохранения для этого мира удалены.");
}

void AppState::apply_export_preset(ExportPreset preset) {
    export_preset = preset;
    switch (preset) {
        case ExportPreset::BlenderGlb:
            export_format = ExportFormat::Glb;
            mesh_options.face_culling = true;
            mesh_options.cull_caves = true;
            mesh_options.center_xz_origin = true;
            mesh_options.biome_blend_radius = 2;
            mesh_options.include_fluids = true;
            mesh_options.emit_missing_cubes = true;
            glb_options.scale = 1.0f;
            glb_options.atlas_gutter_px = 1;
            glb_options.embed_textures = true;
            glb_options.double_sided_transparent = true;
            break;

        case ExportPreset::BlenderObj:
            export_format = ExportFormat::Obj;
            mesh_options.face_culling = true;
            mesh_options.cull_caves = true;
            mesh_options.center_xz_origin = true;
            mesh_options.biome_blend_radius = 2;
            mesh_options.include_fluids = true;
            mesh_options.emit_missing_cubes = true;
            obj_options.scale = 1.0f;
            obj_options.export_textures = true;
            obj_options.flip_v = true;
            obj_options.split_groups_by_material = true;
            break;

        case ExportPreset::MineImatorSchem:
            export_format = ExportFormat::SchemV2;
            schem_options.vanilla_only = true;
            schem_options.include_block_entities = true;
            schem_options.schematic_name = "MMEP Export";
            break;

        case ExportPreset::ModpackFullGlb:
            export_format = ExportFormat::Glb;
            mesh_options.face_culling = true;
            mesh_options.cull_caves = false;
            mesh_options.center_xz_origin = true;
            mesh_options.biome_blend_radius = 2;
            mesh_options.include_fluids = true;
            mesh_options.emit_missing_cubes = true;
            glb_options.scale = 1.0f;
            glb_options.atlas_gutter_px = 1;
            glb_options.embed_textures = true;
            glb_options.double_sided_transparent = true;
            break;
    }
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
    bool finished = false;
    {
        std::lock_guard lock(job.mutex);
        finished = job.worker_finished;
    }
    if (finished && worker_thread_.joinable()) {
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
    job.ready_chunked_scene.reset();
    job.cancel_requested.store(false, std::memory_order_relaxed);
}

void AppState::join_map_worker_if_needed() {
    bool finished = false;
    {
        std::lock_guard lock(map_job.mutex);
        finished = map_job.worker_finished;
    }
    if (finished && map_worker_thread_.joinable()) {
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
        log_status(severity, std::move(msg));
    }
    if (need_post_remesh && session != nullptr) {
        if (has_loaded_3d_scene) {
            remesh_dirty_bounds(post_lo, post_hi);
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

    if (ready_search.has_value()) {
        modrinth.hits = std::move(ready_search->hits);
        modrinth.total_hits = ready_search->total_hits;
        modrinth.selected_hit_idx = modrinth.hits.empty() ? -1 : 0;
        modrinth.versions.clear();
        modrinth.versions_project_id.clear();
        modrinth.selected_version_idx = 0;
    }
    if (ready_versions.has_value()) {
        modrinth.versions_project_id = std::move(ready_versions->first);
        modrinth.versions = std::move(ready_versions->second);
        modrinth.selected_version_idx = 0;
    }

    bool vfs_changed = false;
    for (const auto& mod_path : mount_mods) {
        const bool already_present = std::any_of(
            asset_profile.mods.begin(),
            asset_profile.mods.end(),
            [&](const auto& existing) { return existing.path == mod_path; });
        if (already_present) {
            continue;
        }
        const std::string filename = mmep::io::path_to_utf8(mod_path.filename());
        mmep::assets::SourceDescriptor desc{};
        desc.id = make_unique_source_id(asset_profile.mods, "mod", filename);
        desc.display_name = filename;
        desc.layer = mmep::assets::SourceLayer::Mod;
        desc.path = mod_path;
        desc.enabled = true;
        desc.order_in_layer = static_cast<int>(asset_profile.mods.size());
        asset_profile.mods.push_back(std::move(desc));
        vfs_changed = true;
    }
    for (const auto& rp_path : mount_rps) {
        const bool already_present = std::any_of(
            asset_profile.resource_packs.begin(),
            asset_profile.resource_packs.end(),
            [&](const auto& existing) { return existing.path == rp_path; });
        if (already_present) {
            continue;
        }
        const std::string filename = mmep::io::path_to_utf8(rp_path.filename());
        mmep::assets::SourceDescriptor desc{};
        desc.id = make_unique_source_id(asset_profile.resource_packs, "rp", filename);
        desc.display_name = filename;
        desc.layer = mmep::assets::SourceLayer::ResourcePack;
        desc.path = rp_path;
        desc.enabled = true;
        desc.order_in_layer = static_cast<int>(asset_profile.resource_packs.size());
        asset_profile.resource_packs.push_back(std::move(desc));
        vfs_changed = true;
    }
    if (vfs_changed && !is_job_running()) {
        persist_asset_stack_if_enabled();
        rebuild_vfs();
    }

    if (has_mr_notice) {
        log_status(mr_sev, std::move(mr_msg));
    }

    // Дренаж результатов фоновой загрузки Mojang client.jar
    bool has_mj_notice = false;
    StatusSeverity mj_sev = StatusSeverity::Info;
    std::string mj_msg;
    std::optional<std::vector<mmep::net::MojangVersionEntry>> ready_manifest;
    std::optional<std::filesystem::path> ready_client_jar;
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
            mojang.ready_client_jar.reset();
        }
    }
    if (ready_manifest.has_value()) {
        mojang.all_versions = std::move(*ready_manifest);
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
    if (ready_client_jar.has_value()) {
        if (std::find(discovered_client_jars.begin(), discovered_client_jars.end(), *ready_client_jar) ==
            discovered_client_jars.end()) {
            discovered_client_jars.insert(discovered_client_jars.begin(), *ready_client_jar);
        }
        set_vanilla_jar(*ready_client_jar);
    }
}

void AppState::start_mesh_preview_job() {
    start_viewport_mesh_job();
}

void AppState::start_viewport_mesh_job() {
    const auto [lo, hi] = normalized_selection();
    start_viewport_mesh_job_for_bounds(lo, hi);
}

void AppState::start_viewport_mesh_around_camera(bool incremental_follow) {
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир перед загрузкой 3D-сцены.");
        return;
    }
    if (vfs == nullptr) {
        log_status(StatusSeverity::Warning, "Asset VFS не инициализирована.");
        return;
    }
    if (incremental_follow && is_job_running()) {
        return;
    }

    // Определяем опорную точку камеры/карты (в блоках)
    double ref_x = 0.0;
    double ref_z = 0.0;
    if (viewport_mode == ViewportMode::Map2D) {
        ref_x = map_2d_view.center_x;
        ref_z = map_2d_view.center_z;
    } else if (camera.is_ortho()) {
        ref_x = camera.iso_target().x;
        ref_z = camera.iso_target().z;
    } else {
        ref_x = camera.position().x;
        ref_z = camera.position().z;
    }

    const mmep::world::ChunkPos center_chunk{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
    };

    const int radius = std::clamp(stream_radius_chunks, 4, 128);
    ensure_regions_indexed_around(center_chunk, std::max(2, (radius + 31) / 32 + 1));
    const std::int64_t r2 = static_cast<std::int64_t>(radius) * static_cast<std::int64_t>(radius);
    const int evict_radius = radius + 3;
    const std::int64_t evict_r2 =
        static_cast<std::int64_t>(evict_radius) * static_cast<std::int64_t>(evict_radius);

    const bool can_incremental = incremental_follow && streaming_scene_initialized && streaming_atlas_ != nullptr;

    std::vector<mmep::world::ChunkPos> targets;
    if (!world_existing_chunks.empty()) {
        for (const auto& c : world_existing_chunks) {
            const std::int64_t dx = static_cast<std::int64_t>(c.x) - center_chunk.x;
            const std::int64_t dz = static_cast<std::int64_t>(c.z) - center_chunk.z;
            if (dx * dx + dz * dz <= r2) {
                if (!can_incremental || loaded_3d_chunks.find(c) == loaded_3d_chunks.end()) {
                    targets.push_back(c);
                }
            }
        }
    } else {
        const int fallback_r = std::min(radius, 8);
        for (int dz = -fallback_r; dz <= fallback_r; ++dz) {
            for (int dx = -fallback_r; dx <= fallback_r; ++dx) {
                if (dx * dx + dz * dz <= fallback_r * fallback_r) {
                    const mmep::world::ChunkPos c{center_chunk.x + dx, center_chunk.z + dz};
                    if (!can_incremental || loaded_3d_chunks.find(c) == loaded_3d_chunks.end()) {
                        targets.push_back(c);
                    }
                }
            }
        }
    }

    std::vector<mmep::world::ChunkPos> evict;
    if (can_incremental) {
        for (const auto& c : loaded_3d_chunks) {
            const std::int64_t dx = static_cast<std::int64_t>(c.x) - center_chunk.x;
            const std::int64_t dz = static_cast<std::int64_t>(c.z) - center_chunk.z;
            if (dx * dx + dz * dz > evict_r2) {
                evict.push_back(c);
            }
        }
        if (targets.empty() && evict.empty()) {
            last_stream_center_chunk = center_chunk;
            has_stream_center = true;
            return;
        }
    }

    if (targets.empty() && !can_incremental) {
        log_status(
            StatusSeverity::Warning,
            "В радиусе " + std::to_string(radius) + " чанков вокруг камеры (" +
                std::to_string(center_chunk.x) + "," + std::to_string(center_chunk.z) +
                ") нет сгенерированных чанков.");
        return;
    }

    // Спиральная сортировка от ближайших к камере к дальним
    std::sort(targets.begin(), targets.end(), [&](const auto& a, const auto& b) {
        const std::int64_t da =
            static_cast<std::int64_t>(a.x - center_chunk.x) * (a.x - center_chunk.x) +
            static_cast<std::int64_t>(a.z - center_chunk.z) * (a.z - center_chunk.z);
        const std::int64_t db =
            static_cast<std::int64_t>(b.x - center_chunk.x) * (b.x - center_chunk.x) +
            static_cast<std::int64_t>(b.z - center_chunk.z) * (b.z - center_chunk.z);
        if (da != db) {
            return da < db;
        }
        return a < b;
    });

    std::int32_t min_cx = targets.empty() ? center_chunk.x : targets.front().x;
    std::int32_t max_cx = min_cx;
    std::int32_t min_cz = targets.empty() ? center_chunk.z : targets.front().z;
    std::int32_t max_cz = min_cz;
    for (const auto& c : targets) {
        min_cx = std::min(min_cx, c.x);
        max_cx = std::max(max_cx, c.x);
        min_cz = std::min(min_cz, c.z);
        max_cz = std::max(max_cz, c.z);
    }

    const mmep::world::BlockPos clip_lo{
        min_cx * 16,
        world_bounds_min_y,
        min_cz * 16,
    };
    const mmep::world::BlockPos clip_hi{
        max_cx * 16 + 15,
        world_bounds_max_y,
        max_cz * 16 + 15,
    };

    if (!can_incremental) {
        active_scene_whole_world = false;
    }
    start_streaming_3d_chunks(
        std::move(targets),
        std::move(evict),
        clip_lo,
        clip_hi,
        false,
        !can_incremental,
        center_chunk,
        false);
}

void AppState::start_viewport_mesh_whole_world_surface() {
    if (session == nullptr || vfs == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир перед загрузкой 3D-сцены.");
        return;
    }
    if (world_existing_chunks.empty()) {
        log_status(StatusSeverity::Warning, "В текущем измерении не найдено сгенерированных чанков.");
        return;
    }

    double ref_x = camera.is_ortho() ? camera.iso_target().x : camera.position().x;
    double ref_z = camera.is_ortho() ? camera.iso_target().z : camera.position().z;
    if (viewport_mode == ViewportMode::Map2D) {
        ref_x = map_2d_view.center_x;
        ref_z = map_2d_view.center_z;
    }
    const mmep::world::ChunkPos center_chunk{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
    };
    ensure_regions_indexed_around(center_chunk, 8);

    std::vector<mmep::world::ChunkPos> targets = world_existing_chunks;
    auto dist_cmp = [&](const auto& a, const auto& b) {
        const std::int64_t da =
            static_cast<std::int64_t>(a.x - center_chunk.x) * (a.x - center_chunk.x) +
            static_cast<std::int64_t>(a.z - center_chunk.z) * (a.z - center_chunk.z);
        const std::int64_t db =
            static_cast<std::int64_t>(b.x - center_chunk.x) * (b.x - center_chunk.x) +
            static_cast<std::int64_t>(b.z - center_chunk.z) * (b.z - center_chunk.z);
        return (da != db) ? (da < db) : (a < b);
    };
    if (targets.size() > 8192) {
        std::nth_element(targets.begin(), targets.begin() + 8192, targets.end(), dist_cmp);
        targets.resize(8192);
    }
    std::sort(targets.begin(), targets.end(), dist_cmp);

    std::int32_t min_cx = targets.front().x;
    std::int32_t max_cx = targets.front().x;
    std::int32_t min_cz = targets.front().z;
    std::int32_t max_cz = targets.front().z;
    for (const auto& c : targets) {
        min_cx = std::min(min_cx, c.x);
        max_cx = std::max(max_cx, c.x);
        min_cz = std::min(min_cz, c.z);
        max_cz = std::max(max_cz, c.z);
    }

    const mmep::world::BlockPos clip_lo{
        min_cx * 16,
        world_bounds_min_y,
        min_cz * 16,
    };
    const mmep::world::BlockPos clip_hi{
        max_cx * 16 + 15,
        world_bounds_max_y,
        max_cz * 16 + 15,
    };
    active_scene_whole_world = true;
    start_streaming_3d_chunks(
        std::move(targets),
        {},
        clip_lo,
        clip_hi,
        false,
        true,
        center_chunk,
        true);
}

void AppState::maybe_trigger_auto_camera_stream() {
    if (!stream_auto_follow_camera ||
        !streaming_scene_initialized ||
        session == nullptr ||
        viewport_mode == ViewportMode::Map2D ||
        is_job_running() ||
        has_pending_stream_batches()) {
        return;
    }

    const double ref_x = camera.is_ortho() ? camera.iso_target().x : camera.position().x;
    const double ref_z = camera.is_ortho() ? camera.iso_target().z : camera.position().z;
    const mmep::world::ChunkPos cur_c{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
    };

    if (!has_stream_center ||
        std::abs(cur_c.x - last_stream_center_chunk.x) >= 2 ||
        std::abs(cur_c.z - last_stream_center_chunk.z) >= 2) {
        start_viewport_mesh_around_camera(true);
    }
}

void AppState::start_viewport_mesh_job_for_bounds(
    mmep::world::BlockPos raw_lo,
    mmep::world::BlockPos raw_hi) {
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир перед расчетом геометрии.");
        return;
    }
    if (vfs == nullptr) {
        log_status(StatusSeverity::Warning, "Asset VFS не инициализирована.");
        return;
    }

    const mmep::world::BlockPos lo{
        std::min(raw_lo.x, raw_hi.x),
        std::min(raw_lo.y, raw_hi.y),
        std::min(raw_lo.z, raw_hi.z),
    };
    const mmep::world::BlockPos hi{
        std::max(raw_lo.x, raw_hi.x),
        std::max(raw_lo.y, raw_hi.y),
        std::max(raw_lo.z, raw_hi.z),
    };

    const std::int32_t cx0 = mmep::world::block_to_chunk(lo.x);
    const std::int32_t cx1 = mmep::world::block_to_chunk(hi.x);
    const std::int32_t cz0 = mmep::world::block_to_chunk(lo.z);
    const std::int32_t cz1 = mmep::world::block_to_chunk(hi.z);

    // Опорный чанк для спиральной прогрузки: камера (если внутри области) или центр выделения
    double ref_x = (static_cast<double>(lo.x) + static_cast<double>(hi.x)) * 0.5;
    double ref_z = (static_cast<double>(lo.z) + static_cast<double>(hi.z)) * 0.5;
    if (viewport_mode != ViewportMode::Map2D) {
        const double cam_x = camera.is_ortho() ? camera.iso_target().x : camera.position().x;
        const double cam_z = camera.is_ortho() ? camera.iso_target().z : camera.position().z;
        if (cam_x >= static_cast<double>(lo.x) && cam_x <= static_cast<double>(hi.x) &&
            cam_z >= static_cast<double>(lo.z) && cam_z <= static_cast<double>(hi.z)) {
            ref_x = cam_x;
            ref_z = cam_z;
        }
    }
    const mmep::world::ChunkPos center_chunk{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref_z))),
    };

    // Фильтруем ТОЛЬКО реально существующие чанки внутри выделения (не обходим пустоту!)
    std::vector<mmep::world::ChunkPos> targets;
    if (!world_existing_chunks.empty()) {
        for (const auto& c : world_existing_chunks) {
            if (c.x >= cx0 && c.x <= cx1 && c.z >= cz0 && c.z <= cz1) {
                targets.push_back(c);
            }
        }
    } else {
        const std::int64_t span_x = static_cast<std::int64_t>(cx1) - cx0 + 1;
        const std::int64_t span_z = static_cast<std::int64_t>(cz1) - cz0 + 1;
        if (span_x > 0 && span_z > 0 && span_x * span_z <= 1024) {
            targets.reserve(static_cast<std::size_t>(span_x * span_z));
            for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
                for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
                    targets.push_back(mmep::world::ChunkPos{cx, cz});
                }
            }
        }
    }

    if (targets.empty()) {
        log_status(StatusSeverity::Warning, "В выделенной области нет существующих чанков.");
        return;
    }

    // Сортируем спиралью от ближайших к центру/камере к дальним
    std::sort(targets.begin(), targets.end(), [&](const auto& a, const auto& b) {
        const std::int64_t da =
            static_cast<std::int64_t>(a.x - center_chunk.x) * (a.x - center_chunk.x) +
            static_cast<std::int64_t>(a.z - center_chunk.z) * (a.z - center_chunk.z);
        const std::int64_t db =
            static_cast<std::int64_t>(b.x - center_chunk.x) * (b.x - center_chunk.x) +
            static_cast<std::int64_t>(b.z - center_chunk.z) * (b.z - center_chunk.z);
        if (da != db) {
            return da < db;
        }
        return a < b;
    });

    active_scene_whole_world = false;
    start_streaming_3d_chunks(
        std::move(targets),
        {},
        lo,
        hi,
        true,
        true,
        center_chunk,
        false);
}

void AppState::start_streaming_3d_chunks(
    std::vector<mmep::world::ChunkPos> sorted_targets,
    std::vector<mmep::world::ChunkPos> evict_chunks,
    mmep::world::BlockPos clip_lo,
    mmep::world::BlockPos clip_hi,
    bool clip_xz_to_box,
    bool reset_scene,
    mmep::world::ChunkPos center_chunk,
    bool force_surface_only,
    bool quiet_log) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой задачи.");
            return;
        }
    }

    ensure_streaming_atlas();
    if (reset_scene) {
        streaming_atlas_->reset();
        loaded_3d_chunks.clear();
        queued_incremental_remesh_.clear();
        has_loaded_3d_bounds = false;
        streaming_scene_initialized = false;
        request_clear_gpu_scene = false;
    }

    const std::size_t total_targets = sorted_targets.size();
    const bool is_nether = (session->dimension().id == "minecraft:the_nether");
    mmep::mesher::MeshOptions m_opts = mesh_options;
    const bool auto_surface =
        (settings.auto_surface_threshold_chunks > 0 &&
         total_targets > static_cast<std::size_t>(settings.auto_surface_threshold_chunks));
    m_opts.surface_only =
        force_surface_only || stream_surface_only_override || mesh_options.surface_only ||
        (reset_scene ? auto_surface : active_scene_surface_only);
    m_opts.surface_skip_nether_ceiling = is_nether;
    if (m_opts.surface_only) {
        m_opts.surface_margin_below = std::max(m_opts.surface_margin_below, 6);
    }
    if (reset_scene) {
        active_scene_surface_only = m_opts.surface_only;
        active_scene_clip_xz = clip_xz_to_box;
        active_scene_clip_lo = clip_lo;
        active_scene_clip_hi = clip_hi;
    }
    // Для небольших участков (<= 64 чанков) отключаем cull_caves, чтобы видеть интерьеры/пещеры при правках.
    // Для крупных сцен без surface_only включаем cull_caves (экономия 4-6x RAM/VRAM!).
    m_opts.cull_caves = !m_opts.surface_only && (stream_cull_caves_auto && total_targets > 64);
    m_opts.center_xz_origin = false;

    const unsigned int workers = resolved_worker_thread_count();
    const std::size_t max_gpu_bytes =
        std::clamp<std::size_t>(stream_max_gpu_mb, 128, 131072) * 1024ULL * 1024ULL;
    const std::uint64_t soft_rss_budget =
        (safe_rss_budget_bytes > 0) ? safe_rss_budget_bytes : compute_safe_rss_budget_bytes();

    mmep::world::WorldSession* session_ptr = session.get();
    const std::shared_ptr<const mmep::assets::AssetVfs> vfs_snap = vfs;
    mmep::render::DynamicTextureAtlas* atlas_ptr = streaming_atlas_.get();

    last_stream_center_chunk = center_chunk;
    has_stream_center = true;
    pending_chunk_updates.clear();

    if (!quiet_log) {
        spdlog::info(
            "3D-стриминг старт ({} пот.): чанков={}, выгрузка={}, центр=({},{}), surface_only={}, cull_caves={}, лимит VRAM={} МиБ, мягкий лимит RAM={} МиБ",
            workers,
            total_targets,
            evict_chunks.size(),
            center_chunk.x,
            center_chunk.z,
            m_opts.surface_only ? "on" : "off",
            m_opts.cull_caves ? "on" : "off",
            max_gpu_bytes / (1024ULL * 1024ULL),
            soft_rss_budget / (1024ULL * 1024ULL));
    }

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.is_streaming_3d = true;
        job.is_bulk_edit = false;
        job.cancel_requested.store(false, std::memory_order_relaxed);
        job.ready_chunked_scene.reset();
        job.stream_batches.clear();
        job.progress_done = 0;
        job.progress_total = total_targets;
        job.stage = quiet_log
            ? "Обновление 3D..."
            : ("3D-прогрузка (" + std::to_string(workers) + " пот.): 0 / " +
               std::to_string(total_targets) + " чанков...");
    }

    worker_thread_ = std::thread([this,
                                  session_ptr,
                                  is_nether,
                                  vfs_snap,
                                  atlas_ptr,
                                  targets = std::move(sorted_targets),
                                  evict = std::move(evict_chunks),
                                  clip_lo,
                                  clip_hi,
                                  clip_xz_to_box,
                                  reset_scene,
                                  quiet_log,
                                  m_opts,
                                  workers,
                                  max_gpu_bytes,
                                  soft_rss_budget]() mutable {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::assets::TextureRegistry textures(*vfs_snap);

        // По одному кэширующему ModelResolver + BiomeColorRegistry на поток (0 блокировок при мешинге!)
        const std::size_t n_threads = std::max<std::size_t>(1ULL, static_cast<std::size_t>(workers));
        std::vector<std::unique_ptr<mmep::assets::ModelResolver>> worker_models;
        std::vector<std::unique_ptr<mmep::assets::BiomeColorRegistry>> worker_biomes;
        worker_models.reserve(n_threads);
        worker_biomes.reserve(n_threads);
        for (std::size_t ti = 0; ti < n_threads; ++ti) {
            worker_models.push_back(std::make_unique<mmep::assets::ModelResolver>(*vfs_snap));
            worker_biomes.push_back(std::make_unique<mmep::assets::BiomeColorRegistry>(*vfs_snap));
        }

        mmep::mesher::MeshStats agg_stats{};
        std::size_t done_chunks = 0;
        std::size_t accumulated_gpu_bytes = 0;
        bool sent_first_batch = false;
        bool stopped_by_cancel = false;
        bool stopped_by_vram_guard = false;
        bool stopped_by_ram_guard = false;
        std::string error_msg;

        std::vector<mmep::render::PackedChunkMesh> batch_chunks;
        batch_chunks.reserve(32);
        bool batch_has_y = false;
        std::int32_t batch_min_y = std::numeric_limits<std::int32_t>::max();
        std::int32_t batch_max_y = std::numeric_limits<std::int32_t>::min();

        auto flush_batch = [&](bool force_reset_if_first) {
            const bool is_reset = force_reset_if_first && !sent_first_batch && reset_scene;
            const bool has_evict = !sent_first_batch && !evict.empty();
            if (!is_reset && !has_evict && batch_chunks.empty()) {
                return;
            }

            Stream3DBatch sb{};
            sb.reset_scene = is_reset;
            sb.has_y_bounds = batch_has_y;
            sb.atlas_w = atlas_ptr->width();
            sb.atlas_h = atlas_ptr->height();
            sb.origin = clip_lo;
            sb.bounds_min = clip_lo;
            sb.bounds_max = clip_hi;
            if (batch_has_y) {
                sb.bounds_min.y = batch_min_y;
                sb.bounds_max.y = batch_max_y;
            }
            sb.atlas_texture_count = atlas_ptr->texture_count();

            const auto dirty = atlas_ptr->take_dirty_rows();
            if (is_reset) {
                sb.atlas_rgba_slice = atlas_ptr->rgba();
            } else if (dirty.valid()) {
                sb.dirty_y_start = dirty.y_start;
                sb.dirty_y_height = dirty.y_height;
                const std::size_t row_bytes = static_cast<std::size_t>(atlas_ptr->width()) * 4ULL;
                const std::size_t off = static_cast<std::size_t>(dirty.y_start) * row_bytes;
                const std::size_t len = static_cast<std::size_t>(dirty.y_height) * row_bytes;
                sb.atlas_rgba_slice.assign(
                    atlas_ptr->rgba().begin() + static_cast<std::ptrdiff_t>(off),
                    atlas_ptr->rgba().begin() + static_cast<std::ptrdiff_t>(off + len));
            }
            if (has_evict) {
                sb.evict_chunks = std::move(evict);
            }
            sb.chunks = std::move(batch_chunks);
            batch_chunks.clear();
            batch_has_y = false;
            batch_min_y = std::numeric_limits<std::int32_t>::max();
            batch_max_y = std::numeric_limits<std::int32_t>::min();
            sent_first_batch = true;

            // Backpressure: не даём очереди разрастись быстрее, чем главный поток успевает заливать на GPU
            while (!job.cancel_requested.load(std::memory_order_relaxed)) {
                std::size_t q_len = 0;
                {
                    std::lock_guard lock(job.mutex);
                    q_len = job.stream_batches.size();
                }
                if (q_len < 4) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }

            {
                std::lock_guard lock(job.mutex);
                job.stream_batches.push_back(std::move(sb));
                job.progress_done = done_chunks;
                job.stage = std::string(m_opts.surface_only ? "3D (Поверхность, " : "3D-прогрузка (") +
                            std::to_string(n_threads) + " пот.): " +
                            std::to_string(done_chunks) + " / " + std::to_string(targets.size()) +
                            " ч. (" + std::to_string(accumulated_gpu_bytes / (1024ULL * 1024ULL)) + " МиБ VRAM)";
            }
            wake_ui_loop();
        };

        if (targets.empty() && !evict.empty()) {
            flush_batch(false);
        }

        struct WaveTask {
            mmep::world::ChunkPos cpos{};
            mmep::world::BlockPos c_lo{};
            mmep::world::BlockPos c_hi{};
            mmep::mesher::MeshResult mesh{};
            std::string err;
            bool ok = false;
        };

        std::size_t cursor = 0;
        while (cursor < targets.size()) {
            if (job.cancel_requested.load(std::memory_order_relaxed)) {
                stopped_by_cancel = true;
                break;
            }
            if (accumulated_gpu_bytes >= max_gpu_bytes) {
                stopped_by_vram_guard = true;
                break;
            }
            const std::uint64_t rss_now = get_process_rss_bytes();
            if (rss_now > 0 && rss_now >= soft_rss_budget) {
                stopped_by_ram_guard = true;
                break;
            }

            // Первая волна маленькая (4 чанка) для мгновенного отклика, далее крупные многопоточные волны
            const std::size_t wave_cap = sent_first_batch ? std::max<std::size_t>(12ULL, n_threads * 3ULL) : 4ULL;
            const std::size_t wave_end = std::min(targets.size(), cursor + wave_cap);

            std::vector<WaveTask> wave;
            wave.reserve(wave_end - cursor);

            // 1. Последовательно предзагружаем чанки волны и их соседей в read-only ChunkGridSnapshot
            mmep::mesher::ChunkGridSnapshot snap{};
            snap.block_interner = &session_ptr->block_interner();
            snap.biome_interner = &session_ptr->biome_interner();

            for (std::size_t i = cursor; i < wave_end; ++i) {
                const mmep::world::ChunkPos cpos = targets[i];
                std::int32_t y_lo = clip_lo.y;
                std::int32_t y_hi = clip_hi.y;
                if (!clip_xz_to_box) {
                    std::int32_t c_min_y = std::numeric_limits<std::int32_t>::max();
                    std::int32_t c_max_y = std::numeric_limits<std::int32_t>::min();
                    if (!probe_chunk_non_air_y(*session_ptr, cpos, is_nether, c_min_y, c_max_y)) {
                        if (!reset_scene) {
                            // При инкрементальном обновлении очищаем старый GPU-буфер полностью стёртого чанка
                            mmep::render::PackedChunkMesh empty_chunk{};
                            empty_chunk.chunk_pos = cpos;
                            empty_chunk.origin = {cpos.x * 16, 0, cpos.z * 16};
                            empty_chunk.has_bounds = false;
                            batch_chunks.push_back(std::move(empty_chunk));
                        }
                        ++done_chunks;
                        continue;
                    }
                    y_lo = c_min_y;
                    y_hi = (m_opts.cull_caves && c_max_y < 319) ? (c_max_y + 1) : c_max_y;
                    batch_min_y = std::min(batch_min_y, c_min_y);
                    batch_max_y = std::max(batch_max_y, c_max_y);
                    batch_has_y = true;
                }

                // Подгружаем сам чанк и 8 соседей для бесшовного Face Culling и biome blend
                for (int dz = -1; dz <= 1; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const mmep::world::ChunkPos np{cpos.x + dx, cpos.z + dz};
                        if (snap.chunks.contains(np)) {
                            continue;
                        }
                        auto c_res = session_ptr->get_chunk_shared(np);
                        if (c_res && c_res.value()) {
                            snap.chunks.emplace(np, std::move(c_res.value()));
                        }
                    }
                }

                WaveTask task{};
                task.cpos = cpos;
                task.c_lo = mmep::world::BlockPos{
                    clip_xz_to_box ? std::max(clip_lo.x, cpos.x * 16) : (cpos.x * 16),
                    y_lo,
                    clip_xz_to_box ? std::max(clip_lo.z, cpos.z * 16) : (cpos.z * 16),
                };
                task.c_hi = mmep::world::BlockPos{
                    clip_xz_to_box ? std::min(clip_hi.x, cpos.x * 16 + 15) : (cpos.x * 16 + 15),
                    y_hi,
                    clip_xz_to_box ? std::min(clip_hi.z, cpos.z * 16 + 15) : (cpos.z * 16 + 15),
                };
                wave.push_back(std::move(task));
            }
            cursor = wave_end;

            if (wave.empty()) {
                continue;
            }

            // 2. Параллельный мешинг всей волны на всех ядрах CPU (строго read-only доступ к snap!)
            const std::size_t active_threads =
                (wave.size() >= 2 && n_threads > 1) ? std::min(n_threads, wave.size()) : 1ULL;
            if (active_threads <= 1) {
                for (auto& task : wave) {
                    if (job.cancel_requested.load(std::memory_order_relaxed)) {
                        break;
                    }
                    auto m_res = mmep::mesher::mesh_snapshot_box(
                        snap, *worker_models[0], textures, *worker_biomes[0], task.c_lo, task.c_hi, m_opts);
                    if (m_res) {
                        task.mesh = std::move(m_res.value());
                        task.ok = true;
                    } else {
                        task.err = m_res.error().message;
                    }
                }
            } else {
                std::atomic<std::size_t> next_task{0};
                std::vector<std::thread> pool;
                pool.reserve(active_threads);
                for (std::size_t tid = 0; tid < active_threads; ++tid) {
                    pool.emplace_back([&, tid]() {
                        auto& loc_models = *worker_models[tid];
                        auto& loc_biomes = *worker_biomes[tid];
                        while (!job.cancel_requested.load(std::memory_order_relaxed)) {
                            const std::size_t idx = next_task.fetch_add(1, std::memory_order_relaxed);
                            if (idx >= wave.size()) {
                                break;
                            }
                            auto& task = wave[idx];
                            auto m_res = mmep::mesher::mesh_snapshot_box(
                                snap, loc_models, textures, loc_biomes, task.c_lo, task.c_hi, m_opts);
                            if (m_res) {
                                task.mesh = std::move(m_res.value());
                                task.ok = true;
                            } else {
                                task.err = m_res.error().message;
                            }
                        }
                    });
                }
                for (auto& th : pool) {
                    th.join();
                }
            }

            // 3. Пакуем готовые чанки волны в DynamicTextureAtlas и мгновенно сбрасываем сырые MeshResult
            for (auto& task : wave) {
                if (!task.err.empty()) {
                    error_msg = "Ошибка мешинга: " + task.err;
                    break;
                }
                if (!task.ok) {
                    continue;
                }
                const auto& st = task.mesh.stats;
                agg_stats.blocks_visited += st.blocks_visited;
                agg_stats.non_air_blocks += st.non_air_blocks;
                agg_stats.faces_emitted += st.faces_emitted;
                agg_stats.faces_culled += st.faces_culled;
                agg_stats.total_triangles += st.total_triangles;
                agg_stats.missing_model_blocks += st.missing_model_blocks;
                for (const auto& [k, v] : st.missing_block_counts) {
                    agg_stats.missing_block_counts[k] += v;
                }

                auto packed_chunk = atlas_ptr->pack_chunk_mesh(task.cpos, task.mesh, textures);
                task.mesh = mmep::mesher::MeshResult{}; // Освобождаем RAM сразу же
                accumulated_gpu_bytes += packed_chunk.estimated_gpu_bytes();
                batch_chunks.push_back(std::move(packed_chunk));
                ++done_chunks;

                if (accumulated_gpu_bytes >= max_gpu_bytes) {
                    stopped_by_vram_guard = true;
                    break;
                }
            }
            if (!error_msg.empty()) {
                break;
            }
            flush_batch(true);
        }

        if (error_msg.empty()) {
            flush_batch(true);
        }

        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
        const std::uint64_t rss_mb = get_process_rss_bytes() / (1024ULL * 1024ULL);
        const std::size_t vram_mb = accumulated_gpu_bytes / (1024ULL * 1024ULL);

        StatusSeverity sev = StatusSeverity::Success;
        std::string notice;
        if (!error_msg.empty()) {
            sev = StatusSeverity::Error;
            notice = error_msg;
        } else if (stopped_by_ram_guard) {
            sev = StatusSeverity::Warning;
            notice = "3D-прогрузка остановлена защитой RAM (" + std::to_string(rss_mb) +
                     " МиБ): загружено " + std::to_string(done_chunks) + " / " +
                     std::to_string(targets.size()) + " ближайших чанков (" +
                     std::to_string(agg_stats.total_triangles) + " треуг.). Уменьшите радиус или выделение.";
        } else if (stopped_by_vram_guard) {
            sev = StatusSeverity::Warning;
            notice = "3D-прогрузка остановлена лимитом VRAM (" + std::to_string(vram_mb) +
                     " МиБ): загружено " + std::to_string(done_chunks) + " / " +
                     std::to_string(targets.size()) + " ближайших чанков (" +
                     std::to_string(agg_stats.total_triangles) + " треуг.).";
        } else if (stopped_by_cancel) {
            sev = StatusSeverity::Info;
            notice = "3D-прогрузка остановлена пользователем: " + std::to_string(done_chunks) +
                     " / " + std::to_string(targets.size()) + " чанков (" +
                     std::to_string(ms) + " мс, RAM " + std::to_string(rss_mb) + " МиБ).";
        } else {
            sev = StatusSeverity::Success;
            notice = "3D-сцена готова за " + std::to_string(ms) + " мс: " +
                     std::to_string(done_chunks) + " чанков, " +
                     std::to_string(agg_stats.total_triangles) + " треуг., VRAM " +
                     std::to_string(vram_mb) + " МиБ, RAM " + std::to_string(rss_mb) +
                     " МиБ, атлас " + std::to_string(atlas_ptr->width()) + "x" +
                     std::to_string(atlas_ptr->height()) + " (" +
                     std::to_string(atlas_ptr->texture_count()) + " текс.)";
            const std::size_t protected_nbt = session_ptr->oversized_chunks_protected();
            if (protected_nbt > 0) {
                notice += " | Защита NBT (книги/перегрузка): " + std::to_string(protected_nbt) + " ч. в read-only";
            }
        }

        {
            std::lock_guard lock(job.mutex);
            if (error_msg.empty() && done_chunks > 0) {
                job.has_mesh_stats = true;
                job.last_mesh_stats = agg_stats;
                job.last_texture_count = atlas_ptr->texture_count();
            }
            job.running = false;
            job.worker_finished = true;
            job.is_streaming_3d = false;
            job.progress_done = done_chunks;
            job.stage.clear();
            const bool suppress_notice =
                quiet_log && error_msg.empty() && !stopped_by_ram_guard && !stopped_by_vram_guard;
            if (!suppress_notice) {
                job.completion_severity = sev;
                job.completion_message = std::move(notice);
                job.has_completion_notice = true;
            }
        }
        wake_ui_loop();
    });
}

std::optional<mmep::render::PackedChunkedScene> AppState::take_ready_chunked_scene() {
    std::lock_guard lock(job.mutex);
    if (!job.ready_chunked_scene.has_value()) {
        return std::nullopt;
    }
    auto scene = std::move(job.ready_chunked_scene);
    job.ready_chunked_scene.reset();
    return scene;
}

std::optional<Stream3DBatch> AppState::take_next_stream_batch() {
    std::lock_guard lock(job.mutex);
    if (job.stream_batches.empty()) {
        return std::nullopt;
    }
    auto batch = std::move(job.stream_batches.front());
    job.stream_batches.pop_front();
    return batch;
}

bool AppState::has_pending_stream_batches() const {
    std::lock_guard lock(job.mutex);
    return !job.stream_batches.empty();
}

void AppState::apply_stream_batch_metadata(const Stream3DBatch& batch) {
    if (batch.reset_scene) {
        loaded_3d_chunks.clear();
        has_loaded_3d_bounds = false;
    }
    if (batch.has_y_bounds) {
        world_bounds_min_y = std::min(world_bounds_min_y, batch.bounds_min.y);
        world_bounds_max_y = std::max(world_bounds_max_y, batch.bounds_max.y);
    }
    for (const auto& ev : batch.evict_chunks) {
        loaded_3d_chunks.erase(ev);
    }
    for (const auto& c : batch.chunks) {
        loaded_3d_chunks.insert(c.chunk_pos);
        if (c.has_bounds) {
            if (!has_loaded_3d_bounds) {
                has_loaded_3d_bounds = true;
                loaded_3d_min = c.bounds_min;
                loaded_3d_max = c.bounds_max;
            } else {
                loaded_3d_min.x = std::min(loaded_3d_min.x, c.bounds_min.x);
                loaded_3d_min.y = std::min(loaded_3d_min.y, c.bounds_min.y);
                loaded_3d_min.z = std::min(loaded_3d_min.z, c.bounds_min.z);
                loaded_3d_max.x = std::max(loaded_3d_max.x, c.bounds_max.x);
                loaded_3d_max.y = std::max(loaded_3d_max.y, c.bounds_max.y);
                loaded_3d_max.z = std::max(loaded_3d_max.z, c.bounds_max.z);
            }
        }
    }
    if (!loaded_3d_chunks.empty() || batch.reset_scene) {
        has_loaded_3d_scene = true;
    }
}

std::vector<mmep::render::PackedChunkMesh> AppState::take_pending_chunk_updates() {
    std::vector<mmep::render::PackedChunkMesh> out;
    out.swap(pending_chunk_updates);
    return out;
}

void AppState::set_active_3d_scene_metadata(const mmep::render::PackedChunkedScene& scene) {
    has_loaded_3d_scene = true;
    has_loaded_3d_bounds = false;
    loaded_3d_min = scene.bounds_min;
    loaded_3d_max = scene.bounds_max;
    for (const auto& c : scene.chunks) {
        if (c.has_bounds) {
            if (!has_loaded_3d_bounds) {
                has_loaded_3d_bounds = true;
                loaded_3d_min = c.bounds_min;
                loaded_3d_max = c.bounds_max;
            } else {
                loaded_3d_min.x = std::min(loaded_3d_min.x, c.bounds_min.x);
                loaded_3d_min.y = std::min(loaded_3d_min.y, c.bounds_min.y);
                loaded_3d_min.z = std::min(loaded_3d_min.z, c.bounds_min.z);
                loaded_3d_max.x = std::max(loaded_3d_max.x, c.bounds_max.x);
                loaded_3d_max.y = std::max(loaded_3d_max.y, c.bounds_max.y);
                loaded_3d_max.z = std::max(loaded_3d_max.z, c.bounds_max.z);
            }
        }
    }
    if (!has_loaded_3d_bounds) {
        has_loaded_3d_bounds = true;
    }
    active_atlas_uvs = scene.atlas.uv_by_id;
}

void AppState::start_map_2d_job() {
    if (session == nullptr || vfs == nullptr) {
        return;
    }
    const mmep::world::ChunkPos map_focus_chunk{
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(map_2d_view.center_x))),
        mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(map_2d_view.center_z))),
    };
    ensure_regions_indexed_around(map_focus_chunk, 8);
    if (world_existing_chunks.empty()) {
        world_existing_chunks = scan_existing_chunks_in_region_dir(session->dimension().region_dir);
    }
    if (world_existing_chunks.empty()) {
        return;
    }

    cancel_and_join_map_worker();

    mmep::render::Map2DBuildOptions opts{};
    opts.max_chunks_per_axis = 256;
    opts.nether_mode = (session->dimension().id == "minecraft:the_nether");
    opts.focus_chunk = map_focus_chunk;

    const std::vector<mmep::world::ChunkPos> chunks_copy = world_existing_chunks;
    const std::shared_ptr<const mmep::assets::AssetVfs> vfs_snap = vfs;

    // Если есть несохраненные правки в памяти WorldSession — строим карту через сессию (на worker_thread_),
    // иначе читаем напрямую из .mca на отдельном map_worker_thread_ без блокировки 3D-мешинга.
    if (session->dirty_chunk_count() > 0) {
        join_worker_if_needed();
        if (is_job_running()) {
            log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи для обновления 2D-карты.");
            return;
        }

        mmep::world::WorldSession* session_ptr = session.get();
        {
            std::lock_guard lock(job.mutex);
            job.running = true;
            job.worker_finished = false;
            job.stage = "Обновление 2D-карты (с учетом несохраненных правок)...";
        }

        worker_thread_ = std::thread([this, session_ptr, vfs_snap, chunks_copy, opts]() {
            const auto t0 = std::chrono::steady_clock::now();
            mmep::assets::ModelResolver models(*vfs_snap);
            mmep::assets::TextureRegistry textures(*vfs_snap);
            mmep::assets::BiomeColorRegistry biomes(*vfs_snap);

            auto res = mmep::render::build_world_map_2d(
                *session_ptr,
                chunks_copy,
                models,
                textures,
                biomes,
                opts,
                nullptr,
                [this](std::size_t done, std::size_t total) {
                    std::lock_guard lock(job.mutex);
                    job.stage = "Построение 2D-карты: " + std::to_string(done) + " / " + std::to_string(total) + " чанков...";
                });

            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();

            if (res) {
                const auto& img = res.value();
                const std::string notice =
                    "2D-карта обновлена за " + std::to_string(ms) + " мс: " +
                    std::to_string(img.chunks_rendered) + " чанков (" +
                    std::to_string(img.width) + "x" + std::to_string(img.height) + " px)";
                {
                    std::lock_guard mlock(map_job.mutex);
                    map_job.ready_map = std::move(res.value());
                }
                std::lock_guard lock(job.mutex);
                job.completion_severity = StatusSeverity::Success;
                job.completion_message = notice;
                job.running = false;
                job.worker_finished = true;
                job.stage.clear();
                job.has_completion_notice = true;
            } else {
                std::lock_guard lock(job.mutex);
                job.completion_severity = StatusSeverity::Error;
                job.completion_message = "Ошибка построения 2D-карты: " + res.error().message;
                job.running = false;
                job.worker_finished = true;
                job.stage.clear();
                job.has_completion_notice = true;
            }
            wake_ui_loop();
        });
        return;
    }

    const std::filesystem::path region_dir = session->dimension().region_dir;
    {
        std::lock_guard lock(map_job.mutex);
        map_job.running = true;
        map_job.worker_finished = false;
        map_job.ready_map.reset();
        map_job.cancel_requested.store(false, std::memory_order_relaxed);
        map_job.stage = "Построение 2D-карты мира...";
    }

    map_worker_thread_ = std::thread([this, region_dir, chunks_copy, vfs_snap, opts]() {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::assets::ModelResolver models(*vfs_snap);
        mmep::assets::TextureRegistry textures(*vfs_snap);
        mmep::assets::BiomeColorRegistry biomes(*vfs_snap);

        auto res = mmep::render::build_world_map_2d_from_regions(
            region_dir,
            chunks_copy,
            models,
            textures,
            biomes,
            opts,
            &map_job.cancel_requested,
            [this](std::size_t done, std::size_t total) {
                std::lock_guard lock(map_job.mutex);
                map_job.stage = "2D-карта: " + std::to_string(done) + " / " + std::to_string(total) + " чанков...";
            });

        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

        const bool cancelled = map_job.cancel_requested.load(std::memory_order_relaxed);
        {
            std::lock_guard lock(map_job.mutex);
            if (!cancelled) {
                if (res) {
                    const auto& img = res.value();
                    map_job.completion_severity = StatusSeverity::Success;
                    map_job.completion_message =
                        "2D-карта готова за " + std::to_string(ms) + " мс: " +
                        std::to_string(img.chunks_rendered) + " чанков (" +
                        std::to_string(img.width) + "x" + std::to_string(img.height) + " px)";
                    map_job.ready_map = std::move(res.value());
                    map_job.has_completion_notice = true;
                } else {
                    map_job.completion_severity = StatusSeverity::Error;
                    map_job.completion_message = "Ошибка 2D-карты: " + res.error().message;
                    map_job.has_completion_notice = true;
                }
            }
            map_job.running = false;
            map_job.worker_finished = true;
            map_job.stage.clear();
        }
        wake_ui_loop();
    });
}

std::optional<mmep::render::Map2DImage> AppState::take_ready_map_2d() {
    std::lock_guard lock(map_job.mutex);
    if (!map_job.ready_map.has_value()) {
        return std::nullopt;
    }
    auto map = std::move(map_job.ready_map);
    map_job.ready_map.reset();
    return map;
}

void AppState::set_active_map_2d_metadata(const mmep::render::Map2DImage& img) {
    map_2d_meta.valid = !img.empty();
    map_2d_meta.min_chunk_x = img.min_chunk_x;
    map_2d_meta.min_chunk_z = img.min_chunk_z;
    map_2d_meta.max_chunk_x = img.max_chunk_x;
    map_2d_meta.max_chunk_z = img.max_chunk_z;
    map_2d_meta.width = img.width;
    map_2d_meta.height = img.height;
    map_2d_meta.chunks_rendered = img.chunks_rendered;
    map_2d_meta.chunks_total = img.chunks_total;
    map_2d_meta.min_surface_y = img.min_surface_y;
    map_2d_meta.max_surface_y = img.max_surface_y;
    map_2d_meta.heights = img.heights;
    if (img.chunks_rendered > 0) {
        world_bounds_min_y = std::min(world_bounds_min_y, img.min_surface_y);
        world_bounds_max_y = std::max(world_bounds_max_y, img.max_surface_y);
    }
}

void AppState::start_export_job(const std::filesystem::path& output_path) {
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else {
        join_worker_if_needed();
        if (is_job_running()) {
            return;
        }
    }
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир перед экспортом.");
        return;
    }
    if (vfs == nullptr) {
        log_status(StatusSeverity::Warning, "Asset VFS не инициализирована.");
        return;
    }

    const auto [lo, hi] = normalized_selection();
    const ExportFormat fmt = export_format;
    const mmep::mesher::MeshOptions m_opts = mesh_options;
    const mmep::exporter::GlbExportOptions g_opts = glb_options;
    const mmep::exporter::ObjExportOptions o_opts = obj_options;
    const mmep::exporter::SchemExportOptions s_opts = schem_options;
    mmep::world::WorldSession* session_ptr = session.get();
    const mmep::assets::AssetVfs* vfs_ptr = vfs.get();
    last_export_path = output_path;

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.stage = "Экспорт области...";
    }

    worker_thread_ = std::thread(
        [this, session_ptr, vfs_ptr, lo, hi, fmt, m_opts, g_opts, o_opts, s_opts, output_path]() {
            const auto t0 = std::chrono::steady_clock::now();

            StatusSeverity sev = StatusSeverity::Success;
            std::string summary;
            std::string notice;

            if (fmt == ExportFormat::SchemV2) {
                auto res = mmep::exporter::export_world_box_to_schem_v2(
                    *session_ptr, lo, hi, output_path, s_opts);
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
                if (!res) {
                    sev = StatusSeverity::Error;
                    notice = "Ошибка экспорта .schem: " + res.error().message;
                } else {
                    const auto& st = res.value();
                    std::ostringstream oss;
                    oss << ".schem v2 (" << st.width << "x" << st.height << "x" << st.length
                        << "), палитра " << st.palette_size
                        << ", BE " << st.block_entities_exported
                        << ", пропущено модовых " << st.skipped_modded_blocks
                        << ", " << (st.file_bytes / 1024) << " КиБ (" << ms << " мс)";
                    summary = oss.str();
                    notice = "Экспорт завершен: " + mmep::io::path_to_utf8(output_path.filename()) +
                             " | " + summary;
                }
            } else {
                mmep::assets::ModelResolver models(*vfs_ptr);
                mmep::assets::TextureRegistry textures(*vfs_ptr);
                mmep::assets::BiomeColorRegistry biomes(*vfs_ptr);

                auto mesh_res = mmep::mesher::mesh_world_box(
                    *session_ptr, models, textures, biomes, lo, hi, m_opts);
                if (!mesh_res) {
                    sev = StatusSeverity::Error;
                    notice = "Ошибка мешинга: " + mesh_res.error().message;
                } else {
                    {
                        std::lock_guard lock(job.mutex);
                        job.has_mesh_stats = true;
                        job.last_mesh_stats = mesh_res.value().stats;
                        job.last_texture_count = mesh_res.value().texture_ids.size();
                        job.stage = (fmt == ExportFormat::Glb)
                                        ? "Запись glTF Binary (.glb)..."
                                        : "Запись Wavefront OBJ (.obj + .mtl)...";
                    }

                    if (fmt == ExportFormat::Glb) {
                        auto res = mmep::exporter::export_mesh_to_glb(
                            mesh_res.value(), textures, output_path, g_opts);
                        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - t0)
                                            .count();
                        if (!res) {
                            sev = StatusSeverity::Error;
                            notice = "Ошибка экспорта GLB: " + res.error().message;
                        } else {
                            const auto& st = res.value();
                            std::ostringstream oss;
                            oss << "GLB: " << st.triangles_written << " треуг., атлас "
                                << st.atlas_width << "x" << st.atlas_height
                                << " (" << st.textures_packed << " текст.), "
                                << (st.glb_bytes / 1024) << " КиБ (" << ms << " мс)";
                            summary = oss.str();
                            notice = "Экспорт GLB завершен: " +
                                     mmep::io::path_to_utf8(output_path.filename()) + " | " + summary;
                        }
                    } else {
                        auto res = mmep::exporter::export_mesh_to_obj(
                            mesh_res.value(), textures, output_path, o_opts);
                        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - t0)
                                            .count();
                        if (!res) {
                            sev = StatusSeverity::Error;
                            notice = "Ошибка экспорта OBJ: " + res.error().message;
                        } else {
                            const auto& st = res.value();
                            std::ostringstream oss;
                            oss << "OBJ: " << st.quads_written << " квадов + "
                                << st.triangles_written << " треуг., "
                                << st.materials_written << " мат., "
                                << st.textures_exported << " текст. (" << ms << " мс)";
                            summary = oss.str();
                            notice = "Экспорт OBJ завершен: " +
                                     mmep::io::path_to_utf8(output_path.filename()) + " | " + summary;
                        }
                    }
                }
            }

            {
                std::lock_guard lock(job.mutex);
                if (!summary.empty()) {
                    job.last_export_summary = std::move(summary);
                }
                job.running = false;
                job.worker_finished = true;
                job.stage.clear();
                job.has_completion_notice = true;
                job.completion_severity = sev;
                job.completion_message = std::move(notice);
            }
            wake_ui_loop();
        });
}

bool AppState::is_modrinth_job_running() const {
    std::lock_guard lock(modrinth.mutex);
    return modrinth.running;
}

void AppState::join_modrinth_worker_if_needed() {
    bool finished = false;
    {
        std::lock_guard lock(modrinth.mutex);
        finished = modrinth.worker_finished;
    }
    if (finished && modrinth_worker_thread_.joinable()) {
        modrinth_worker_thread_.join();
        std::lock_guard lock(modrinth.mutex);
        modrinth.worker_finished = false;
    }
}

std::filesystem::path AppState::modrinth_cache_dir() const {
    if (const std::string custom = get_env_str("MMEP_CACHE_DIR"); !custom.empty()) {
        return mmep::io::path_from_utf8(custom) / "modrinth";
    }
#ifdef _WIN32
    if (const std::string local_app = get_env_str("LOCALAPPDATA"); !local_app.empty()) {
        return mmep::io::path_from_utf8(local_app) / "mmep" / "modrinth";
    }
#else
    if (const std::string xdg = get_env_str("XDG_CACHE_HOME"); !xdg.empty()) {
        return mmep::io::path_from_utf8(xdg) / "mmep" / "modrinth";
    }
    if (const std::string home = get_env_str("HOME"); !home.empty()) {
        return mmep::io::path_from_utf8(home) / ".cache" / "mmep" / "modrinth";
    }
#endif
    return std::filesystem::temp_directory_path() / "mmep-modrinth";
}

void AppState::start_modrinth_search() {
    join_modrinth_worker_if_needed();
    if (is_modrinth_job_running()) {
        return;
    }

    mmep::net::ModrinthSearchQuery q;
    q.query = modrinth.query;
    q.project_type = modrinth.project_type;
    q.game_version = modrinth.game_version;
    q.loader = std::string(loader_index_to_slug(modrinth.loader_idx));
    q.sort = modrinth.sort;
    q.limit = 25;

    {
        std::lock_guard lock(modrinth.mutex);
        modrinth.running = true;
        modrinth.worker_finished = false;
        modrinth.stage = "Поиск в Modrinth API v2...";
        modrinth.progress_now = 0;
        modrinth.progress_total = 0;
    }

    modrinth_worker_thread_ = std::thread([this, q]() {
        auto res = mmep::net::search_modrinth(q);
        {
            std::lock_guard lock(modrinth.mutex);
            if (!res) {
                modrinth.completion_severity = StatusSeverity::Error;
                modrinth.completion_message = "Ошибка поиска Modrinth: " + res.error().message;
            } else {
                const std::size_t shown = res.value().hits.size();
                const std::uint32_t total = res.value().total_hits;
                modrinth.ready_search = std::move(res.value());
                modrinth.completion_severity = StatusSeverity::Success;
                modrinth.completion_message =
                    "Modrinth: найдено " + std::to_string(total) +
                    " (показано " + std::to_string(shown) + ")";
            }
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
        }
        wake_ui_loop();
    });
}

void AppState::start_modrinth_fetch_versions(int hit_index) {
    join_modrinth_worker_if_needed();
    if (is_modrinth_job_running()) {
        return;
    }
    if (hit_index < 0 || hit_index >= static_cast<int>(modrinth.hits.size())) {
        return;
    }

    const auto& hit = modrinth.hits[static_cast<std::size_t>(hit_index)];
    const std::string project_id = hit.project_id.empty() ? hit.slug : hit.project_id;
    const std::string title = hit.title;
    const std::string game_ver = modrinth.game_version;
    const std::string loader =
        (hit.project_type == "resourcepack")
            ? std::string{}
            : std::string(loader_index_to_slug(modrinth.loader_idx));

    {
        std::lock_guard lock(modrinth.mutex);
        modrinth.running = true;
        modrinth.worker_finished = false;
        modrinth.stage = "Загрузка версий " + title + "...";
        modrinth.progress_now = 0;
        modrinth.progress_total = 0;
    }

    modrinth_worker_thread_ = std::thread([this, project_id, title, game_ver, loader]() {
        auto res = mmep::net::fetch_modrinth_versions(project_id, game_ver, loader);
        {
            std::lock_guard lock(modrinth.mutex);
            if (!res) {
                modrinth.completion_severity = StatusSeverity::Error;
                modrinth.completion_message =
                    "Ошибка получения версий " + title + ": " + res.error().message;
            } else {
                const std::size_t cnt = res.value().size();
                modrinth.ready_versions = std::make_pair(project_id, std::move(res.value()));
                modrinth.completion_severity = StatusSeverity::Info;
                modrinth.completion_message =
                    "Modrinth (" + title + "): доступно версий — " + std::to_string(cnt);
            }
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
        }
        wake_ui_loop();
    });
}

void AppState::start_modrinth_download_and_mount(int version_index) {
    join_modrinth_worker_if_needed();
    if (is_modrinth_job_running()) {
        return;
    }
    if (version_index < 0 || version_index >= static_cast<int>(modrinth.versions.size())) {
        return;
    }

    const auto& ver = modrinth.versions[static_cast<std::size_t>(version_index)];
    const auto* file_ptr = ver.primary_file();
    if (file_ptr == nullptr) {
        log_status(StatusSeverity::Warning, "У выбранной версии Modrinth нет файла для загрузки.");
        return;
    }

    const mmep::net::ModrinthVersionFile file = *file_ptr;
    const std::string ver_label = ver.version_number.empty() ? ver.name : ver.version_number;
    std::string proj_type = "mod";
    std::string proj_slug = ver.project_id;
    if (modrinth.selected_hit_idx >= 0 &&
        modrinth.selected_hit_idx < static_cast<int>(modrinth.hits.size())) {
        const auto& hit = modrinth.hits[static_cast<std::size_t>(modrinth.selected_hit_idx)];
        if (!hit.project_type.empty()) {
            proj_type = hit.project_type;
        }
        if (!hit.slug.empty()) {
            proj_slug = hit.slug;
        }
    }

    const std::filesystem::path cache_root = modrinth_cache_dir();

    {
        std::lock_guard lock(modrinth.mutex);
        modrinth.running = true;
        modrinth.worker_finished = false;
        modrinth.stage = "Скачивание " + file.filename + "...";
        modrinth.progress_now = 0;
        modrinth.progress_total = file.size;
    }

    modrinth_worker_thread_ = std::thread([this, file, ver_label, proj_type, proj_slug, cache_root]() {
        auto on_progress = [this](std::uint64_t now, std::uint64_t total) {
            std::lock_guard lock(modrinth.mutex);
            modrinth.progress_now = now;
            modrinth.progress_total = total;
        };

        const std::string lower_name = to_lower_ascii(file.filename);
        const bool is_mrpack = (proj_type == "modpack") || lower_name.ends_with(".mrpack");
        const std::filesystem::path sub_dir =
            is_mrpack ? (cache_root / "mrpacks")
                      : (proj_type == "resourcepack" ? (cache_root / "resourcepacks")
                                                     : (cache_root / "mods"));

        bool was_cached = false;
        auto dl = mmep::net::download_modrinth_file(file, sub_dir, &was_cached, on_progress);
        if (!dl) {
            std::lock_guard lock(modrinth.mutex);
            modrinth.completion_severity = StatusSeverity::Error;
            modrinth.completion_message = "Ошибка загрузки Modrinth: " + dl.error().message;
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
            wake_ui_loop();
            return;
        }

        if (is_mrpack) {
            const std::filesystem::path pack_dir =
                cache_root / "packs" / mmep::io::path_from_utf8(proj_slug + "-" + ver_label);
            auto on_status = [this](std::string_view st) {
                std::lock_guard lock(modrinth.mutex);
                modrinth.stage = std::string(st);
            };
            auto inst = mmep::net::install_mrpack_archive(dl.value(), pack_dir, on_status, on_progress);
            std::lock_guard lock(modrinth.mutex);
            if (!inst) {
                modrinth.completion_severity = StatusSeverity::Error;
                modrinth.completion_message = "Ошибка установки .mrpack: " + inst.error().message;
            } else {
                const auto& r = inst.value();
                modrinth.ready_mount_mods = r.mod_jars;
                modrinth.ready_mount_resource_packs = r.resource_packs;
                modrinth.completion_severity = StatusSeverity::Success;
                modrinth.completion_message =
                    "Модпак " + r.index.name + " установлен: модов " +
                    std::to_string(r.mod_jars.size()) + ", ресурспаков " +
                    std::to_string(r.resource_packs.size());
            }
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
            wake_ui_loop();
            return;
        }

        {
            std::lock_guard lock(modrinth.mutex);
            if (proj_type == "resourcepack") {
                modrinth.ready_mount_resource_packs.push_back(dl.value());
            } else {
                modrinth.ready_mount_mods.push_back(dl.value());
            }
            modrinth.completion_severity = StatusSeverity::Success;
            modrinth.completion_message =
                std::string(was_cached ? "Подключено из кэша: " : "Скачано и подключено: ") +
                file.filename;
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
        }
        wake_ui_loop();
    });
}

void AppState::start_mrpack_install_and_mount(const std::filesystem::path& mrpack_path) {
    join_modrinth_worker_if_needed();
    if (is_modrinth_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей загрузки Modrinth.");
        return;
    }

    const std::filesystem::path install_dir =
        modrinth_cache_dir() / "packs" / mrpack_path.stem();

    {
        std::lock_guard lock(modrinth.mutex);
        modrinth.running = true;
        modrinth.worker_finished = false;
        modrinth.stage = "Установка " + mmep::io::path_to_utf8(mrpack_path.filename()) + "...";
        modrinth.progress_now = 0;
        modrinth.progress_total = 0;
    }

    modrinth_worker_thread_ = std::thread([this, mrpack_path, install_dir]() {
        auto on_status = [this](std::string_view st) {
            std::lock_guard lock(modrinth.mutex);
            modrinth.stage = std::string(st);
        };
        auto on_progress = [this](std::uint64_t now, std::uint64_t total) {
            std::lock_guard lock(modrinth.mutex);
            modrinth.progress_now = now;
            modrinth.progress_total = total;
        };

        auto inst = mmep::net::install_mrpack_archive(mrpack_path, install_dir, on_status, on_progress);
        {
            std::lock_guard lock(modrinth.mutex);
            if (!inst) {
                modrinth.completion_severity = StatusSeverity::Error;
                modrinth.completion_message = "Ошибка установки .mrpack: " + inst.error().message;
            } else {
                const auto& r = inst.value();
                modrinth.ready_mount_mods = r.mod_jars;
                modrinth.ready_mount_resource_packs = r.resource_packs;
                modrinth.completion_severity = StatusSeverity::Success;
                modrinth.completion_message =
                    "Модпак " + r.index.name + " установлен: модов " +
                    std::to_string(r.mod_jars.size()) + ", паков " +
                    std::to_string(r.resource_packs.size()) + " (скачано " +
                    std::to_string(r.downloaded_files.size()) + ", кэш " +
                    std::to_string(r.cached_files.size()) + ")";
            }
            modrinth.has_completion_notice = true;
            modrinth.running = false;
            modrinth.worker_finished = true;
            modrinth.stage.clear();
        }
        wake_ui_loop();
    });
}

void AppState::copy_selection_to_clipboard() {
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир, чтобы скопировать выделение.");
        return;
    }
    if (is_job_running() && !is_streaming_3d_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой задачи.");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    }

    const auto [lo, hi] = normalized_selection();
    auto res = mmep::world::copy_box_from_session(*session, lo, hi, true, true);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка копирования в буфер: " + res.error().message);
        return;
    }

    clipboard = std::move(res.value());
    clipboard_rotation_turns = 0;
    log_status(
        StatusSeverity::Success,
        "Скопировано в буфер: " + std::to_string(clipboard->width) + "x" +
            std::to_string(clipboard->height) + "x" + std::to_string(clipboard->length) +
            " (блоков: " + std::to_string(clipboard->non_air_count()) +
            ", BlockEntities: " + std::to_string(clipboard->block_entities.size()) +
            "). Нажмите Ctrl+V для штампа вставки.");
}

void AppState::cut_selection_to_clipboard() {
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир, чтобы вырезать выделение.");
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только чтения (Read-Only).");
        return;
    }
    if (is_job_running() && !is_streaming_3d_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой задачи.");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    }

    const auto [lo, hi] = normalized_selection();
    auto res = mmep::world::cut_box_from_session(*session, lo, hi, true, true);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка вырезания области: " + res.error().message);
        return;
    }

    clipboard = std::move(res.value());
    clipboard_rotation_turns = 0;
    map_2d_dirty_needs_refresh = true;
    remesh_dirty_bounds(lo, hi);
    if (viewport_mode == ViewportMode::Map2D) {
        start_map_2d_job();
    }
    log_status(
        StatusSeverity::Success,
        "Вырезано в буфер: " + std::to_string(clipboard->width) + "x" +
            std::to_string(clipboard->height) + "x" + std::to_string(clipboard->length) +
            " (блоков: " + std::to_string(clipboard->non_air_count()) +
            "). Нажмите Ctrl+V для штампа или Ctrl+Z для отмены.");
}

void AppState::import_schem_to_clipboard(const std::filesystem::path& path) {
    auto imp = mmep::exporter::import_schem_file(path);
    if (!imp) {
        log_status(StatusSeverity::Error, "Ошибка импорта .schem: " + imp.error().message);
        return;
    }

    const int ver = imp.value().schem_version;
    clipboard = std::move(imp.value().clipboard);
    clipboard_rotation_turns = 0;
    editor_tool = EditorTool::PasteStamp;
    if (session != nullptr && viewport_mode == ViewportMode::Map2D) {
        set_viewport_mode(ViewportMode::Perspective3D);
    }
    log_status(
        StatusSeverity::Success,
        "Схематика «" + clipboard->name + "» (Sponge v" + std::to_string(ver) + ") загружена в штамп: " +
            std::to_string(clipboard->width) + "x" + std::to_string(clipboard->height) + "x" +
            std::to_string(clipboard->length) + " (блоков: " +
            std::to_string(clipboard->non_air_count()) + ", BE: " +
            std::to_string(clipboard->block_entities.size()) + "). ЛКМ в 3D — вставить, R — поворот.");
}

void AppState::rotate_clipboard_90(int quarter_turns_cw) {
    if (!clipboard.has_value() || clipboard->empty()) {
        return;
    }
    clipboard->rotate_y_90(quarter_turns_cw);
    clipboard_rotation_turns = ((clipboard_rotation_turns + quarter_turns_cw) % 4 + 4) % 4;
    log_status(
        StatusSeverity::Info,
        "Штамп повернут (" + std::to_string(clipboard_rotation_turns * 90) + "°): " +
            std::to_string(clipboard->width) + "x" + std::to_string(clipboard->height) + "x" +
            std::to_string(clipboard->length));
}

void AppState::flip_clipboard(bool flip_x, bool flip_z) {
    if (!clipboard.has_value() || clipboard->empty()) {
        return;
    }
    clipboard->flip(flip_x, flip_z);
    log_status(
        StatusSeverity::Info,
        std::string("Штамп отражён по ") + (flip_x ? (flip_z ? "X и Z" : "X") : "Z") + ".");
}

mmep::world::BlockPos AppState::resolve_clipboard_paste_anchor(
    mmep::world::BlockPos target_block) const noexcept {
    if (!clipboard.has_value() || !paste_center_xz) {
        return target_block;
    }
    return mmep::world::BlockPos{
        target_block.x - (clipboard->width / 2),
        target_block.y,
        target_block.z - (clipboard->length / 2)
    };
}

void AppState::paste_clipboard_at(mmep::world::BlockPos target_block) {
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир, чтобы вставить штамп.");
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только чтения (Read-Only).");
        return;
    }
    if (!clipboard.has_value() || clipboard->empty()) {
        log_status(StatusSeverity::Warning, "Буфер обмена пуст. Скопируйте область (Ctrl+C) или загрузите .schem.");
        return;
    }
    if (is_job_running() && !is_streaming_3d_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей фоновой задачи.");
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    }

    const auto anchor = resolve_clipboard_paste_anchor(target_block);
    mmep::world::PasteOptions opts{};
    opts.skip_air = paste_skip_air;
    opts.include_block_entities = paste_include_block_entities;
    opts.paste_biomes = paste_biomes;
    opts.record_undo = true;
    opts.skip_missing_chunks = true;

    auto res = mmep::world::paste_clipboard_into_session(*session, *clipboard, anchor, opts);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка вставки штампа: " + res.error().message);
        return;
    }

    const auto& ps = res.value();
    map_2d_dirty_needs_refresh = true;
    if (ps.has_dirty_bounds) {
        remesh_dirty_bounds(ps.dirty_min, ps.dirty_max);
    }
    if (viewport_mode == ViewportMode::Map2D) {
        start_map_2d_job();
    }

    std::string msg =
        "Вставлен штамп «" + clipboard->name + "» в (" +
        std::to_string(anchor.x) + ", " + std::to_string(anchor.y) + ", " + std::to_string(anchor.z) +
        "): блоков " + std::to_string(ps.blocks_pasted) +
        ", чанков " + std::to_string(ps.chunks_touched);
    if (ps.block_entities_pasted > 0) {
        msg += ", BE " + std::to_string(ps.block_entities_pasted);
    }
    if (ps.blocks_clipped_y > 0) {
        msg += " [обрезано за пределом высоты Y: " + std::to_string(ps.blocks_clipped_y) + "]";
    }
    if (ps.chunks_skipped > 0) {
        msg += " [пропущено несуществующих ч.: " + std::to_string(ps.chunks_skipped) + "]";
    }
    log_status(StatusSeverity::Success, std::move(msg));
}

void AppState::clear_clipboard() {
    clipboard.reset();
    clipboard_rotation_turns = 0;
    if (editor_tool == EditorTool::PasteStamp) {
        editor_tool = EditorTool::SelectBox;
    }
    log_status(StatusSeverity::Info, "Буфер обмена очищен.");
}

bool AppState::is_mojang_job_running() const {
    std::lock_guard lock(mojang.mutex);
    return mojang.running;
}

void AppState::join_mojang_worker_if_needed() {
    bool finished = false;
    {
        std::lock_guard lock(mojang.mutex);
        finished = mojang.worker_finished;
    }
    if (finished && mojang_worker_thread_.joinable()) {
        mojang_worker_thread_.join();
        std::lock_guard lock(mojang.mutex);
        mojang.worker_finished = false;
    }
}

std::filesystem::path AppState::mojang_data_dir() const {
    if (const std::string custom = get_env_str("MMEP_DATA_DIR"); !custom.empty()) {
        return mmep::io::path_from_utf8(custom) / "mc-data";
    }
#ifdef _WIN32
    if (const std::string local_app = get_env_str("LOCALAPPDATA"); !local_app.empty()) {
        return mmep::io::path_from_utf8(local_app) / "mmep" / "mc-data";
    }
#else
    if (const std::string xdg = get_env_str("XDG_DATA_HOME"); !xdg.empty()) {
        return mmep::io::path_from_utf8(xdg) / "mmep" / "mc-data";
    }
    if (const std::string home = get_env_str("HOME"); !home.empty()) {
        return mmep::io::path_from_utf8(home) / ".local" / "share" / "mmep" / "mc-data";
    }
#endif
    return std::filesystem::temp_directory_path() / "mmep-mc-data";
}

void AppState::start_mojang_fetch_manifest() {
    join_mojang_worker_if_needed();
    if (is_mojang_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей операции Mojang.");
        return;
    }

    {
        std::lock_guard lock(mojang.mutex);
        mojang.running = true;
        mojang.worker_finished = false;
        mojang.stage = "Загрузка списка версий с piston-meta.mojang.com...";
        mojang.progress_now = 0;
        mojang.progress_total = 0;
    }

    mojang_worker_thread_ = std::thread([this]() {
        auto res = mmep::net::fetch_mojang_manifest();
        {
            std::lock_guard lock(mojang.mutex);
            if (!res) {
                mojang.completion_severity = StatusSeverity::Error;
                mojang.completion_message = "Ошибка загрузки списка версий Mojang: " + res.error().message;
            } else {
                const std::size_t total = res.value().size();
                mojang.ready_manifest = std::move(res.value());
                mojang.completion_severity = StatusSeverity::Success;
                mojang.completion_message =
                    "Загружен официальный манифест Mojang: версий " + std::to_string(total) + ".";
            }
            mojang.has_completion_notice = true;
            mojang.running = false;
            mojang.worker_finished = true;
            mojang.stage.clear();
        }
        wake_ui_loop();
    });
}

void AppState::start_mojang_install_version(const mmep::net::MojangVersionEntry& entry) {
    join_mojang_worker_if_needed();
    if (is_mojang_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущей загрузки Mojang.");
        return;
    }

    const std::filesystem::path data_dir = mojang_data_dir();
    {
        std::lock_guard lock(mojang.mutex);
        mojang.running = true;
        mojang.worker_finished = false;
        mojang.stage = "Подготовка загрузки Minecraft " + entry.id + "...";
        mojang.progress_now = 0;
        mojang.progress_total = 0;
    }

    mojang_worker_thread_ = std::thread([this, entry, data_dir]() {
        auto on_status = [this](std::string_view st) {
            std::lock_guard lock(mojang.mutex);
            mojang.stage = std::string(st);
        };
        auto on_progress = [this](std::uint64_t now, std::uint64_t total) {
            std::lock_guard lock(mojang.mutex);
            mojang.progress_now = now;
            mojang.progress_total = total;
        };

        auto inst = mmep::net::install_mojang_version(entry, data_dir, on_status, on_progress);
        {
            std::lock_guard lock(mojang.mutex);
            if (!inst) {
                mojang.completion_severity = StatusSeverity::Error;
                mojang.completion_message =
                    "Ошибка скачивания client.jar (" + entry.id + "): " + inst.error().message;
            } else {
                const auto& r = inst.value();
                mojang.ready_client_jar = r.client_jar;
                mojang.completion_severity = StatusSeverity::Success;
                mojang.completion_message =
                    "Клиент Minecraft " + r.version_id + " " +
                    (r.client_was_cached ? "подключён из кэша (SHA-1 OK)" : "скачан и проверен по SHA-1") +
                    (r.ru_lang_installed ? " + ru_ru.json" : "") + ".";
            }
            mojang.has_completion_notice = true;
            mojang.running = false;
            mojang.worker_finished = true;
            mojang.stage.clear();
        }
        wake_ui_loop();
    });
}

// ============================================================================
// Локальные ресурсы текущей карты (отделены от глобального стека модов/паков)
// ============================================================================

void AppState::add_local_mod_source(const std::filesystem::path& path) {
    if (session == nullptr || path.empty()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    std::error_code ec;
    const auto norm = std::filesystem::weakly_canonical(path, ec);
    const auto& final_p = ec ? path : norm;
    for (const auto& existing : local_mods) {
        if (existing.path == final_p) {
            return;
        }
    }
    const std::string fname = mmep::io::path_to_utf8(final_p.filename());
    mmep::assets::SourceDescriptor desc{};
    desc.id = make_unique_source_id(local_mods, "lmod", fname);
    desc.display_name = fname;
    desc.layer = mmep::assets::SourceLayer::Mod;
    desc.path = final_p;
    desc.enabled = true;
    desc.order_in_layer = static_cast<int>(local_mods.size());
    local_mods.push_back(std::move(desc));
    rebuild_vfs();
    log_status(StatusSeverity::Success, "Локальный мод карты добавлен: " + fname);
}

void AppState::add_local_mods_from_directory(const std::filesystem::path& dir_path) {
    if (session == nullptr || dir_path.empty()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(dir_path, ec) || ec) {
        return;
    }
    std::size_t added = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir_path, ec)) {
        if (ec) {
            break;
        }
        if (!entry.is_regular_file(ec) || ec) {
            continue;
        }
        const std::string fname = mmep::io::path_to_utf8(entry.path().filename());
        std::string lower = fname;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (!lower.ends_with(".jar") && !lower.ends_with(".zip")) {
            continue;
        }
        const auto norm = std::filesystem::weakly_canonical(entry.path(), ec);
        const auto& final_p = ec ? entry.path() : norm;
        bool dup = false;
        for (const auto& ex : local_mods) {
            if (ex.path == final_p) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        mmep::assets::SourceDescriptor desc{};
        desc.id = make_unique_source_id(local_mods, "lmod", fname);
        desc.display_name = fname;
        desc.layer = mmep::assets::SourceLayer::Mod;
        desc.path = final_p;
        desc.enabled = true;
        desc.order_in_layer = static_cast<int>(local_mods.size());
        local_mods.push_back(std::move(desc));
        ++added;
    }
    if (added > 0) {
        rebuild_vfs();
        log_status(
            StatusSeverity::Success,
            "Локальные моды карты добавлены из папки: +" + std::to_string(added));
    }
}

void AppState::add_local_resource_pack_source(const std::filesystem::path& path) {
    if (session == nullptr || path.empty()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    std::error_code ec;
    const auto norm = std::filesystem::weakly_canonical(path, ec);
    const auto& final_p = ec ? path : norm;
    for (const auto& existing : local_resource_packs) {
        if (existing.path == final_p) {
            return;
        }
    }
    const std::string fname = mmep::io::path_to_utf8(final_p.filename());
    mmep::assets::SourceDescriptor desc{};
    desc.id = make_unique_source_id(local_resource_packs, "lrp", fname);
    desc.display_name = fname;
    desc.layer = mmep::assets::SourceLayer::ResourcePack;
    desc.path = final_p;
    desc.enabled = true;
    local_resource_packs.insert(local_resource_packs.begin(), std::move(desc));
    rebuild_vfs();
    log_status(StatusSeverity::Success, "Локальный ресурспак карты добавлен: " + fname);
}

void AppState::set_local_mod_enabled(std::size_t idx, bool enabled) {
    if (idx >= local_mods.size() || local_mods[idx].enabled == enabled) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    local_mods[idx].enabled = enabled;
    rebuild_vfs();
}

void AppState::remove_local_mod(std::size_t idx) {
    if (idx >= local_mods.size()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    local_mods.erase(local_mods.begin() + static_cast<std::ptrdiff_t>(idx));
    if (selected_local_mod_idx >= static_cast<int>(local_mods.size())) {
        selected_local_mod_idx = static_cast<int>(local_mods.size()) - 1;
    }
    rebuild_vfs();
}

void AppState::clear_local_mods() {
    if (local_mods.empty()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    local_mods.clear();
    selected_local_mod_idx = -1;
    rebuild_vfs();
}

void AppState::set_local_resource_pack_enabled(std::size_t idx, bool enabled) {
    if (idx >= local_resource_packs.size() || local_resource_packs[idx].enabled == enabled) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    local_resource_packs[idx].enabled = enabled;
    rebuild_vfs();
}

void AppState::remove_local_resource_pack(std::size_t idx) {
    if (idx >= local_resource_packs.size()) {
        return;
    }
    if (is_streaming_3d_running()) {
        cancel_and_join_worker();
    } else if (is_job_running()) {
        return;
    }
    local_resource_packs.erase(local_resource_packs.begin() + static_cast<std::ptrdiff_t>(idx));
    rebuild_vfs();
}

// ============================================================================
// Слои правок пользователя (как в Photoshop)
// ============================================================================

void AppState::create_edit_layer(std::string name) {
    if (session == nullptr) {
        return;
    }
    const std::uint64_t id = edit_layers.create_layer(std::move(name));
    if (const auto* layer = edit_layers.find_layer(id)) {
        record_world_history("Новый слой правок", layer->name);
        log_status(StatusSeverity::Info, "Создан слой правок: " + layer->name);
    }
}

void AppState::toggle_edit_layer_visible(std::uint64_t layer_id) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    const auto* layer = edit_layers.find_layer(layer_id);
    if (layer == nullptr) {
        return;
    }
    const bool next_vis = !layer->visible;
    auto res = edit_layers.set_layer_visible(*session, layer_id, next_vis);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка переключения слоя: " + res.error().message);
        return;
    }
    if (!res.value().empty()) {
        remesh_chunks_incremental(res.value(), true);
        map_2d_dirty_needs_refresh = true;
    }
}

void AppState::flatten_edit_layer(std::uint64_t layer_id) {
    const auto* layer = edit_layers.find_layer(layer_id);
    const std::string lname = layer ? layer->name : std::string{};
    if (edit_layers.flatten_layer(layer_id)) {
        record_world_history("Сведение слоя в мир", lname);
        log_status(StatusSeverity::Success, "Слой «" + lname + "» сведён в базовый мир.");
    }
}

void AppState::delete_edit_layer(std::uint64_t layer_id) {
    if (session == nullptr || is_job_running()) {
        return;
    }
    const auto* layer = edit_layers.find_layer(layer_id);
    const std::string lname = layer ? layer->name : std::string{};
    auto res = edit_layers.delete_layer(*session, layer_id);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка удаления слоя: " + res.error().message);
        return;
    }
    if (!res.value().empty()) {
        remesh_chunks_incremental(res.value(), true);
        map_2d_dirty_needs_refresh = true;
    }
    record_world_history("Удаление слоя правок", lname);
    log_status(StatusSeverity::Info, "Слой «" + lname + "» удалён (его правки отменены).");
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

void AppState::save_mmep_project(const std::filesystem::path& mmep_path) {
    if (session == nullptr || mmep_path.empty()) {
        return;
    }
    mmep_metadata.world_path = mmep::io::path_to_utf8(current_world_dir);
    mmep_metadata.dimension_id = session->dimension().id;
    mmep_metadata.data_version = session->world_data_version();
    mmep_metadata.safe_copy_mode = session->is_safe_copy_mode();
    mmep_metadata.local_mods.clear();
    for (const auto& m : local_mods) {
        mmep_metadata.local_mods.push_back({mmep::io::path_to_utf8(m.path), m.enabled});
    }
    mmep_metadata.local_resource_packs.clear();
    for (const auto& rp : local_resource_packs) {
        mmep_metadata.local_resource_packs.push_back({mmep::io::path_to_utf8(rp.path), rp.enabled});
    }
    record_world_history("Сохранение проекта .mmep", mmep::io::path_to_utf8(mmep_path.filename()));

    auto res = mmep::world::save_mmep_project_file(mmep_path, mmep_metadata);
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка записи .mmep: " + res.error().message);
        return;
    }
    log_status(StatusSeverity::Success, "Метаданные проекта сохранены: " + mmep::io::path_to_utf8(mmep_path));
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
    mmep_metadata = loaded;
    local_mods.clear();
    local_resource_packs.clear();
    std::error_code ec;
    for (const auto& m : loaded.local_mods) {
        const auto p = mmep::io::path_from_utf8(m.path);
        if (!p.empty() && std::filesystem::exists(p, ec) && !ec) {
            mmep::assets::SourceDescriptor d{};
            const std::string fname = mmep::io::path_to_utf8(p.filename());
            d.id = make_unique_source_id(local_mods, "lmod", fname);
            d.display_name = fname;
            d.layer = mmep::assets::SourceLayer::Mod;
            d.path = p;
            d.enabled = m.enabled;
            local_mods.push_back(std::move(d));
        }
    }
    for (const auto& rp : loaded.local_resource_packs) {
        const auto p = mmep::io::path_from_utf8(rp.path);
        if (!p.empty() && std::filesystem::exists(p, ec) && !ec) {
            mmep::assets::SourceDescriptor d{};
            const std::string fname = mmep::io::path_to_utf8(p.filename());
            d.id = make_unique_source_id(local_resource_packs, "lrp", fname);
            d.display_name = fname;
            d.layer = mmep::assets::SourceLayer::ResourcePack;
            d.path = p;
            d.enabled = rp.enabled;
            local_resource_packs.push_back(std::move(d));
        }
    }
    if (!local_mods.empty() || !local_resource_packs.empty()) {
        rebuild_vfs();
    }
    log_status(
        StatusSeverity::Success,
        "Проект .mmep загружен (записей истории: " + std::to_string(mmep_metadata.history.size()) + ")");
}

// ============================================================================
// Глобальный неблокирующий список автосохранений для всех карт
// ============================================================================

void AppState::refresh_global_autosaves() {
    global_autosaves.clear();
    const std::filesystem::path base =
        !settings.autosave_custom_dir.empty()
            ? mmep::io::path_from_utf8(settings.autosave_custom_dir)
            : resolve_autosave_root_dir();

    std::error_code ec;
    if (!std::filesystem::is_directory(base, ec) || ec) {
        return;
    }

    std::unordered_map<std::string, std::pair<std::string, std::filesystem::path>> key_lookup;
    auto register_known_world = [&](const std::string& name, const std::filesystem::path& wdir) {
        for (const char* dim : {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"}) {
            key_lookup[make_autosave_dir_key(wdir, dim)] = {name, wdir};
        }
    };
    for (const auto& rw : settings.recent_worlds) {
        register_known_world(rw.name, mmep::io::path_from_utf8(rw.path));
    }
    for (const auto& inst : local_instances) {
        for (const auto& w : inst.worlds) {
            register_known_world(w.name, w.path);
        }
    }

    for (const auto& entry : std::filesystem::directory_iterator(base, ec)) {
        if (ec) {
            break;
        }
        if (!entry.is_directory(ec) || ec) {
            continue;
        }
        const std::filesystem::path world_root = entry.path();
        const std::string dir_key = mmep::io::path_to_utf8(world_root.filename());

        std::vector<AutosaveVersionEntry> versions;
        auto try_inspect = [&](const std::filesystem::path& p, std::string kind) {
            auto r = mmep::world::inspect_autosave_snapshot(p);
            if (r && r.value().has_value() && !r.value()->chunks.empty()) {
                versions.push_back(AutosaveVersionEntry{p, std::move(kind), *r.value()});
            }
        };
        try_inspect(world_root, "Автосохранение");
        for (const auto& sub : std::filesystem::directory_iterator(world_root, ec)) {
            if (ec) {
                break;
            }
            if (!sub.is_directory(ec) || ec) {
                continue;
            }
            const std::string sname = mmep::io::path_to_utf8(sub.path().filename());
            if (sname == "quit") {
                try_inspect(sub.path(), "Последний сеанс");
            } else if (sname.starts_with("autosave_")) {
                try_inspect(sub.path(), "Автосохранение");
            }
        }
        if (versions.empty()) {
            continue;
        }
        std::sort(versions.begin(), versions.end(), [](const auto& a, const auto& b) {
            return a.info.saved_at_unix > b.info.saved_at_unix;
        });

        GlobalAutosaveEntry item{};
        item.root_dir = world_root;
        item.latest_snapshot_dir = versions.front().dir;
        item.kind_label = versions.front().kind_label;
        item.chunk_count = versions.front().info.chunks.size();
        item.version_count = versions.size();
        item.saved_at_unix = versions.front().info.saved_at_unix;
        item.dimension_id = versions.front().info.dimension_id.empty()
            ? "minecraft:overworld"
            : versions.front().info.dimension_id;

        const auto meta_path = world_root / "world_meta.json";
        if (std::filesystem::is_regular_file(meta_path, ec) && !ec) {
            try {
                std::ifstream in(meta_path, std::ios::binary);
                auto j = nlohmann::json::parse(in, nullptr, false);
                if (j.is_object()) {
                    item.world_name = j.value("world_name", std::string{});
                    item.world_dir = mmep::io::path_from_utf8(j.value("world_dir", std::string{}));
                    if (j.contains("dimension_id") && j["dimension_id"].is_string()) {
                        item.dimension_id = j["dimension_id"].get<std::string>();
                    }
                }
            } catch (...) {
            }
        }
        if (item.world_dir.empty()) {
            if (auto it = key_lookup.find(dir_key); it != key_lookup.end()) {
                item.world_name = it->second.first;
                item.world_dir = it->second.second;
            } else {
                const auto us = dir_key.rfind('_');
                item.world_name = (us != std::string::npos && us > 0) ? dir_key.substr(0, us) : dir_key;
            }
        }
        if (item.world_name.empty() && !item.world_dir.empty()) {
            item.world_name = mmep::io::path_to_utf8(item.world_dir.filename());
        }
        global_autosaves.push_back(std::move(item));
    }

    std::sort(global_autosaves.begin(), global_autosaves.end(), [](const auto& a, const auto& b) {
        return a.saved_at_unix > b.saved_at_unix;
    });
}

void AppState::open_and_restore_global_autosave(std::size_t index) {
    if (index >= global_autosaves.size()) {
        return;
    }
    const GlobalAutosaveEntry item = global_autosaves[index];
    if (item.world_dir.empty()) {
        log_status(
            StatusSeverity::Warning,
            "Путь к миру для этого старого автосохранения неизвестен. Сначала откройте мир вручную.");
        return;
    }
    if (!open_world(item.world_dir, item.dimension_id)) {
        return;
    }
    restore_autosave_from_dir(item.latest_snapshot_dir);
}

void AppState::discard_global_autosave(std::size_t index) {
    if (index >= global_autosaves.size()) {
        return;
    }
    const auto root = global_autosaves[index].root_dir;
    mmep::world::clear_autosave_snapshot(root);
    refresh_global_autosaves();
    log_status(StatusSeverity::Info, "Автосохранение удалено.");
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
        push_out("  /tp <x> <y> <z>     — телепорт камеры на точные координаты");
        push_out("  /tp <x> <z>         — телепорт на поверхность в точке (X, Z)");
        push_out("  /tp spawn           — телепорт на точку спавна мира");
        push_out("  /gm <fly|walk|1|0>  — переключить полёт (Creative/Spectator) или ходьбу");
        push_out("  /load               — загрузить 3D-область вокруг текущей камеры");
        return;
    }

    if (cmd == "tp" || cmd == "teleport") {
        std::string arg1;
        if (!(iss >> arg1)) {
            push_out("Использование: /tp <x> <y> <z> | /tp <x> <z> | /tp spawn");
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
            map_2d_view.center_x = p.x;
            map_2d_view.center_z = p.z;
            cursor_block = *world_spawn;
            camera_velocity = glm::dvec3(0.0, 0.0, 0.0);
            push_out("Телепорт на спавн: (" + std::to_string(world_spawn->x) + ", " +
                     std::to_string(world_spawn->y) + ", " + std::to_string(world_spawn->z) + ")");
            log_status(StatusSeverity::Info, "Телепорт на спавн выполнен.");
            return;
        }

        try {
            const double a = std::stod(arg1);
            double b = 0.0;
            double c = 0.0;
            if (!(iss >> b)) {
                push_out("Недостаточно координат. Пример: /tp 120 72 -45 или /tp 120 -45");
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
                    static_cast<std::int32_t>(std::floor(tx)),
                    static_cast<std::int32_t>(std::floor(tz)));
                ty = sy.has_value() ? static_cast<double>(*sy + 3) : static_cast<double>(world_bounds_max_y);
            }
            camera.set_position(glm::dvec3(tx, ty, tz));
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
            push_out("Телепорт: (" + std::to_string(static_cast<int>(std::round(tx))) + ", " +
                     std::to_string(static_cast<int>(std::round(ty))) + ", " +
                     std::to_string(static_cast<int>(std::round(tz))) + ")");
            if (viewport_mode != ViewportMode::Map2D && session != nullptr && stream_auto_follow_camera) {
                start_viewport_mesh_around_camera(false);
            }
        } catch (...) {
            push_out("Некорректные числа в /tp. Пример: /tp 0 80 0");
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
