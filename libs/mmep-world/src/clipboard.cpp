// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/clipboard.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/compression.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <map>
#include <set>
#include <unordered_map>

namespace mmep::world {
namespace {

constexpr std::int64_t kMaxClipboardVolume = 256LL * 1024LL * 1024LL; // 256M voxels safety cap

std::string_view trim_ws(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string rotate_cardinal_cw(std::string_view dir) {
    if (dir == "north") return "east";
    if (dir == "east")  return "south";
    if (dir == "south") return "west";
    if (dir == "west")  return "north";
    return std::string(dir);
}

std::string flip_cardinal_x(std::string_view dir) {
    if (dir == "east") return "west";
    if (dir == "west") return "east";
    return std::string(dir);
}

std::string flip_cardinal_z(std::string_view dir) {
    if (dir == "north") return "south";
    if (dir == "south") return "north";
    return std::string(dir);
}

std::string transform_compound_direction_cw(std::string_view val) {
    const auto sep = val.find('_');
    if (sep == std::string_view::npos) {
        return rotate_cardinal_cw(val);
    }
    const std::string_view a = val.substr(0, sep);
    const std::string_view b = val.substr(sep + 1);
    // Rail corners: north_east -> south_east -> south_west -> north_west
    if (val == "north_south") return "east_west";
    if (val == "east_west")   return "north_south";
    if (val == "north_east")  return "south_east";
    if (val == "south_east")  return "south_west";
    if (val == "south_west")  return "north_west";
    if (val == "north_west")  return "north_east";
    if (a == "ascending") {
        return "ascending_" + rotate_cardinal_cw(b);
    }
    // Jigsaw/crafter orientation e.g. north_up, up_east, down_south
    return rotate_cardinal_cw(a) + "_" + rotate_cardinal_cw(b);
}

std::string transform_compound_direction_flip(std::string_view val, bool flip_x, bool flip_z) {
    auto flip_one = [&](std::string_view tok) -> std::string {
        std::string s(tok);
        if (flip_x) s = flip_cardinal_x(s);
        if (flip_z) s = flip_cardinal_z(s);
        return s;
    };

    if (val == "north_east" || val == "north_west" || val == "south_east" || val == "south_west") {
        const auto sep = val.find('_');
        std::string ns = flip_one(val.substr(0, sep));
        std::string ew = flip_one(val.substr(sep + 1));
        return ns + "_" + ew;
    }
    if (val.starts_with("ascending_")) {
        return "ascending_" + flip_one(val.substr(10));
    }
    // Stairs inner/outer shapes flip left <-> right on odd number of axis flips
    const bool flip_parity = (flip_x != flip_z);
    if (flip_parity) {
        if (val == "inner_left")  return "inner_right";
        if (val == "inner_right") return "inner_left";
        if (val == "outer_left")  return "outer_right";
        if (val == "outer_right") return "outer_left";
    }
    const auto sep = val.find('_');
    if (sep != std::string_view::npos) {
        return flip_one(val.substr(0, sep)) + "_" + flip_one(val.substr(sep + 1));
    }
    return flip_one(val);
}

BlockState rotate_block_state_cw_once(const BlockState& in) {
    if (in.properties.empty()) {
        return in;
    }
    BlockState out = in;
    out.raw_palette_nbt.reset();
    out.compact_string_form = false;

    auto& props = out.properties;
    if (auto it = props.find("facing"); it != props.end()) {
        it->second = rotate_cardinal_cw(it->second);
    }
    if (auto it = props.find("axis"); it != props.end()) {
        if (it->second == "x") {
            it->second = "z";
        } else if (it->second == "z") {
            it->second = "x";
        }
    }
    if (auto it = props.find("rotation"); it != props.end()) {
        int rot = 0;
        const auto res = std::from_chars(it->second.data(), it->second.data() + it->second.size(), rot);
        if (res.ec == std::errc{} && res.ptr == it->second.data() + it->second.size()) {
            it->second = std::to_string(((rot + 4) % 16 + 16) % 16);
        }
    }
    if (auto it = props.find("orientation"); it != props.end()) {
        it->second = transform_compound_direction_cw(it->second);
    }
    if (auto it = props.find("shape"); it != props.end()) {
        it->second = transform_compound_direction_cw(it->second);
    }

    // Rotate 4-way directional properties (fences, walls, panes, redstone, vines, mushrooms)
    const bool has_cardinal =
        props.contains("north") || props.contains("east") ||
        props.contains("south") || props.contains("west");
    if (has_cardinal) {
        std::optional<std::string> old_n, old_e, old_s, old_w;
        if (auto it = props.find("north"); it != props.end()) { old_n = it->second; props.erase(it); }
        if (auto it = props.find("east");  it != props.end()) { old_e = it->second; props.erase(it); }
        if (auto it = props.find("south"); it != props.end()) { old_s = it->second; props.erase(it); }
        if (auto it = props.find("west");  it != props.end()) { old_w = it->second; props.erase(it); }
        if (old_n) props["east"]  = *old_n;
        if (old_e) props["south"] = *old_e;
        if (old_s) props["west"]  = *old_s;
        if (old_w) props["north"] = *old_w;
    }

    return out;
}

} // namespace

io::Result<BlockState> parse_blockstate_string(std::string_view text) {
    text = trim_ws(text);
    if (text.empty()) {
        return io::make_error("Empty blockstate string");
    }

    BlockState st;
    const auto bracket = text.find('[');
    std::string_view id_part = (bracket == std::string_view::npos) ? text : text.substr(0, bracket);
    id_part = trim_ws(id_part);
    if (id_part.empty()) {
        return io::make_error("Missing block ID in blockstate string");
    }

    if (id_part.find(':') == std::string_view::npos) {
        st.id = "minecraft:" + std::string(id_part);
    } else {
        st.id = std::string(id_part);
    }

    if (bracket != std::string_view::npos) {
        const auto close = text.rfind(']');
        if (close == std::string_view::npos || close < bracket) {
            return io::make_error("Unclosed '[' in blockstate string: " + std::string(text));
        }
        std::string_view body = text.substr(bracket + 1, close - bracket - 1);
        std::size_t pos = 0;
        while (pos < body.size()) {
            const auto comma = body.find(',', pos);
            const std::string_view pair = (comma == std::string_view::npos)
                ? body.substr(pos)
                : body.substr(pos, comma - pos);
            const auto eq = pair.find('=');
            if (eq != std::string_view::npos) {
                const auto k = trim_ws(pair.substr(0, eq));
                const auto v = trim_ws(pair.substr(eq + 1));
                if (!k.empty()) {
                    st.properties[std::string(k)] = std::string(v);
                }
            }
            if (comma == std::string_view::npos) {
                break;
            }
            pos = comma + 1;
        }
    }

    return st;
}

BlockState transform_block_state_rotate_y_90(const BlockState& state, int quarter_turns_cw) {
    const int turns = ((quarter_turns_cw % 4) + 4) % 4;
    if (turns == 0) {
        return state;
    }
    BlockState cur = state;
    for (int i = 0; i < turns; ++i) {
        cur = rotate_block_state_cw_once(cur);
    }
    return cur;
}

BlockState transform_block_state_flip(const BlockState& state, bool flip_x, bool flip_z) {
    if ((!flip_x && !flip_z) || state.properties.empty()) {
        return state;
    }
    BlockState out = state;
    out.raw_palette_nbt.reset();
    out.compact_string_form = false;
    auto& props = out.properties;

    const bool flip_parity = (flip_x != flip_z);

    if (auto it = props.find("facing"); it != props.end()) {
        if (flip_x) it->second = flip_cardinal_x(it->second);
        if (flip_z) it->second = flip_cardinal_z(it->second);
    }
    if (auto it = props.find("rotation"); it != props.end()) {
        int rot = 0;
        const auto res = std::from_chars(it->second.data(), it->second.data() + it->second.size(), rot);
        if (res.ec == std::errc{} && res.ptr == it->second.data() + it->second.size()) {
            if (flip_x) rot = (16 - rot) % 16;
            if (flip_z) rot = (24 - rot) % 16;
            it->second = std::to_string((rot + 16) % 16);
        }
    }
    if (flip_parity) {
        if (auto it = props.find("hinge"); it != props.end()) {
            if (it->second == "left") it->second = "right";
            else if (it->second == "right") it->second = "left";
        }
        if (auto it = props.find("type"); it != props.end()) {
            if (it->second == "left") it->second = "right";
            else if (it->second == "right") it->second = "left";
        }
    }
    if (auto it = props.find("orientation"); it != props.end()) {
        it->second = transform_compound_direction_flip(it->second, flip_x, flip_z);
    }
    if (auto it = props.find("shape"); it != props.end()) {
        it->second = transform_compound_direction_flip(it->second, flip_x, flip_z);
    }

    if (flip_x) {
        std::optional<std::string> old_e, old_w;
        if (auto it = props.find("east"); it != props.end()) { old_e = it->second; props.erase(it); }
        if (auto it = props.find("west"); it != props.end()) { old_w = it->second; props.erase(it); }
        if (old_e) props["west"] = *old_e;
        if (old_w) props["east"] = *old_w;
    }
    if (flip_z) {
        std::optional<std::string> old_n, old_s;
        if (auto it = props.find("north"); it != props.end()) { old_n = it->second; props.erase(it); }
        if (auto it = props.find("south"); it != props.end()) { old_s = it->second; props.erase(it); }
        if (old_n) props["south"] = *old_n;
        if (old_s) props["north"] = *old_s;
    }

    return out;
}

const BlockState& VoxelClipboard::block_at(std::int32_t x, std::int32_t y, std::int32_t z) const {
    static const BlockState kAir{"minecraft:air", {}, std::nullopt, false};
    if (x < 0 || x >= width || y < 0 || y >= height || z < 0 || z >= length) {
        return kAir;
    }
    const std::size_t idx = index(x, y, z);
    if (idx >= blocks.size()) {
        return kAir;
    }
    const std::uint32_t pid = blocks[idx];
    if (pid >= palette.size()) {
        return kAir;
    }
    return palette[pid];
}

std::size_t VoxelClipboard::non_air_count() const noexcept {
    if (empty() || palette.empty()) {
        return 0;
    }
    std::vector<std::uint8_t> is_air_pid(palette.size(), 0);
    for (std::size_t i = 0; i < palette.size(); ++i) {
        is_air_pid[i] = palette[i].is_air() ? 1 : 0;
    }
    std::size_t count = 0;
    for (const std::uint32_t pid : blocks) {
        if (pid < is_air_pid.size() && !is_air_pid[pid]) {
            ++count;
        }
    }
    return count;
}

VoxelClipboard VoxelClipboard::rotated_y_90(int quarter_turns_cw) const {
    const int turns = ((quarter_turns_cw % 4) + 4) % 4;
    if (turns == 0 || !has_valid_storage()) {
        return *this;
    }

    VoxelClipboard cur = *this;
    for (int step = 0; step < turns; ++step) {
        VoxelClipboard next;
        next.width = cur.length;
        next.height = cur.height;
        next.length = cur.width;
        next.name = cur.name;
        next.data_version = cur.data_version;
        next.source_offset = cur.source_offset;
        next.palette.reserve(cur.palette.size());
        for (const auto& st : cur.palette) {
            next.palette.push_back(transform_block_state_rotate_y_90(st, 1));
        }

        const std::size_t vol = next.volume();
        next.blocks.resize(vol, 0);
        for (std::int32_t y = 0; y < cur.height; ++y) {
            for (std::int32_t z = 0; z < cur.length; ++z) {
                for (std::int32_t x = 0; x < cur.width; ++x) {
                    const std::int32_t nx = (cur.length - 1) - z;
                    const std::int32_t nz = x;
                    next.blocks[next.index(nx, y, nz)] = cur.blocks[cur.index(x, y, z)];
                }
            }
        }

        if (!cur.biomes.empty() && cur.biomes.size() == cur.volume()) {
            next.biome_palette = cur.biome_palette;
            next.biomes.resize(vol, 0);
            for (std::int32_t y = 0; y < cur.height; ++y) {
                for (std::int32_t z = 0; z < cur.length; ++z) {
                    for (std::int32_t x = 0; x < cur.width; ++x) {
                        const std::int32_t nx = (cur.length - 1) - z;
                        const std::int32_t nz = x;
                        next.biomes[next.index(nx, y, nz)] = cur.biomes[cur.index(x, y, z)];
                    }
                }
            }
        }

        next.block_entities.reserve(cur.block_entities.size());
        for (const auto& be : cur.block_entities) {
            ClipboardBlockEntity nbe = be;
            nbe.local_pos.x = (cur.length - 1) - be.local_pos.z;
            nbe.local_pos.z = be.local_pos.x;
            next.block_entities.push_back(std::move(nbe));
        }

        cur = std::move(next);
    }
    return cur;
}

VoxelClipboard VoxelClipboard::flipped(bool flip_x, bool flip_z) const {
    if ((!flip_x && !flip_z) || !has_valid_storage()) {
        return *this;
    }

    VoxelClipboard out;
    out.width = width;
    out.height = height;
    out.length = length;
    out.name = name;
    out.data_version = data_version;
    out.source_offset = source_offset;

    out.palette.reserve(palette.size());
    for (const auto& st : palette) {
        out.palette.push_back(transform_block_state_flip(st, flip_x, flip_z));
    }

    const std::size_t vol = out.volume();
    out.blocks.resize(vol, 0);
    for (std::int32_t y = 0; y < height; ++y) {
        for (std::int32_t z = 0; z < length; ++z) {
            const std::int32_t nz = flip_z ? ((length - 1) - z) : z;
            for (std::int32_t x = 0; x < width; ++x) {
                const std::int32_t nx = flip_x ? ((width - 1) - x) : x;
                out.blocks[out.index(nx, y, nz)] = blocks[index(x, y, z)];
            }
        }
    }

    if (!biomes.empty() && biomes.size() == vol) {
        out.biome_palette = biome_palette;
        out.biomes.resize(vol, 0);
        for (std::int32_t y = 0; y < height; ++y) {
            for (std::int32_t z = 0; z < length; ++z) {
                const std::int32_t nz = flip_z ? ((length - 1) - z) : z;
                for (std::int32_t x = 0; x < width; ++x) {
                    const std::int32_t nx = flip_x ? ((width - 1) - x) : x;
                    out.biomes[out.index(nx, y, nz)] = biomes[index(x, y, z)];
                }
            }
        }
    }

    out.block_entities.reserve(block_entities.size());
    for (const auto& be : block_entities) {
        ClipboardBlockEntity nbe = be;
        if (flip_x) nbe.local_pos.x = (width - 1) - be.local_pos.x;
        if (flip_z) nbe.local_pos.z = (length - 1) - be.local_pos.z;
        out.block_entities.push_back(std::move(nbe));
    }

    return out;
}

void VoxelClipboard::rotate_y_90(int quarter_turns_cw) {
    *this = rotated_y_90(quarter_turns_cw);
}

void VoxelClipboard::flip(bool flip_x, bool flip_z) {
    *this = flipped(flip_x, flip_z);
}

bool VoxelClipboard::trim_empty_bounds() {
    if (!has_valid_storage() || palette.empty()) {
        return false;
    }
    std::vector<std::uint8_t> is_air_pid(palette.size(), 1);
    for (std::size_t i = 0; i < palette.size(); ++i) {
        is_air_pid[i] = palette[i].is_air() ? 1 : 0;
    }

    std::int32_t min_x = width, min_y = height, min_z = length;
    std::int32_t max_x = -1, max_y = -1, max_z = -1;
    for (std::int32_t y = 0; y < height; ++y) {
        for (std::int32_t z = 0; z < length; ++z) {
            for (std::int32_t x = 0; x < width; ++x) {
                const std::uint32_t pid = blocks[index(x, y, z)];
                if (pid < is_air_pid.size() && !is_air_pid[pid]) {
                    min_x = std::min(min_x, x);
                    min_y = std::min(min_y, y);
                    min_z = std::min(min_z, z);
                    max_x = std::max(max_x, x);
                    max_y = std::max(max_y, y);
                    max_z = std::max(max_z, z);
                }
            }
        }
    }
    if (max_x < min_x) {
        return false; // Completely air — keep as-is
    }
    if (min_x == 0 && min_y == 0 && min_z == 0 &&
        max_x == width - 1 && max_y == height - 1 && max_z == length - 1) {
        return false; // Already tight
    }

    VoxelClipboard trimmed;
    trimmed.width = max_x - min_x + 1;
    trimmed.height = max_y - min_y + 1;
    trimmed.length = max_z - min_z + 1;
    trimmed.name = name;
    trimmed.data_version = data_version;
    trimmed.source_offset = BlockPos{
        source_offset.x + min_x,
        source_offset.y + min_y,
        source_offset.z + min_z
    };
    trimmed.palette = palette;
    trimmed.blocks.resize(trimmed.volume(), 0U);
    const bool has_biomes = (!biomes.empty() && biomes.size() == volume());
    if (has_biomes) {
        trimmed.biome_palette = biome_palette;
        trimmed.biomes.resize(trimmed.volume(), 0U);
    }

    for (std::int32_t y = min_y; y <= max_y; ++y) {
        for (std::int32_t z = min_z; z <= max_z; ++z) {
            for (std::int32_t x = min_x; x <= max_x; ++x) {
                const std::size_t dst_i = trimmed.index(x - min_x, y - min_y, z - min_z);
                const std::size_t src_i = index(x, y, z);
                trimmed.blocks[dst_i] = blocks[src_i];
                if (has_biomes) {
                    trimmed.biomes[dst_i] = biomes[src_i];
                }
            }
        }
    }

    for (const auto& be : block_entities) {
        if (be.local_pos.x < min_x || be.local_pos.x > max_x ||
            be.local_pos.y < min_y || be.local_pos.y > max_y ||
            be.local_pos.z < min_z || be.local_pos.z > max_z) {
            continue;
        }
        ClipboardBlockEntity nbe = be;
        nbe.local_pos.x -= min_x;
        nbe.local_pos.y -= min_y;
        nbe.local_pos.z -= min_z;
        trimmed.block_entities.push_back(std::move(nbe));
    }

    *this = std::move(trimmed);
    return true;
}

io::Result<VoxelClipboard> copy_box_from_session(
    WorldSession& session,
    BlockPos min_pos,
    BlockPos max_pos,
    bool include_biomes,
    bool include_block_entities) {
    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t y0 = std::min(min_pos.y, max_pos.y);
    const std::int32_t y1 = std::max(min_pos.y, max_pos.y);
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);

    const std::int64_t w = static_cast<std::int64_t>(x1) - static_cast<std::int64_t>(x0) + 1;
    const std::int64_t h = static_cast<std::int64_t>(y1) - static_cast<std::int64_t>(y0) + 1;
    const std::int64_t l = static_cast<std::int64_t>(z1) - static_cast<std::int64_t>(z0) + 1;

    if (w <= 0 || h <= 0 || l <= 0) {
        return io::make_error("Empty copy selection");
    }
    if (w > 32767 || h > 32767 || l > 32767 || (w * h * l) > kMaxClipboardVolume) {
        return io::make_error("Selection exceeds clipboard volume safety limit (256M blocks)");
    }

    VoxelClipboard clip;
    clip.width = static_cast<std::int32_t>(w);
    clip.height = static_cast<std::int32_t>(h);
    clip.length = static_cast<std::int32_t>(l);
    clip.source_offset = BlockPos{x0, y0, z0};
    clip.data_version = session.world_data_version() > 0 ? session.world_data_version() : 3465;
    clip.name = "Clipboard " + std::to_string(clip.width) + "x" +
                std::to_string(clip.height) + "x" + std::to_string(clip.length);

    clip.palette.push_back(BlockState{"minecraft:air", {}, std::nullopt, false});
    std::unordered_map<RuntimeStateId, std::uint32_t> state_to_pid;
    state_to_pid.emplace(kAirStateId, 0U);

    const std::size_t vol = clip.volume();
    clip.blocks.assign(vol, 0U);

    std::unordered_map<BiomeId, std::uint32_t> biome_to_pid;
    if (include_biomes) {
        clip.biome_palette.push_back("minecraft:plains");
        biome_to_pid.emplace(kDefaultBiomeId, 0U);
        clip.biomes.assign(vol, 0U);
    }

    // Load chunks once in chunk-by-chunk order for cache friendliness
    const std::int32_t cx0 = block_to_chunk(x0);
    const std::int32_t cx1 = block_to_chunk(x1);
    const std::int32_t cz0 = block_to_chunk(z0);
    const std::int32_t cz1 = block_to_chunk(z1);

    for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
        for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
            auto c_res = session.get_chunk(ChunkPos{cx, cz});
            if (!c_res) {
                continue; // Skip corrupt chunks gracefully during copy
            }
            const ChunkData* chunk = c_res.value();
            if (chunk == nullptr) {
                continue;
            }
            if (clip.data_version == 3465 && chunk->data_version > 0) {
                clip.data_version = chunk->data_version;
            }

            const std::int32_t wx_lo = std::max(x0, cx * 16);
            const std::int32_t wx_hi = std::min(x1, cx * 16 + 15);
            const std::int32_t wz_lo = std::max(z0, cz * 16);
            const std::int32_t wz_hi = std::min(z1, cz * 16 + 15);

            for (std::int32_t wy = y0; wy <= y1; ++wy) {
                const std::int32_t ly = wy - y0;
                for (std::int32_t wz = wz_lo; wz <= wz_hi; ++wz) {
                    const std::int32_t lz = wz - z0;
                    const int clz = block_local_in_section(wz);
                    for (std::int32_t wx = wx_lo; wx <= wx_hi; ++wx) {
                        const std::int32_t lx = wx - x0;
                        const int clx = block_local_in_section(wx);
                        const RuntimeStateId sid = chunk->get_block(clx, wy, clz);
                        if (sid != kAirStateId) {
                            auto it = state_to_pid.find(sid);
                            std::uint32_t pid = 0;
                            if (it != state_to_pid.end()) {
                                pid = it->second;
                            } else {
                                const auto& st = session.block_interner().get(sid);
                                if (st.is_air()) {
                                    pid = 0;
                                    state_to_pid.emplace(sid, 0U);
                                } else {
                                    pid = static_cast<std::uint32_t>(clip.palette.size());
                                    BlockState copy_st = st;
                                    copy_st.raw_palette_nbt.reset();
                                    clip.palette.push_back(std::move(copy_st));
                                    state_to_pid.emplace(sid, pid);
                                }
                            }
                            clip.blocks[clip.index(lx, ly, lz)] = pid;
                        }

                        if (include_biomes) {
                            const BiomeId bid = chunk->get_biome(clx, wy, clz);
                            auto bit = biome_to_pid.find(bid);
                            std::uint32_t bpid = 0;
                            if (bit != biome_to_pid.end()) {
                                bpid = bit->second;
                            } else {
                                bpid = static_cast<std::uint32_t>(clip.biome_palette.size());
                                clip.biome_palette.push_back(session.biome_interner().get(bid));
                                biome_to_pid.emplace(bid, bpid);
                            }
                            clip.biomes[clip.index(lx, ly, lz)] = bpid;
                        }
                    }
                }
            }

            if (include_block_entities) {
                for (const auto& raw_be : chunk->block_entities) {
                    if (raw_be.pos.x < x0 || raw_be.pos.x > x1 ||
                        raw_be.pos.y < y0 || raw_be.pos.y > y1 ||
                        raw_be.pos.z < z0 || raw_be.pos.z > z1) {
                        continue;
                    }
                    auto parsed = nbt::parse_nbt_raw(raw_be.raw_nbt);
                    if (!parsed) {
                        continue;
                    }
                    const auto* src_comp = parsed.value().tag.as_compound();
                    if (src_comp == nullptr) {
                        continue;
                    }

                    ClipboardBlockEntity cbe;
                    cbe.local_pos = BlockPos{
                        raw_be.pos.x - x0,
                        raw_be.pos.y - y0,
                        raw_be.pos.z - z0
                    };
                    cbe.id = raw_be.id;
                    for (const auto& [k, v] : src_comp->entries) {
                        if (k == "x" || k == "y" || k == "z" || k == "id" || k == "Id" || k == "Pos") {
                            continue;
                        }
                        cbe.data.set(k, v);
                    }
                    clip.block_entities.push_back(std::move(cbe));
                }
            }
        }
    }

    return clip;
}

io::Result<VoxelClipboard> cut_box_from_session(
    WorldSession& session,
    BlockPos min_pos,
    BlockPos max_pos,
    bool include_biomes,
    bool include_block_entities) {
    if (session.is_read_only()) {
        return io::make_error("Cannot cut from world opened in read-only mode");
    }

    auto clip_res = copy_box_from_session(session, min_pos, max_pos, include_biomes, include_block_entities);
    if (!clip_res) {
        return clip_res.error();
    }

    BulkEditOptions opts{};
    opts.record_undo = true;
    opts.skip_corrupt_chunks = true;
    auto clear_res = session.fill_box_parallel(min_pos, max_pos, kAirStateId, opts);
    if (!clear_res) {
        return clear_res.error();
    }

    return clip_res;
}

io::Result<PasteStats> paste_clipboard_into_session(
    WorldSession& session,
    const VoxelClipboard& clip,
    BlockPos anchor,
    const PasteOptions& opts) {
    if (session.is_read_only()) {
        return io::make_error("Cannot paste into world opened in read-only mode");
    }
    if (!clip.has_valid_storage()) {
        return io::make_error("Clipboard is empty or has truncated block storage");
    }
    const std::int64_t x1_64 = static_cast<std::int64_t>(anchor.x) + static_cast<std::int64_t>(clip.width) - 1;
    const std::int64_t y1_64 = static_cast<std::int64_t>(anchor.y) + static_cast<std::int64_t>(clip.height) - 1;
    const std::int64_t z1_64 = static_cast<std::int64_t>(anchor.z) + static_cast<std::int64_t>(clip.length) - 1;
    if (x1_64 > std::numeric_limits<std::int32_t>::max() ||
        y1_64 > std::numeric_limits<std::int32_t>::max() ||
        z1_64 > std::numeric_limits<std::int32_t>::max()) {
        return io::make_error("Clipboard paste coordinates exceed 32-bit world bounds");
    }

    // Pre-intern clipboard palette into the destination session's BlockStateInterner
    std::vector<RuntimeStateId> resolved_states(clip.palette.size(), kAirStateId);
    std::vector<std::uint8_t> is_air_state(clip.palette.size(), 1);
    for (std::size_t i = 0; i < clip.palette.size(); ++i) {
        if (clip.palette[i].is_air()) {
            resolved_states[i] = kAirStateId;
            is_air_state[i] = 1;
        } else {
            resolved_states[i] = session.block_interner().intern(clip.palette[i]);
            is_air_state[i] = 0;
        }
    }

    std::vector<BiomeId> resolved_biomes;
    const bool do_biomes =
        opts.paste_biomes && !clip.biomes.empty() && clip.biomes.size() == clip.volume();
    if (do_biomes) {
        resolved_biomes.reserve(clip.biome_palette.size());
        for (const auto& bid : clip.biome_palette) {
            resolved_biomes.push_back(session.biome_interner().intern(bid));
        }
    }

    const bool managed_tx = opts.record_undo && !session.has_active_transaction();
    if (managed_tx) {
        session.begin_transaction("Paste Clipboard");
    }

    const std::int32_t x0 = anchor.x;
    const std::int32_t y0 = anchor.y;
    const std::int32_t z0 = anchor.z;
    const std::int32_t x1 = anchor.x + clip.width - 1;
    const std::int32_t y1 = anchor.y + clip.height - 1;
    const std::int32_t z1 = anchor.z + clip.length - 1;

    PasteStats stats;
    std::set<ChunkPos> touched_chunks;
    std::set<ChunkPos> skipped_chunks;

    auto expand_dirty = [&](BlockPos p) {
        if (!stats.has_dirty_bounds) {
            stats.dirty_min = p;
            stats.dirty_max = p;
            stats.has_dirty_bounds = true;
        } else {
            stats.dirty_min.x = std::min(stats.dirty_min.x, p.x);
            stats.dirty_min.y = std::min(stats.dirty_min.y, p.y);
            stats.dirty_min.z = std::min(stats.dirty_min.z, p.z);
            stats.dirty_max.x = std::max(stats.dirty_max.x, p.x);
            stats.dirty_max.y = std::max(stats.dirty_max.y, p.y);
            stats.dirty_max.z = std::max(stats.dirty_max.z, p.z);
        }
    };

    const std::int32_t cx0 = block_to_chunk(x0);
    const std::int32_t cx1 = block_to_chunk(x1);
    const std::int32_t cz0 = block_to_chunk(z0);
    const std::int32_t cz1 = block_to_chunk(z1);

    for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
        for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
            const ChunkPos cpos{cx, cz};
            auto c_res = session.get_chunk_shared(cpos);
            if (!c_res || !c_res.value() || !session.is_chunk_editable(*c_res.value())) {
                if (!opts.skip_missing_chunks) {
                    if (managed_tx) session.rollback_transaction();
                    if (!c_res) return c_res.error();
                    if (c_res.value() && c_res.value()->is_proto_chunk() &&
                        !session.allow_proto_chunk_edits()) {
                        return io::make_error(
                            "Refusing to paste into ungenerated proto-chunk (Status='" +
                            c_res.value()->status + "')");
                    }
                    return io::make_error("Target chunk missing or read-only at (" +
                                          std::to_string(cx) + ", " + std::to_string(cz) + ")");
                }
                skipped_chunks.insert(cpos);
                continue;
            }

            std::shared_ptr<ChunkData> orig_chunk = std::move(c_res.value());
            std::shared_ptr<ChunkData> writable_chunk;
            const std::int32_t wx_lo = std::max(x0, cx * 16);
            const std::int32_t wx_hi = std::min(x1, cx * 16 + 15);
            const std::int32_t wz_lo = std::max(z0, cz * 16);
            const std::int32_t wz_hi = std::min(z1, cz * 16 + 15);
            const std::int32_t valid_y_min = session.min_valid_y();
            const std::int32_t valid_y_max = session.max_valid_y();

            for (std::int32_t wy = y0; wy <= y1; ++wy) {
                const std::int32_t ly = wy - y0;
                const bool y_in_bounds = (wy >= valid_y_min && wy <= valid_y_max);
                for (std::int32_t wz = wz_lo; wz <= wz_hi; ++wz) {
                    const std::int32_t lz = wz - z0;
                    const int clz = block_local_in_section(wz);
                    for (std::int32_t wx = wx_lo; wx <= wx_hi; ++wx) {
                        const std::int32_t lx = wx - x0;
                        const std::size_t idx = clip.index(lx, ly, lz);
                        const std::uint32_t pid = clip.blocks[idx];
                        if (pid >= resolved_states.size()) {
                            continue;
                        }
                        if (opts.skip_air && is_air_state[pid]) {
                            continue;
                        }
                        if (!y_in_bounds) {
                            ++stats.blocks_clipped_y;
                            continue;
                        }

                        const int clx = block_local_in_section(wx);
                        const RuntimeStateId target_sid = resolved_states[pid];
                        const ChunkData& cur_view = writable_chunk ? *writable_chunk : *orig_chunk;
                        if (cur_view.get_block(clx, wy, clz) != target_sid) {
                            if (!writable_chunk) {
                                session.record_chunk_for_transaction(cpos, *orig_chunk);
                                writable_chunk = std::make_shared<ChunkData>(*orig_chunk);
                            }
                            const BlockPos wp{wx, wy, wz};
                            writable_chunk->set_block(clx, wy, clz, target_sid);
                            writable_chunk->remove_block_entity_at(wp);
                            ++stats.blocks_pasted;
                            expand_dirty(wp);
                        }

                        if (do_biomes) {
                            const std::uint32_t bpid = clip.biomes[idx];
                            const ChunkData& biome_view = writable_chunk ? *writable_chunk : *orig_chunk;
                            if (bpid < resolved_biomes.size() &&
                                biome_view.get_biome(clx, wy, clz) != resolved_biomes[bpid]) {
                                if (!writable_chunk) {
                                    session.record_chunk_for_transaction(cpos, *orig_chunk);
                                    writable_chunk = std::make_shared<ChunkData>(*orig_chunk);
                                }
                                writable_chunk->set_biome(clx, wy, clz, resolved_biomes[bpid]);
                            }
                        }
                    }
                }
            }

            if (writable_chunk) {
                writable_chunk->compact_palettes();
                session.publish_mutated_chunk(cpos, std::move(writable_chunk));
                touched_chunks.insert(cpos);
            }
        }
    }

    if (opts.include_block_entities) {
        for (const auto& cbe : clip.block_entities) {
            if (cbe.local_pos.x < 0 || cbe.local_pos.x >= clip.width ||
                cbe.local_pos.y < 0 || cbe.local_pos.y >= clip.height ||
                cbe.local_pos.z < 0 || cbe.local_pos.z >= clip.length) {
                continue;
            }
            const BlockPos wp{
                anchor.x + cbe.local_pos.x,
                anchor.y + cbe.local_pos.y,
                anchor.z + cbe.local_pos.z
            };
            if (wp.y < session.min_valid_y() || wp.y > session.max_valid_y()) {
                continue;
            }
            const ChunkPos cpos{block_to_chunk(wp.x), block_to_chunk(wp.z)};
            if (skipped_chunks.contains(cpos)) {
                continue;
            }

            nbt::NbtCompound be_nbt = cbe.data;
            be_nbt.set("id", nbt::NbtTag(cbe.id));
            be_nbt.set("x", nbt::NbtTag(wp.x));
            be_nbt.set("y", nbt::NbtTag(wp.y));
            be_nbt.set("z", nbt::NbtTag(wp.z));

            auto wire = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(be_nbt))});
            if (!wire) {
                continue;
            }
            RawBlockEntity raw{wp, cbe.id, std::move(wire.value())};
            auto be_res = session.set_block_entity(raw, opts.record_undo);
            if (be_res && be_res.value()) {
                ++stats.block_entities_pasted;
                touched_chunks.insert(cpos);
                expand_dirty(wp);
            }
        }
    }

    if (managed_tx) {
        session.commit_transaction();
    }

    stats.chunks_touched = touched_chunks.size();
    stats.chunks_skipped = skipped_chunks.size();
    return stats;
}

io::Result<std::size_t> write_clipboard_as_temp_world(
    const VoxelClipboard& clip,
    const std::filesystem::path& world_dir,
    BlockPos anchor) {
    if (!clip.has_valid_storage()) {
        return io::make_error("Structure clipboard is empty or has truncated block storage");
    }
    const std::size_t vol = clip.volume();
    if (vol == 0 || vol > static_cast<std::size_t>(kMaxClipboardVolume) || clip.blocks.size() < vol) {
        return io::make_error("Structure clipboard dimensions exceed safety limit");
    }

    std::error_code ec;
    std::filesystem::create_directories(world_dir / "region", ec);
    if (ec) {
        return io::make_error("Failed to create temp structure world dir: " + ec.message());
    }

    // Guard 64-bit bounds against int32_t overflow for extreme anchors
    const std::int64_t x0_64 = static_cast<std::int64_t>(anchor.x);
    const std::int64_t y0_64 = static_cast<std::int64_t>(anchor.y);
    const std::int64_t z0_64 = static_cast<std::int64_t>(anchor.z);
    const std::int64_t x1_64 = x0_64 + static_cast<std::int64_t>(clip.width) - 1;
    const std::int64_t y1_64 = y0_64 + static_cast<std::int64_t>(clip.height) - 1;
    const std::int64_t z1_64 = z0_64 + static_cast<std::int64_t>(clip.length) - 1;
    constexpr std::int64_t kI32Min = std::numeric_limits<std::int32_t>::min();
    constexpr std::int64_t kI32Max = std::numeric_limits<std::int32_t>::max();
    if (x0_64 < kI32Min || x1_64 > kI32Max ||
        y0_64 < -2032 || y1_64 > 2031 ||
        z0_64 < kI32Min || z1_64 > kI32Max) {
        return io::make_error("Structure temp world placement coordinates exceed valid world bounds");
    }

    // Allow structures taller than 384 blocks or with negative anchors without silent Y-truncation
    const std::int32_t eff_y0 = (clip.height <= 384 && anchor.y >= -64 && y1_64 <= 319)
        ? anchor.y
        : ((clip.height <= 384 && anchor.y >= -64) ? std::max<std::int32_t>(-64, 319 - clip.height + 1) : anchor.y);
    const std::int32_t min_y = std::min<std::int32_t>(-64, (eff_y0 & ~15));
    const std::int32_t max_y = std::max<std::int32_t>(319, static_cast<std::int32_t>(static_cast<std::int64_t>(eff_y0) + clip.height - 1));
    const std::int32_t chunk_y_pos = block_to_section_y(min_y);
    const std::int32_t x0 = anchor.x;
    const std::int32_t y0 = eff_y0;
    const std::int32_t z0 = anchor.z;
    const std::int32_t x1 = static_cast<std::int32_t>(x1_64);
    const std::int32_t z1 = static_cast<std::int32_t>(z1_64);

    BlockStateInterner b_int;
    BiomeInterner bm_int;
    const BiomeId default_biome = bm_int.intern("minecraft:plains");

    std::vector<RuntimeStateId> resolved_states(clip.palette.size(), kAirStateId);
    std::vector<bool> is_air(clip.palette.size(), true);
    for (std::size_t i = 0; i < clip.palette.size(); ++i) {
        if (!clip.palette[i].is_air() && clip.palette[i].id != "minecraft:structure_void") {
            resolved_states[i] = b_int.intern(clip.palette[i]);
            is_air[i] = false;
        }
    }

    std::vector<BiomeId> resolved_biomes(clip.biome_palette.size(), default_biome);
    const bool has_biomes = (!clip.biomes.empty() && clip.biomes.size() >= static_cast<std::size_t>(vol));
    if (has_biomes) {
        for (std::size_t i = 0; i < clip.biome_palette.size(); ++i) {
            if (!clip.biome_palette[i].empty()) {
                resolved_biomes[i] = bm_int.intern(clip.biome_palette[i]);
            }
        }
    }

    // Index block entities by ChunkPos for O(1) attachment per chunk
    std::map<ChunkPos, std::vector<const ClipboardBlockEntity*>> be_by_chunk;
    for (const auto& cbe : clip.block_entities) {
        if (cbe.local_pos.x < 0 || cbe.local_pos.x >= clip.width ||
            cbe.local_pos.y < 0 || cbe.local_pos.y >= clip.height ||
            cbe.local_pos.z < 0 || cbe.local_pos.z >= clip.length) {
            continue;
        }
        const std::int32_t wy = y0 + cbe.local_pos.y;
        if (wy < min_y || wy > max_y) continue;
        const ChunkPos cp{block_to_chunk(x0 + cbe.local_pos.x), block_to_chunk(z0 + cbe.local_pos.z)};
        be_by_chunk[cp].push_back(&cbe);
    }

    const std::int32_t data_ver = std::max<std::int32_t>(3465, clip.data_version);
    const std::int32_t cx0 = block_to_chunk(x0);
    const std::int32_t cx1 = block_to_chunk(x1);
    const std::int32_t cz0 = block_to_chunk(z0);
    const std::int32_t cz1 = block_to_chunk(z1);

    std::map<RegionPos, std::map<RegionChunkKey, std::optional<RawChunkPayload>>> region_batches;
    std::size_t total_chunks = 0;

    for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
        const std::int32_t wz_lo = std::max(z0, cz * 16);
        const std::int32_t wz_hi = std::min(z1, cz * 16 + 15);
        for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
            const std::int32_t wx_lo = std::max(x0, cx * 16);
            const std::int32_t wx_hi = std::min(x1, cx * 16 + 15);

            ChunkData c;
            c.pos = {cx, cz};
            c.data_version = data_ver;
            c.y_pos = chunk_y_pos;
            c.storage_format = ChunkStorageFormat::Modern118Plus;
            c.status = "minecraft:full";

            bool any_block = false;
            for (std::int32_t ly = 0; ly < clip.height; ++ly) {
                const std::int32_t wy = y0 + ly;
                if (wy < min_y || wy > max_y) continue;
                for (std::int32_t wz = wz_lo; wz <= wz_hi; ++wz) {
                    const std::int32_t lz = wz - z0;
                    const int clz = block_local_in_section(wz);
                    for (std::int32_t wx = wx_lo; wx <= wx_hi; ++wx) {
                        const std::int32_t lx = wx - x0;
                        const std::size_t idx = clip.index(lx, ly, lz);
                        const std::uint32_t pid = clip.blocks[idx];
                        if (pid < resolved_states.size() && !is_air[pid]) {
                            const int clx = block_local_in_section(wx);
                            c.set_block(clx, wy, clz, resolved_states[pid]);
                            if (has_biomes) {
                                const std::uint32_t bpid = clip.biomes[idx];
                                if (bpid < resolved_biomes.size()) {
                                    c.set_biome(clx, wy, clz, resolved_biomes[bpid]);
                                }
                            }
                            any_block = true;
                        }
                    }
                }
            }

            if (!any_block) {
                continue;
            }

            if (auto bit = be_by_chunk.find(ChunkPos{cx, cz}); bit != be_by_chunk.end()) {
                for (const auto* cbe : bit->second) {
                    const BlockPos wp{
                        x0 + cbe->local_pos.x,
                        y0 + cbe->local_pos.y,
                        z0 + cbe->local_pos.z
                    };
                    nbt::NbtCompound be_nbt = cbe->data;
                    be_nbt.set("id", nbt::NbtTag(cbe->id));
                    be_nbt.set("x", nbt::NbtTag(wp.x));
                    be_nbt.set("y", nbt::NbtTag(wp.y));
                    be_nbt.set("z", nbt::NbtTag(wp.z));
                    if (auto wire = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(be_nbt))})) {
                        c.block_entities.push_back(RawBlockEntity{wp, cbe->id, std::move(wire.value())});
                    }
                }
            }

            auto encoded = encode_chunk_nbt(c, b_int, bm_int);
            if (!encoded) return encoded.error();
            auto wire = nbt::serialize_nbt(encoded.value());
            if (!wire) return wire.error();
            const RegionPos rpos{chunk_to_region(cx), chunk_to_region(cz)};
            region_batches[rpos][RegionChunkKey{chunk_local_in_region(cx), chunk_local_in_region(cz)}] =
                RawChunkPayload{kChunkCompZlib, 1700000000U, std::move(wire.value())};
            ++total_chunks;
        }
    }

    if (total_chunks == 0) {
        return io::make_error("Structure contains no non-air blocks within valid Y range [-64..319]");
    }

    for (auto& [rpos, chunk_map] : region_batches) {
        const auto mca_path = world_dir / "region" /
            ("r." + std::to_string(rpos.x) + "." + std::to_string(rpos.z) + ".mca");
        auto wr = write_region_chunks_atomic(mca_path, rpos, chunk_map);
        if (!wr) return wr.error();
    }

    // Minimal valid level.dat
    nbt::NbtCompound data;
    data.set("version", nbt::NbtTag(std::int32_t{19133}));
    data.set("DataVersion", nbt::NbtTag(data_ver));
    data.set("LevelName", nbt::NbtTag(clip.name.empty() ? std::string("Structure") : clip.name));
    data.set("SpawnX", nbt::NbtTag(x0 + clip.width / 2));
    data.set("SpawnY", nbt::NbtTag(y0 + clip.height / 2));
    data.set("SpawnZ", nbt::NbtTag(z0 + clip.length / 2));
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    data.set("LastPlayed", nbt::NbtTag(static_cast<std::int64_t>(now_ms)));

    nbt::NbtCompound root;
    root.set("Data", nbt::NbtTag(std::move(data)));
    auto raw = nbt::serialize_nbt(nbt::NamedTag{"", nbt::NbtTag(std::move(root))});
    if (!raw) return raw.error();
    auto gz = io::gzip_compress(raw.value());
    if (!gz) return gz.error();
    if (auto lr = io::write_file_atomic_durable(world_dir / "level.dat", gz.value()); !lr) {
        return lr.error();
    }

    return total_chunks;
}

} // namespace mmep::world
