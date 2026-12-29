// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/world_session.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <fstream>
#include <random>
#include <set>
#include <thread>
#include <mutex>
#include <unordered_set>
#include <utility>

namespace mmep::world {
namespace {

// Acquire-fence COW helper for weak memory models (ARM64 / Apple Silicon):
// use_count() uses memory_order_relaxed, so synchronize with releasing readers before mutating in place.
template <typename T>
inline void cow_ensure_unique(std::shared_ptr<T>& ptr) {
    if (ptr.use_count() > 1) {
        ptr = std::make_shared<T>(*ptr);
    } else {
        std::atomic_thread_fence(std::memory_order_acquire);
    }
}

std::int64_t generate_autosave_session_token() {
    std::uint64_t v = 0;
    try {
        std::random_device rd;
        v = (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd());
    } catch (...) {
        v = 0;
    }
    const auto now_ns = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    v ^= (now_ns * 0x9E3779B97F4A7C15ULL);
    if (v == 0) {
        v = 1;
    }
    return static_cast<std::int64_t>(v);
}

std::filesystem::path region_file_path(const std::filesystem::path& region_dir, RegionPos rpos) {
    return region_dir / ("r." + std::to_string(rpos.x) + "." + std::to_string(rpos.z) + ".mca");
}

DimensionInfo make_dim_info(std::string id, const std::filesystem::path& root_dir) {
    DimensionInfo info;
    info.id = std::move(id);
    info.root_dir = root_dir;
    info.region_dir = root_dir / "region";
    info.poi_dir = root_dir / "poi";
    info.entities_dir = root_dir / "entities";
    return info;
}

// Marks POI sections as Valid: 0 for dirty chunks so Minecraft rescans beds/portals/workstations.
io::Result<bool> invalidate_poi_region(
    const std::filesystem::path& poi_region_path,
    RegionPos rpos,
    const std::vector<ChunkPos>& dirty_chunks) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(poi_region_path, ec) || ec) {
        return false;
    }

    std::map<RegionChunkKey, std::optional<RawChunkPayload>> poi_updates;
    for (ChunkPos cpos : dirty_chunks) {
        const int lcx = chunk_local_in_region(cpos.x);
        const int lcz = chunk_local_in_region(cpos.z);

        auto raw = read_region_chunk(poi_region_path, rpos, lcx, lcz);
        if (!raw || !raw.value().has_value()) {
            continue;
        }

        auto parsed = nbt::parse_nbt_raw(raw.value()->uncompressed_nbt);
        if (!parsed) {
            continue;
        }

        auto* root = parsed.value().tag.as_compound();
        if (root == nullptr) {
            continue;
        }

        bool modified = false;
        if (auto* sections_tag = root->get("Sections")) {
            if (auto* sections = sections_tag->as_compound()) {
                for (auto& [sec_key, sec_val] : sections->entries) {
                    (void)sec_key;
                    if (auto* sec_comp = sec_val.as_compound()) {
                        sec_comp->set("Valid", nbt::NbtTag(static_cast<std::int8_t>(0)));
                        modified = true;
                    }
                }
            }
        }

        if (modified) {
            auto wire = nbt::serialize_nbt(parsed.value());
            if (!wire) {
                return wire.error();
            }
            RawChunkPayload updated;
            updated.compression_id = raw.value()->compression_id;
            updated.timestamp = 0; // refreshed by write_region_chunks_atomic
            updated.uncompressed_nbt = std::move(wire.value());
            poi_updates[{lcx, lcz}] = std::move(updated);
        }
    }

    if (poi_updates.empty()) {
        return false;
    }

    auto wr = write_region_chunks_atomic(poi_region_path, rpos, poi_updates);
    if (!wr) {
        return wr.error();
    }
    return true;
}

} // namespace

std::filesystem::path normalize_world_dir_path(std::filesystem::path p) {
    if (!p.empty() && p.is_relative()) {
        std::error_code ec;
        auto abs = std::filesystem::absolute(p, ec);
        if (!ec && !abs.empty()) {
            p = std::move(abs);
        }
    }
    p = p.lexically_normal();
    while (!p.empty() && !p.has_filename() && p.has_parent_path() && p.parent_path() != p) {
        p = p.parent_path();
    }
    return p;
}

std::optional<std::filesystem::path> detect_sibling_lock_root(
    const std::filesystem::path& world_dir,
    const std::filesystem::path& dim_root_dir) {
    const std::string leaf = io::path_to_utf8(dim_root_dir.filename());
    if (leaf != "DIM-1" && leaf != "DIM1") {
        return std::nullopt;
    }
    if (!dim_root_dir.has_parent_path()) {
        return std::nullopt;
    }
    const auto parent = normalize_world_dir_path(dim_root_dir.parent_path());
    std::error_code ec;
    const auto w_can = std::filesystem::weakly_canonical(world_dir, ec);
    const auto p_can = std::filesystem::weakly_canonical(parent, ec);
    if (ec || w_can.empty() || p_can.empty() || w_can == p_can) {
        return std::nullopt;
    }
    if (!std::filesystem::is_directory(parent, ec) || ec) {
        return std::nullopt;
    }
    return parent;
}

std::vector<DimensionInfo> discover_dimensions(const std::filesystem::path& raw_world_dir) {
    const std::filesystem::path world_dir = normalize_world_dir_path(raw_world_dir);
    std::vector<DimensionInfo> result;
    std::set<std::string> seen;
    std::error_code ec;

    auto add_if_valid = [&](std::string id, const std::filesystem::path& root) {
        if (seen.contains(id)) {
            return;
        }
        if (std::filesystem::is_directory(root / "region", ec) && !ec) {
            seen.insert(id);
            result.push_back(make_dim_info(std::move(id), root));
        }
    };

    // 1. Modern 26.1+ & modded/datapack dimensions: dimensions/<namespace>/<path...>/region (nested depth <= 6)
    const auto dims_root = world_dir / "dimensions";
    if (std::filesystem::is_directory(dims_root, ec) && !ec) {
        std::error_code nsec;
        auto scan_dim_subtree = [&](auto&& self,
                                    const std::string& ns,
                                    const std::filesystem::path& cur_dir,
                                    const std::string& rel_prefix,
                                    int depth) -> void {
            if (depth > 6) return;
            std::error_code dec;
            for (auto it = std::filesystem::directory_iterator(
                     cur_dir, std::filesystem::directory_options::skip_permission_denied, dec);
                 !dec && it != std::filesystem::directory_iterator();
                 it.increment(dec)) {
                std::error_code fec;
                if (it->is_symlink(fec) || fec || !it->is_directory(fec) || fec) {
                    continue;
                }
                const std::string seg = io::path_to_utf8(it->path().filename());
                if (seg.empty() || seg == "region" || seg == "entities" || seg == "poi" || seg == "data") {
                    continue;
                }
                const std::string rel = rel_prefix.empty() ? seg : (rel_prefix + "/" + seg);
                std::error_code rec;
                if (std::filesystem::is_directory(it->path() / "region", rec) && !rec) {
                    add_if_valid(ns + ":" + rel, it->path());
                } else {
                    self(self, ns, it->path(), rel, depth + 1);
                }
            }
        };
        for (auto ns_it = std::filesystem::directory_iterator(
                 dims_root, std::filesystem::directory_options::skip_permission_denied, nsec);
             !nsec && ns_it != std::filesystem::directory_iterator();
             ns_it.increment(nsec)) {
            std::error_code fec;
            if (ns_it->is_symlink(fec) || fec || !ns_it->is_directory(fec) || fec) {
                continue;
            }
            const std::string ns = io::path_to_utf8(ns_it->path().filename());
            if (!ns.empty()) {
                scan_dim_subtree(scan_dim_subtree, ns, ns_it->path(), {}, 1);
            }
        }
    }

    // 2. Classic 1.2 - 1.21.11 layout + pre-1.13 Forge/Bukkit modded DIM<N> directories
    add_if_valid("minecraft:overworld", world_dir);
    add_if_valid("minecraft:the_nether", world_dir / "DIM-1");
    add_if_valid("minecraft:the_end", world_dir / "DIM1");
    {
        std::error_code dec;
        for (auto it = std::filesystem::directory_iterator(
                 world_dir, std::filesystem::directory_options::skip_permission_denied, dec);
             !dec && it != std::filesystem::directory_iterator();
             it.increment(dec)) {
            std::error_code fec;
            if (it->is_symlink(fec) || fec || !it->is_directory(fec) || fec) {
                continue;
            }
            const std::string fname = io::path_to_utf8(it->path().filename());
            if (fname.size() > 3 && fname.starts_with("DIM")) {
                std::int32_t dim_num = 0;
                const char* p0 = fname.data() + 3;
                const char* p1 = fname.data() + fname.size();
                const auto fc = std::from_chars(p0, p1, dim_num);
                if (fc.ec == std::errc{} && fc.ptr == p1 && dim_num != -1 && dim_num != 0 && dim_num != 1) {
                    add_if_valid("legacy:dim_" + std::to_string(dim_num), it->path());
                }
            }
        }
    }

    // 3. Paper / Spigot / Bukkit server sibling folders (<world>_nether/DIM-1, <world>_the_end/DIM1)
    if (world_dir.has_parent_path()) {
        const std::string base_name = io::path_to_utf8(world_dir.filename());
        if (!base_name.empty()) {
            const auto parent = world_dir.parent_path();
            add_if_valid("minecraft:the_nether", parent / io::path_from_utf8(base_name + "_nether") / "DIM-1");
            add_if_valid("minecraft:the_end", parent / io::path_from_utf8(base_name + "_the_end") / "DIM1");
        }
    }

    std::sort(result.begin(), result.end(), [](const DimensionInfo& a, const DimensionInfo& b) {
        if (a.id == "minecraft:overworld") return true;
        if (b.id == "minecraft:overworld") return false;
        return a.id < b.id;
    });
    return result;
}

WorldSession::~WorldSession() = default;

io::Result<std::unique_ptr<WorldSession>> WorldSession::open(
    const std::filesystem::path& raw_world_dir,
    std::string_view dimension_id,
    const WorldSessionOptions& options) {
    const std::filesystem::path world_dir = normalize_world_dir_path(raw_world_dir);
    std::error_code ec;
    if (!std::filesystem::is_directory(world_dir, ec) || ec) {
        return io::make_error("World directory does not exist: " + io::path_to_utf8(world_dir));
    }

    const auto dims = discover_dimensions(world_dir);
    std::optional<DimensionInfo> chosen;
    for (const auto& d : dims) {
        if (d.id == dimension_id) {
            chosen = d;
            break;
        }
    }
    auto has_files_with_ext = [](const std::filesystem::path& rdir, std::string_view ext) -> bool {
        std::error_code lec;
        if (!std::filesystem::is_directory(rdir, lec) || lec) return false;
        for (auto it = std::filesystem::directory_iterator(
                 rdir, std::filesystem::directory_options::skip_permission_denied, lec);
             !lec && it != std::filesystem::directory_iterator();
             it.increment(lec)) {
            std::error_code fec;
            if (it->is_regular_file(fec) && !fec &&
                io::path_to_utf8(it->path().extension()) == ext) {
                return true;
            }
        }
        return false;
    };

    if (chosen.has_value() && list_region_files(chosen->region_dir).empty()) {
        if (has_files_with_ext(chosen->region_dir, ".linear")) {
            return io::make_error(
                "Обнаружен серверный формат регионов .linear (Purpur/LeavesMC zstd). "
                "MMEP поддерживает стандартный формат Anvil (.mca); сконвертируйте мир обратно в Anvil утилитой LinearRegionFileFormat.");
        }
        if (has_files_with_ext(chosen->region_dir, ".mcr")) {
            return io::make_error(
                "Обнаружен устаревший формат регионов McRegion (.mcr, Minecraft Beta 1.3 – 1.1). "
                "MMEP поддерживает формат Anvil (.mca, Minecraft 1.2+); откройте мир в Minecraft 1.2–1.12 для конвертации в Anvil.");
        }
    }
    if (!chosen.has_value()) {
        // Detect Purpur / LeavesMC .linear zstd region format or legacy .mcr and provide clear guidance
        if (has_files_with_ext(world_dir / "region", ".linear") ||
            has_files_with_ext(world_dir / "dimensions" / "minecraft" / "overworld" / "region", ".linear")) {
            return io::make_error(
                "Обнаружен серверный формат регионов .linear (Purpur/LeavesMC zstd). "
                "Конвертируйте мир в стандартный Anvil (.mca) перед открытием в MMEP.");
        }
        return io::make_error(
            "Dimension '" + std::string(dimension_id) + "' not found in " + io::path_to_utf8(world_dir));
    }

    std::unique_ptr<WorldSession> session(new WorldSession());
    session->world_dir_ = world_dir;
    session->dimension_ = std::move(*chosen);
    session->options_ = options;

    // Acquire session.lock before allowing direct in-place writes (skipped in read_only and safe_copy_mode)
    if (!options.read_only && !options.safe_copy_mode) {
        auto lock = SessionLock::acquire(world_dir);
        if (!lock) {
            return lock.error();
        }
        session->session_lock_ = std::move(lock.value());
        if (auto sib = detect_sibling_lock_root(world_dir, session->dimension_.root_dir)) {
            auto slock = SessionLock::acquire(*sib);
            if (!slock) {
                return slock.error();
            }
            session->sibling_session_lock_ = std::move(slock.value());
        }
    }

    // Read optional world-level DataVersion (or pre-1.9 Anvil 'version' == 19133)
    // and Forge 1.7.10-1.12.2 FML numeric block ID registry from level.dat
    bool detected_pre_118_anvil = false;
    const auto level_dat = world_dir / "level.dat";
    if (std::filesystem::is_regular_file(level_dat, ec) && !ec) {
        if (auto nbt = nbt::read_nbt_file(level_dat)) {
            if (const auto* root = nbt.value().tag.as_compound()) {
                if (const auto* data = root->get_compound("Data")) {
                    session->world_data_version_ = data->get_int("DataVersion").value_or(0);
                    if (session->world_data_version_ == 0 && data->get_int("version").value_or(0) == 19133) {
                        detected_pre_118_anvil = true;
                    }
                }
                if (const auto* fml = root->get_compound("FML")) {
                    // MC 1.12.2 Forge: FML/Registries/minecraft:blocks/ids
                    if (const auto* regs = fml->get_compound("Registries")) {
                        if (const auto* blk_reg = regs->get_compound("minecraft:blocks")) {
                            if (const auto* ids = blk_reg->get_list("ids")) {
                                for (const auto& entry : ids->items) {
                                    const auto* c = entry.as_compound();
                                    if (!c) continue;
                                    const auto* k = c->get_string("K");
                                    const auto v = c->get_int("V");
                                    if (k && !k->empty() && v && *v >= 0 && *v <= 65535) {
                                        session->legacy_fml_block_ids_[static_cast<std::uint16_t>(*v)] = *k;
                                    }
                                }
                            }
                        }
                    }
                    // MC 1.7.10 - 1.11.2 Forge: FML/ItemData (prefix '\x01' marks blocks)
                    if (session->legacy_fml_block_ids_.empty()) {
                        if (const auto* item_data = fml->get_list("ItemData")) {
                            for (const auto& entry : item_data->items) {
                                const auto* c = entry.as_compound();
                                if (!c) continue;
                                const auto* k = c->get_string("K");
                                const auto v = c->get_int("V");
                                if (k && k->size() >= 2 && (*k)[0] == '\x01' && v && *v >= 0 && *v <= 65535) {
                                    session->legacy_fml_block_ids_[static_cast<std::uint16_t>(*v)] = k->substr(1);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Initialize sensible dimension height bounds (automatically expanded if chunks contain datapack sections)
    if (session->dimension_.id == "minecraft:the_nether" ||
        session->dimension_.id == "minecraft:the_end") {
        session->min_valid_y_ = 0;
        session->max_valid_y_ = 255;
    } else if (detected_pre_118_anvil ||
               (session->world_data_version_ > 0 && session->world_data_version_ < 2860)) {
        session->min_valid_y_ = 0;
        session->max_valid_y_ = 255;
    } else {
        session->min_valid_y_ = -64;
        session->max_valid_y_ = 319;
    }

    session->autosave_session_token_ = generate_autosave_session_token();
    return session;
}

void WorldSession::expand_valid_y_from_chunk(const ChunkData& chunk) noexcept {
    for (const auto& [sy, sec] : chunk.sections) {
        if (!sec || !sec->has_block_states()) {
            continue;
        }
        const std::int32_t base_y = static_cast<std::int32_t>(sy) * 16;
        // Guard against corrupt out-of-spec section indices while supporting Terralith / tall datapacks
        if (base_y >= -2032) {
            std::int32_t cur_min = min_valid_y_.load(std::memory_order_relaxed);
            while (base_y < cur_min &&
                   !min_valid_y_.compare_exchange_weak(cur_min, base_y, std::memory_order_relaxed)) {
            }
        }
        const std::int32_t top_y = base_y + 15;
        if (top_y <= 2031) {
            std::int32_t cur_max = max_valid_y_.load(std::memory_order_relaxed);
            while (top_y > cur_max &&
                   !max_valid_y_.compare_exchange_weak(cur_max, top_y, std::memory_order_relaxed)) {
            }
        }
    }
}

void WorldSession::load_chunk_entities_if_missing(ChunkData& chunk, RegionPos rpos) const {
    if (!chunk.entities.empty() || dimension_.entities_dir.empty()) {
        return;
    }
    const auto epath = region_file_path(dimension_.entities_dir, rpos);
    std::error_code eec;
    if (std::filesystem::is_regular_file(epath, eec) && !eec) {
        if (auto eraw = read_region_chunk(
                epath, rpos, chunk_local_in_region(chunk.pos.x), chunk_local_in_region(chunk.pos.z));
            eraw && eraw.value().has_value()) {
            if (auto eparsed = nbt::parse_nbt_raw(eraw.value()->uncompressed_nbt)) {
                if (const auto* eroot = eparsed.value().tag.as_compound()) {
                    const std::int32_t edv = eroot->get_int("DataVersion").value_or(chunk.data_version);
                    if (const auto* elist = eroot->get_list("Entities")) {
                        chunk.entities = parse_entities_nbt_list(*elist, edv);
                    }
                }
            }
        }
    }
}

std::vector<ChunkPos> WorldSession::collect_box_target_chunks(
    std::int32_t cx0,
    std::int32_t cx1,
    std::int32_t cz0,
    std::int32_t cz1,
    const std::vector<ChunkPos>* existing_chunks_filter) const {
    std::vector<ChunkPos> targets;
    if (existing_chunks_filter != nullptr) {
        for (const auto& c : *existing_chunks_filter) {
            if (c.x >= cx0 && c.x <= cx1 && c.z >= cz0 && c.z <= cz1) {
                targets.push_back(c);
            }
        }
        std::sort(targets.begin(), targets.end());
        targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
        return targets;
    }

    const std::int64_t span_x = static_cast<std::int64_t>(cx1) - static_cast<std::int64_t>(cx0) + 1;
    const std::int64_t span_z = static_cast<std::int64_t>(cz1) - static_cast<std::int64_t>(cz0) + 1;
    if (span_x <= 0 || span_z <= 0) {
        return targets;
    }

    // Guard against huge boxes (e.g. +-30M blocks): never allocate billions of ChunkPos entries!
    // When the box exceeds 65,536 candidate chunks, intersect only with actual region files on disk.
    constexpr std::int64_t kMaxDirectGridChunks = 65536;
    const bool exceeds_grid_cap =
        (span_x > kMaxDirectGridChunks) || (span_z > kMaxDirectGridChunks) ||
        (span_x > (kMaxDirectGridChunks / span_z));
    if (!exceeds_grid_cap) {
        targets.reserve(static_cast<std::size_t>(span_x * span_z));
        for (std::int32_t cz = cz0; cz <= cz1; ++cz) {
            for (std::int32_t cx = cx0; cx <= cx1; ++cx) {
                targets.push_back(ChunkPos{cx, cz});
            }
        }
        return targets;
    }

    const std::int32_t rx0 = chunk_to_region(cx0);
    const std::int32_t rx1 = chunk_to_region(cx1);
    const std::int32_t rz0 = chunk_to_region(cz0);
    const std::int32_t rz1 = chunk_to_region(cz1);
    const auto rfiles = list_region_files(dimension_.region_dir);
    for (const auto& rf : rfiles) {
        if (rf.pos.x < rx0 || rf.pos.x > rx1 || rf.pos.z < rz0 || rf.pos.z > rz1) {
            continue;
        }
        auto keys = list_region_chunks(rf.path);
        if (!keys) {
            continue;
        }
        for (const auto& k : keys.value()) {
            const ChunkPos cp{rf.pos.x * 32 + k.local_x, rf.pos.z * 32 + k.local_z};
            if (cp.x >= cx0 && cp.x <= cx1 && cp.z >= cz0 && cp.z <= cz1) {
                targets.push_back(cp);
            }
        }
    }
    std::sort(targets.begin(), targets.end());
    targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
    return targets;
}

void WorldSession::touch_lru_locked(ChunkPos pos) {
    auto it = chunks_.find(pos);
    if (it == chunks_.end()) {
        return;
    }
    lru_order_.splice(lru_order_.begin(), lru_order_, it->second.lru_it);
}

void WorldSession::sync_dirty_tracking_locked(CacheEntry& entry) noexcept {
    const bool now_dirty = entry.chunk && entry.chunk->dirty;
    if (now_dirty == entry.tracked_dirty) {
        return;
    }
    if (now_dirty) {
        dirty_chunk_count_.fetch_add(1, std::memory_order_relaxed);
    } else {
        const std::size_t prev = dirty_chunk_count_.load(std::memory_order_relaxed);
        if (prev > 0) {
            dirty_chunk_count_.store(prev - 1, std::memory_order_relaxed);
        }
    }
    entry.tracked_dirty = now_dirty;
}

void WorldSession::update_cached_bytes_locked(CacheEntry& entry) {
    const std::size_t fresh = entry.chunk ? entry.chunk->approximate_memory_bytes() : 0;
    std::size_t cur = cached_bytes_.load(std::memory_order_relaxed);
    if (cur >= entry.tracked_bytes) {
        cur -= entry.tracked_bytes;
    } else {
        cur = 0;
    }
    entry.tracked_bytes = fresh;
    cached_bytes_.store(cur + fresh, std::memory_order_relaxed);
    sync_dirty_tracking_locked(entry);
}

void WorldSession::ensure_chunk_cached_locked(ChunkPos pos, const std::shared_ptr<ChunkData>& chunk) {
    if (!chunk) {
        return;
    }
    if (auto it = chunks_.find(pos); it != chunks_.end()) {
        it->second.chunk = chunk;
        touch_lru_locked(pos);
        update_cached_bytes_locked(it->second);
        return;
    }
    lru_order_.push_front(pos);
    CacheEntry entry;
    entry.chunk = chunk;
    entry.lru_it = lru_order_.begin();
    entry.tracked_bytes = 0;
    entry.tracked_dirty = false;
    auto [ins_it, inserted] = chunks_.emplace(pos, std::move(entry));
    (void)inserted;
    loaded_chunk_count_.store(chunks_.size(), std::memory_order_relaxed);
    update_cached_bytes_locked(ins_it->second);
}

void WorldSession::evict_lru_if_needed_locked(std::optional<ChunkPos> pinned_pos) {
    if (cached_bytes_.load(std::memory_order_relaxed) <= options_.max_cache_bytes) {
        return;
    }

    auto rit = lru_order_.rbegin();
    while (cached_bytes_.load(std::memory_order_relaxed) > options_.max_cache_bytes &&
           rit != lru_order_.rend()) {
        const ChunkPos pos = *rit;
        auto map_it = chunks_.find(pos);
        if (map_it == chunks_.end()) {
            ++rit;
            continue;
        }

        const bool is_dirty = map_it->second.chunk && map_it->second.chunk->dirty;
        const bool in_active_tx = tx_pinned_chunks_.contains(pos);
        const bool is_pinned = pinned_pos.has_value() && (*pinned_pos == pos);
        if (is_dirty || in_active_tx || is_pinned) {
            ++rit;
            continue;
        }

        std::size_t cur = cached_bytes_.load(std::memory_order_relaxed);
        if (cur >= map_it->second.tracked_bytes) {
            cur -= map_it->second.tracked_bytes;
        } else {
            cur = 0;
        }
        cached_bytes_.store(cur, std::memory_order_relaxed);
        if (map_it->second.tracked_dirty) {
            const std::size_t prev_d = dirty_chunk_count_.load(std::memory_order_relaxed);
            if (prev_d > 0) {
                dirty_chunk_count_.store(prev_d - 1, std::memory_order_relaxed);
            }
        }

        auto fwd_it = std::prev(rit.base());
        auto next_fwd = lru_order_.erase(fwd_it);
        chunks_.erase(map_it);
        loaded_chunk_count_.store(chunks_.size(), std::memory_order_relaxed);
        rit = std::make_reverse_iterator(next_fwd);
    }
}

io::Result<std::shared_ptr<ChunkData>> WorldSession::get_chunk_shared(ChunkPos pos) {
    {
        std::unique_lock lock(cache_mutex_);
        if (auto it = chunks_.find(pos); it != chunks_.end()) {
            touch_lru_locked(pos);
            return it->second.chunk;
        }
    }

    const RegionPos rpos{chunk_to_region(pos.x), chunk_to_region(pos.z)};
    const auto rpath = region_file_path(dimension_.region_dir, rpos);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(rpath, ec) || ec) {
        return std::shared_ptr<ChunkData>{};
    }

    auto raw = read_region_chunk(rpath, rpos, chunk_local_in_region(pos.x), chunk_local_in_region(pos.z));
    if (!raw) {
        return raw.error();
    }
    if (!raw.value().has_value()) {
        return std::shared_ptr<ChunkData>{};
    }

    bool used_geometry_only_fallback = false;
    nbt::ParseOptions parse_opts{};
    if (options_.oversized_chunk_nbt_threshold_bytes > 0 &&
        raw.value()->uncompressed_nbt.size() > options_.oversized_chunk_nbt_threshold_bytes) {
        parse_opts.chunk_geometry_only = true;
        used_geometry_only_fallback = true;
    }

    auto parsed = nbt::parse_nbt_raw(raw.value()->uncompressed_nbt, parse_opts);
    if (!parsed && !used_geometry_only_fallback) {
        // Fallback for NBT-bomb / book-ban chunks that hit tag-count or allocation caps:
        // skip block_entities/entities/ticks so rendering still succeeds and protect chunk from edits.
        nbt::ParseOptions geom_opts{};
        geom_opts.chunk_geometry_only = true;
        auto geom_parsed = nbt::parse_nbt_raw(raw.value()->uncompressed_nbt, geom_opts);
        if (geom_parsed) {
            parsed = std::move(geom_parsed);
            used_geometry_only_fallback = true;
        }
    }
    if (!parsed) {
        return parsed.error();
    }

    const auto* fml_ptr = legacy_fml_block_ids_.empty() ? nullptr : &legacy_fml_block_ids_;
    auto decoded = decode_chunk_nbt(
        parsed.value(), block_interner_, biome_interner_, raw.value()->compression_id, fml_ptr);
    if (!decoded) {
        return decoded.error();
    }

    auto chunk_ptr = std::make_shared<ChunkData>(std::move(decoded.value()));
    if (chunk_ptr->pos != pos) {
        // Guard against corrupt/relocated region entries whose embedded xPos/zPos disagree with
        // their Anvil slot: fix coordinates to the requested slot and lock read-only so saving
        // or neighbor lighting invalidation can NEVER overwrite a different chunk slot!
        chunk_ptr->pos = pos;
        chunk_ptr->read_only_warning = true;
    }
    if (used_geometry_only_fallback) {
        chunk_ptr->oversized_nbt_skipped = true;
        chunk_ptr->read_only_warning = true;
        oversized_chunks_protected_.fetch_add(1, std::memory_order_relaxed);
    }

    // Load MC 1.17+ world entities from entities/r.X.Z.mca (read-only, non-fatal if absent)
    load_chunk_entities_if_missing(*chunk_ptr, rpos);

    expand_valid_y_from_chunk(*chunk_ptr);
    const std::size_t bytes = chunk_ptr->approximate_memory_bytes();

    std::unique_lock lock(cache_mutex_);
    if (auto it = chunks_.find(pos); it != chunks_.end()) {
        touch_lru_locked(pos);
        return it->second.chunk;
    }
    lru_order_.push_front(pos);
    CacheEntry entry;
    entry.chunk = chunk_ptr;
    entry.lru_it = lru_order_.begin();
    entry.tracked_bytes = bytes;
    entry.tracked_dirty = false;
    cached_bytes_.fetch_add(bytes, std::memory_order_relaxed);

    auto [ins_it, inserted] = chunks_.emplace(pos, std::move(entry));
    (void)inserted;
    loaded_chunk_count_.store(chunks_.size(), std::memory_order_relaxed);
    sync_dirty_tracking_locked(ins_it->second);

    evict_lru_if_needed_locked(pos);
    return chunk_ptr;
}

io::Result<ChunkData*> WorldSession::get_chunk(ChunkPos pos) {
    auto res = get_chunk_shared(pos);
    if (!res) {
        return res.error();
    }
    return res.value().get();
}

std::shared_ptr<const ChunkData> WorldSession::find_loaded_chunk_shared(ChunkPos pos) const noexcept {
    std::shared_lock lock(cache_mutex_);
    if (auto it = chunks_.find(pos); it != chunks_.end()) {
        return it->second.chunk;
    }
    return nullptr;
}

std::map<ChunkPos, std::shared_ptr<const ChunkData>> WorldSession::snapshot_dirty_chunks() const {
    std::map<ChunkPos, std::shared_ptr<const ChunkData>> out;
    std::shared_lock lock(cache_mutex_);
    for (const auto& [cpos, entry] : chunks_) {
        if (entry.chunk && entry.chunk->dirty) {
            out.emplace(cpos, entry.chunk);
        }
    }
    return out;
}

std::shared_ptr<const ChunkSection> WorldSession::get_section_snapshot(
    ChunkPos pos,
    std::int8_t section_y) {
    auto chunk_res = get_chunk_shared(pos);
    if (!chunk_res || !chunk_res.value()) {
        return nullptr;
    }
    const auto& sections = chunk_res.value()->sections;
    if (auto it = sections.find(section_y); it != sections.end()) {
        return it->second;
    }
    return nullptr;
}

void WorldSession::set_max_cache_bytes(std::size_t bytes) {
    std::unique_lock lock(cache_mutex_);
    options_.max_cache_bytes = std::max<std::size_t>(bytes, 32ULL * 1024ULL * 1024ULL);
    evict_lru_if_needed_locked(std::nullopt);
}

void WorldSession::clear_clean_cache() {
    std::unique_lock lock(cache_mutex_);
    for (auto it = chunks_.begin(); it != chunks_.end();) {
        const ChunkPos pos = it->first;
        const bool is_dirty = it->second.chunk && it->second.chunk->dirty;
        const bool in_active_tx = tx_pinned_chunks_.contains(pos);
        if (is_dirty || in_active_tx) {
            ++it;
            continue;
        }
        std::size_t cur = cached_bytes_.load(std::memory_order_relaxed);
        cur = (cur >= it->second.tracked_bytes) ? (cur - it->second.tracked_bytes) : 0;
        cached_bytes_.store(cur, std::memory_order_relaxed);
        if (it->second.tracked_dirty) {
            const std::size_t prev_d = dirty_chunk_count_.load(std::memory_order_relaxed);
            if (prev_d > 0) {
                dirty_chunk_count_.store(prev_d - 1, std::memory_order_relaxed);
            }
        }
        lru_order_.erase(it->second.lru_it);
        it = chunks_.erase(it);
    }
    loaded_chunk_count_.store(chunks_.size(), std::memory_order_relaxed);
}

void WorldSession::set_max_undo_bytes(std::size_t bytes) {
    std::lock_guard tx_lock(tx_mutex_);
    options_.max_undo_bytes = bytes;
    trim_undo_stack_to_budget_locked();
}

std::size_t WorldSession::undo_memory_bytes_locked() const noexcept {
    std::unordered_set<const ChunkSection*> seen_sections;
    std::size_t total = 0;
    auto count_stack = [&](const std::deque<TransactionRecord>& stack) {
        for (const auto& tx : stack) {
            for (const auto& [cp, snap] : tx.before) {
                (void)cp;
                for (const auto& [sy, sec] : snap.sections) {
                    (void)sy;
                    if (sec && seen_sections.insert(sec.get()).second) {
                        total += sec->approximate_memory_bytes();
                    }
                }
                for (const auto& be : snap.block_entities) {
                    total += be.raw_nbt.size() + be.id.size() + sizeof(RawBlockEntity);
                }
            }
            for (const auto& [cp, snap] : tx.after) {
                (void)cp;
                for (const auto& [sy, sec] : snap.sections) {
                    (void)sy;
                    if (sec && seen_sections.insert(sec.get()).second) {
                        total += sec->approximate_memory_bytes();
                    }
                }
                for (const auto& be : snap.block_entities) {
                    total += be.raw_nbt.size() + be.id.size() + sizeof(RawBlockEntity);
                }
            }
        }
    };
    count_stack(undo_stack_);
    count_stack(redo_stack_);
    return total;
}

std::size_t WorldSession::undo_memory_bytes() const noexcept {
    std::lock_guard tx_lock(tx_mutex_);
    return undo_memory_bytes_locked();
}

void WorldSession::trim_undo_stack_to_budget_locked() {
    while (undo_stack_.size() > options_.max_undo_steps && undo_stack_.size() > 1) {
        undo_stack_.pop_front();
    }
    if (options_.max_undo_bytes != 0) {
        // Always preserve at least the latest Undo step so the user can revert even a giant edit!
        while (undo_stack_.size() > 1 && undo_memory_bytes_locked() > options_.max_undo_bytes) {
            undo_stack_.pop_front();
        }
    }
    undo_count_.store(undo_stack_.size(), std::memory_order_release);
}

void WorldSession::record_chunk_for_transaction(ChunkPos pos, const ChunkData& chunk) {
    record_chunk_before_mutation(pos, chunk);
}

void WorldSession::notify_chunk_mutated(ChunkPos pos) {
    {
        std::unique_lock lock(cache_mutex_);
        if (auto it = chunks_.find(pos); it != chunks_.end()) {
            update_cached_bytes_locked(it->second);
        }
    }
    edit_revision_.fetch_add(1, std::memory_order_release);
}

void WorldSession::publish_mutated_chunk(ChunkPos pos, std::shared_ptr<ChunkData> chunk) {
    if (!chunk) {
        return;
    }
    {
        std::unique_lock lock(cache_mutex_);
        ensure_chunk_cached_locked(pos, std::move(chunk));
    }
    edit_revision_.fetch_add(1, std::memory_order_release);
}

io::Result<RuntimeStateId> WorldSession::get_block(BlockPos pos) {
    const ChunkPos cpos{block_to_chunk(pos.x), block_to_chunk(pos.z)};
    auto chunk_res = get_chunk_shared(cpos);
    if (!chunk_res) {
        return chunk_res.error();
    }
    if (!chunk_res.value()) {
        return kAirStateId;
    }
    return chunk_res.value()->get_block(
        block_local_in_section(pos.x), pos.y, block_local_in_section(pos.z));
}

io::Result<BiomeId> WorldSession::get_biome(BlockPos pos) {
    const ChunkPos cpos{block_to_chunk(pos.x), block_to_chunk(pos.z)};
    auto chunk_res = get_chunk_shared(cpos);
    if (!chunk_res) {
        return chunk_res.error();
    }
    if (!chunk_res.value()) {
        return kDefaultBiomeId;
    }
    return chunk_res.value()->get_biome(
        block_local_in_section(pos.x), pos.y, block_local_in_section(pos.z));
}

WorldSession::ChunkSnapshot WorldSession::capture_snapshot(const ChunkData& chunk) {
    ChunkSnapshot snap;
    snap.sections = chunk.sections; // O(1) COW shared_ptr copy!
    snap.block_entities = chunk.block_entities;
    snap.biomes_modified = chunk.biomes_modified;
    snap.was_dirty = chunk.dirty;
    for (const char* tk : {"block_ticks", "fluid_ticks", "TileTicks", "LiquidTicks"}) {
        if (const auto* tag = chunk.passthrough_root.get(tk)) {
            snap.scheduled_ticks.emplace(tk, *tag);
        }
    }
    return snap;
}

void WorldSession::apply_snapshot(ChunkData& chunk, const ChunkSnapshot& snap) {
    chunk.sections = snap.sections;
    chunk.block_entities = snap.block_entities;
    chunk.biomes_modified = snap.biomes_modified;
    chunk.dirty = snap.was_dirty;
    for (const char* tk : {"block_ticks", "fluid_ticks", "TileTicks", "LiquidTicks"}) {
        if (auto it = snap.scheduled_ticks.find(tk); it != snap.scheduled_ticks.end()) {
            chunk.passthrough_root.set(tk, it->second);
        } else {
            chunk.passthrough_root.entries.erase(tk);
        }
    }
}

void WorldSession::record_chunk_before_mutation(ChunkPos pos, const ChunkData& chunk) {
    std::lock_guard tx_lock(tx_mutex_);
    if (!active_tx_.has_value()) {
        return;
    }
    if (!active_tx_->before.contains(pos)) {
        active_tx_->before.emplace(pos, capture_snapshot(chunk));
        std::unique_lock cache_lock(cache_mutex_);
        tx_pinned_chunks_.insert(pos);
    }
}

void WorldSession::begin_transaction(std::string label) {
    std::lock_guard tx_lock(tx_mutex_);
    if (active_tx_.has_value()) {
        commit_transaction_locked();
    }
    TransactionRecord tx;
    tx.label = std::move(label);
    active_tx_ = std::move(tx);
    has_active_tx_.store(true, std::memory_order_release);
}

void WorldSession::commit_transaction_locked() {
    if (!active_tx_.has_value()) {
        return;
    }
    TransactionRecord tx = std::move(*active_tx_);
    active_tx_.reset();
    has_active_tx_.store(false, std::memory_order_release);

    {
        std::unique_lock lock(cache_mutex_);
        tx_pinned_chunks_.clear();
        if (!tx.before.empty()) {
            for (const auto& [cpos, before_snap] : tx.before) {
                (void)before_snap;
                if (auto it = chunks_.find(cpos); it != chunks_.end() && it->second.chunk) {
                    tx.after.emplace(cpos, capture_snapshot(*it->second.chunk));
                    update_cached_bytes_locked(it->second);
                }
            }
        }
    }

    if (tx.before.empty()) {
        return;
    }

    undo_stack_.push_back(std::move(tx));
    redo_stack_.clear();
    redo_count_.store(0, std::memory_order_release);
    trim_undo_stack_to_budget_locked();
}

void WorldSession::commit_transaction() {
    std::lock_guard tx_lock(tx_mutex_);
    commit_transaction_locked();
}

void WorldSession::rollback_transaction() {
    std::lock_guard tx_lock(tx_mutex_);
    if (!active_tx_.has_value()) {
        return;
    }
    TransactionRecord tx = std::move(*active_tx_);
    active_tx_.reset();
    has_active_tx_.store(false, std::memory_order_release);

    std::unique_lock lock(cache_mutex_);
    tx_pinned_chunks_.clear();
    for (const auto& [cpos, before_snap] : tx.before) {
        if (auto it = chunks_.find(cpos); it != chunks_.end() && it->second.chunk) {
            cow_ensure_unique(it->second.chunk);
            apply_snapshot(*it->second.chunk, before_snap);
            update_cached_bytes_locked(it->second);
        }
    }
}

io::Result<bool> WorldSession::set_block(BlockPos pos, RuntimeStateId state) {
    if (options_.read_only) {
        return io::make_error("Cannot edit world opened in read-only mode");
    }
    if (pos.y < min_valid_y() || pos.y > max_valid_y()) {
        return false;
    }

    const bool auto_tx = !has_active_transaction();
    if (auto_tx) {
        begin_transaction("Set Block");
    }

    const ChunkPos cpos{block_to_chunk(pos.x), block_to_chunk(pos.z)};
    auto chunk_res = get_chunk_shared(cpos);
    if (!chunk_res) {
        if (auto_tx) rollback_transaction();
        return chunk_res.error();
    }
    std::shared_ptr<ChunkData> chunk = std::move(chunk_res.value());
    if (!chunk) {
        if (auto_tx) rollback_transaction();
        return io::make_error("Chunk does not exist on disk at (" +
                              std::to_string(cpos.x) + ", " + std::to_string(cpos.z) + ")");
    }
    if (chunk->read_only_warning) {
        if (auto_tx) rollback_transaction();
        if (chunk->oversized_nbt_skipped) {
            return io::make_error(
                "Refusing to modify oversized/book-ban chunk (" + std::to_string(cpos.x) + ", " +
                std::to_string(cpos.z) + ") loaded in geometry-only mode to preserve its block entities");
        }
        return io::make_error(
            "Refusing to modify chunk with unverified future DataVersion " +
            std::to_string(chunk->data_version));
    }
    if (!options_.allow_proto_chunk_edits && chunk->is_proto_chunk()) {
        if (auto_tx) rollback_transaction();
        return io::make_error(
            "Refusing to modify ungenerated proto-chunk (Status='" + chunk->status + "')");
    }

    const int lx = block_local_in_section(pos.x);
    const int lz = block_local_in_section(pos.z);
    if (chunk->get_block(lx, pos.y, lz) == state) {
        if (auto_tx) commit_transaction();
        return false;
    }

    record_chunk_before_mutation(cpos, *chunk);
    {
        std::unique_lock lock(cache_mutex_);
        auto it = chunks_.find(cpos);
        if (it != chunks_.end() && it->second.chunk) {
            chunk.reset();
            cow_ensure_unique(it->second.chunk);
            it->second.chunk->set_block(lx, pos.y, lz, state);
            it->second.chunk->remove_block_entity_at(pos);
            update_cached_bytes_locked(it->second);
        } else {
            cow_ensure_unique(chunk);
            chunk->set_block(lx, pos.y, lz, state);
            chunk->remove_block_entity_at(pos);
            ensure_chunk_cached_locked(cpos, chunk);
        }
    }
    edit_revision_.fetch_add(1, std::memory_order_release);

    if (auto_tx) {
        commit_transaction();
    }
    return true;
}

io::Result<bool> WorldSession::set_block_entity(const RawBlockEntity& be, bool record_undo) {
    if (options_.read_only) {
        return io::make_error("Cannot edit world opened in read-only mode");
    }

    const bool auto_tx = record_undo && !has_active_transaction();
    if (auto_tx) {
        begin_transaction("Set BlockEntity");
    }

    const ChunkPos cpos{block_to_chunk(be.pos.x), block_to_chunk(be.pos.z)};
    auto chunk_res = get_chunk_shared(cpos);
    if (!chunk_res) {
        if (auto_tx) rollback_transaction();
        return chunk_res.error();
    }
    std::shared_ptr<ChunkData> chunk = std::move(chunk_res.value());
    if (!chunk) {
        if (auto_tx) rollback_transaction();
        return io::make_error("Chunk does not exist on disk at (" +
                              std::to_string(cpos.x) + ", " + std::to_string(cpos.z) + ")");
    }
    if (chunk->read_only_warning) {
        if (auto_tx) rollback_transaction();
        if (chunk->oversized_nbt_skipped) {
            return io::make_error(
                "Refusing to modify oversized/book-ban chunk (" + std::to_string(cpos.x) + ", " +
                std::to_string(cpos.z) + ") loaded in geometry-only mode to preserve its block entities");
        }
        return io::make_error(
            "Refusing to modify chunk with unverified future DataVersion " +
            std::to_string(chunk->data_version));
    }
    if (!options_.allow_proto_chunk_edits && chunk->is_proto_chunk()) {
        if (auto_tx) rollback_transaction();
        return io::make_error(
            "Refusing to modify ungenerated proto-chunk (Status='" + chunk->status + "')");
    }

    record_chunk_before_mutation(cpos, *chunk);
    {
        std::unique_lock lock(cache_mutex_);
        auto it = chunks_.find(cpos);
        if (it != chunks_.end() && it->second.chunk) {
            chunk.reset();
            cow_ensure_unique(it->second.chunk);
            it->second.chunk->remove_block_entity_at(be.pos);
            it->second.chunk->block_entities.push_back(be);
            it->second.chunk->dirty = true;
            ++it->second.chunk->edit_revision;
            update_cached_bytes_locked(it->second);
        } else {
            cow_ensure_unique(chunk);
            chunk->remove_block_entity_at(be.pos);
            chunk->block_entities.push_back(be);
            chunk->dirty = true;
            ++chunk->edit_revision;
            ensure_chunk_cached_locked(cpos, chunk);
        }
    }
    edit_revision_.fetch_add(1, std::memory_order_release);

    if (auto_tx) {
        commit_transaction();
    }
    return true;
}

io::Result<bool> WorldSession::set_biome(BlockPos pos, BiomeId biome) {
    if (options_.read_only) {
        return io::make_error("Cannot edit world opened in read-only mode");
    }
    if (pos.y < min_valid_y() || pos.y > max_valid_y()) {
        return false;
    }

    const bool auto_tx = !has_active_transaction();
    if (auto_tx) {
        begin_transaction("Set Biome");
    }

    const ChunkPos cpos{block_to_chunk(pos.x), block_to_chunk(pos.z)};
    auto chunk_res = get_chunk_shared(cpos);
    if (!chunk_res) {
        if (auto_tx) rollback_transaction();
        return chunk_res.error();
    }
    std::shared_ptr<ChunkData> chunk = std::move(chunk_res.value());
    if (!chunk) {
        if (auto_tx) rollback_transaction();
        return io::make_error("Chunk does not exist on disk");
    }
    if (chunk->read_only_warning) {
        if (auto_tx) rollback_transaction();
        return io::make_error("Refusing to modify chunk with unverified future DataVersion");
    }
    if (!options_.allow_proto_chunk_edits && chunk->is_proto_chunk()) {
        if (auto_tx) rollback_transaction();
        return io::make_error(
            "Refusing to modify ungenerated proto-chunk (Status='" + chunk->status + "')");
    }

    const int lx = block_local_in_section(pos.x);
    const int lz = block_local_in_section(pos.z);
    if (chunk->get_biome(lx, pos.y, lz) == biome) {
        if (auto_tx) commit_transaction();
        return false;
    }

    record_chunk_before_mutation(cpos, *chunk);
    {
        std::unique_lock lock(cache_mutex_);
        auto it = chunks_.find(cpos);
        if (it != chunks_.end() && it->second.chunk) {
            chunk.reset();
            cow_ensure_unique(it->second.chunk);
            it->second.chunk->set_biome(lx, pos.y, lz, biome);
            update_cached_bytes_locked(it->second);
        } else {
            cow_ensure_unique(chunk);
            chunk->set_biome(lx, pos.y, lz, biome);
            ensure_chunk_cached_locked(cpos, chunk);
        }
    }
    edit_revision_.fetch_add(1, std::memory_order_release);

    if (auto_tx) {
        commit_transaction();
    }
    return true;
}

io::Result<EditStats> WorldSession::fill_box(
    BlockPos min_pos,
    BlockPos max_pos,
    RuntimeStateId state) {
    return fill_box_parallel(min_pos, max_pos, state, BulkEditOptions{});
}

io::Result<EditStats> WorldSession::replace_box(
    BlockPos min_pos,
    BlockPos max_pos,
    RuntimeStateId from_state,
    RuntimeStateId to_state) {
    if (from_state == to_state) {
        return EditStats{};
    }
    return replace_matching_box_parallel(
        min_pos,
        max_pos,
        [from_state](RuntimeStateId sid) { return sid == from_state; },
        to_state,
        BulkEditOptions{});
}

io::Result<EditStats> WorldSession::fill_box_parallel(
    BlockPos min_pos,
    BlockPos max_pos,
    RuntimeStateId state,
    const BulkEditOptions& opts) {
    if (options_.read_only) {
        return io::make_error("Cannot edit world opened in read-only mode");
    }

    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t y0 = std::max(std::min(min_pos.y, max_pos.y), min_valid_y());
    const std::int32_t y1 = std::min(std::max(min_pos.y, max_pos.y), max_valid_y());
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);
    if (y0 > y1) {
        return EditStats{};
    }

    const std::int32_t cx0 = block_to_chunk(x0);
    const std::int32_t cx1 = block_to_chunk(x1);
    const std::int32_t cz0 = block_to_chunk(z0);
    const std::int32_t cz1 = block_to_chunk(z1);

    std::vector<ChunkPos> targets =
        collect_box_target_chunks(cx0, cx1, cz0, cz1, opts.existing_chunks_filter);

    const bool auto_tx = opts.record_undo && !has_active_transaction();
    if (auto_tx) {
        begin_transaction("Fill Box");
    }

    unsigned int workers = opts.thread_count;
    if (workers == 0) {
        const unsigned int hw = std::thread::hardware_concurrency();
        workers = std::clamp(hw > 0 ? hw : 4U, 1U, 12U);
    }
    const std::size_t batch_size = std::max<std::size_t>(64ULL, static_cast<std::size_t>(workers) * 16ULL);

    EditStats total_stats{};
    std::size_t processed_chunks = 0;

    struct BatchItem {
        ChunkPos cpos;
        std::shared_ptr<ChunkData> chunk;
        int lx0 = 0;
        int lx1 = 15;
        int lz0 = 0;
        int lz1 = 15;
        bool had_before_tx = false;
        ChunkData::LocalEditResult result{};
    };

    for (std::size_t base = 0; base < targets.size(); base += batch_size) {
        if (opts.cancel_flag != nullptr && opts.cancel_flag->load(std::memory_order_relaxed)) {
            total_stats.cancelled = true;
            break;
        }

        const std::size_t end = std::min(targets.size(), base + batch_size);
        std::vector<BatchItem> batch;
        batch.reserve(end - base);

        for (std::size_t i = base; i < end; ++i) {
            const ChunkPos cpos = targets[i];
            auto chunk_res = get_chunk_shared(cpos);
            if (!chunk_res) {
                if (opts.skip_corrupt_chunks) {
                    ++total_stats.chunks_skipped_errors;
                    if (total_stats.first_chunk_error.empty()) {
                        total_stats.first_chunk_error = chunk_res.error().message;
                    }
                    continue;
                }
                if (auto_tx) rollback_transaction();
                return chunk_res.error();
            }
            auto chunk = std::move(chunk_res.value());
            if (!chunk || chunk->read_only_warning) {
                continue;
            }
            if (!options_.allow_proto_chunk_edits && chunk->is_proto_chunk()) {
                ++total_stats.chunks_skipped_proto;
                continue;
            }
            const std::int32_t bx0 = std::max(x0, cpos.x * 16);
            const std::int32_t bx1 = std::min(x1, cpos.x * 16 + 15);
            const std::int32_t bz0 = std::max(z0, cpos.z * 16);
            const std::int32_t bz1 = std::min(z1, cpos.z * 16 + 15);

            BatchItem item{};
            item.cpos = cpos;
            if (opts.record_undo) {
                std::lock_guard tx_lock(tx_mutex_);
                if (active_tx_.has_value()) {
                    item.had_before_tx = active_tx_->before.contains(cpos);
                    if (!item.had_before_tx) {
                        active_tx_->before.emplace(cpos, capture_snapshot(*chunk));
                        std::unique_lock cache_lock(cache_mutex_);
                        tx_pinned_chunks_.insert(cpos);
                    }
                }
            }
            // COW private copy so concurrent UI/raycast readers never race with worker-pool mutations.
            item.chunk = std::make_shared<ChunkData>(*chunk);
            item.lx0 = block_local_in_section(bx0);
            item.lx1 = block_local_in_section(bx1);
            item.lz0 = block_local_in_section(bz0);
            item.lz1 = block_local_in_section(bz1);
            batch.push_back(std::move(item));
        }

        const std::size_t active_workers =
            (batch.size() >= 2 && workers > 1) ? std::min<std::size_t>(workers, batch.size()) : 1ULL;
        if (active_workers <= 1) {
            for (auto& item : batch) {
                item.result = item.chunk->fill_local_box(
                    item.lx0, item.lx1, y0, y1, item.lz0, item.lz1, state);
            }
        } else {
            std::atomic<std::size_t> next_i{0};
            std::vector<std::thread> pool;
            pool.reserve(active_workers);
            for (std::size_t t = 0; t < active_workers; ++t) {
                pool.emplace_back([&]() {
                    while (true) {
                        const std::size_t idx = next_i.fetch_add(1, std::memory_order_relaxed);
                        if (idx >= batch.size()) {
                            break;
                        }
                        auto& item = batch[idx];
                        item.result = item.chunk->fill_local_box(
                            item.lx0, item.lx1, y0, y1, item.lz0, item.lz1, state);
                    }
                });
            }
            for (auto& th : pool) {
                th.join();
            }
        }

        for (const auto& item : batch) {
            if (item.result.blocks_changed > 0) {
                total_stats.blocks_changed += item.result.blocks_changed;
                total_stats.block_entities_removed += item.result.block_entities_removed;
                ++total_stats.chunks_touched;
                {
                    std::unique_lock lock(cache_mutex_);
                    ensure_chunk_cached_locked(item.cpos, item.chunk);
                }
            } else if (opts.record_undo && !item.had_before_tx) {
                std::lock_guard tx_lock(tx_mutex_);
                if (active_tx_.has_value()) {
                    active_tx_->before.erase(item.cpos);
                    std::unique_lock cache_lock(cache_mutex_);
                    tx_pinned_chunks_.erase(item.cpos);
                }
            }
        }

        processed_chunks = end;
        if (opts.on_progress) {
            opts.on_progress(processed_chunks, targets.size(), total_stats.blocks_changed);
        }
    }

    if (total_stats.cancelled) {
        if (auto_tx) {
            rollback_transaction();
        }
        return total_stats;
    }

    if (total_stats.blocks_changed > 0) {
        edit_revision_.fetch_add(1, std::memory_order_release);
    }
    if (auto_tx) {
        commit_transaction();
    }
    return total_stats;
}

io::Result<EditStats> WorldSession::replace_matching_box_parallel(
    BlockPos min_pos,
    BlockPos max_pos,
    const std::function<bool(RuntimeStateId)>& match_pred,
    RuntimeStateId to_state,
    const BulkEditOptions& opts) {
    if (options_.read_only) {
        return io::make_error("Cannot edit world opened in read-only mode");
    }
    if (!match_pred) {
        return EditStats{};
    }

    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t y0 = std::max(std::min(min_pos.y, max_pos.y), min_valid_y());
    const std::int32_t y1 = std::min(std::max(min_pos.y, max_pos.y), max_valid_y());
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);
    if (y0 > y1) {
        return EditStats{};
    }

    const std::int32_t cx0 = block_to_chunk(x0);
    const std::int32_t cx1 = block_to_chunk(x1);
    const std::int32_t cz0 = block_to_chunk(z0);
    const std::int32_t cz1 = block_to_chunk(z1);

    std::vector<ChunkPos> targets =
        collect_box_target_chunks(cx0, cx1, cz0, cz1, opts.existing_chunks_filter);

    const bool auto_tx = opts.record_undo && !has_active_transaction();
    if (auto_tx) {
        begin_transaction("Replace Box");
    }

    unsigned int workers = opts.thread_count;
    if (workers == 0) {
        const unsigned int hw = std::thread::hardware_concurrency();
        workers = std::clamp(hw > 0 ? hw : 4U, 1U, 12U);
    }
    const std::size_t batch_size = std::max<std::size_t>(64ULL, static_cast<std::size_t>(workers) * 16ULL);

    EditStats total_stats{};
    std::size_t processed_chunks = 0;

    struct BatchItem {
        ChunkPos cpos;
        std::shared_ptr<ChunkData> chunk;
        int lx0 = 0;
        int lx1 = 15;
        int lz0 = 0;
        int lz1 = 15;
        bool had_before_tx = false;
        ChunkData::LocalEditResult result{};
    };

    for (std::size_t base = 0; base < targets.size(); base += batch_size) {
        if (opts.cancel_flag != nullptr && opts.cancel_flag->load(std::memory_order_relaxed)) {
            total_stats.cancelled = true;
            break;
        }

        const std::size_t end = std::min(targets.size(), base + batch_size);
        std::vector<BatchItem> batch;
        batch.reserve(end - base);

        for (std::size_t i = base; i < end; ++i) {
            const ChunkPos cpos = targets[i];
            auto chunk_res = get_chunk_shared(cpos);
            if (!chunk_res) {
                if (opts.skip_corrupt_chunks) {
                    ++total_stats.chunks_skipped_errors;
                    if (total_stats.first_chunk_error.empty()) {
                        total_stats.first_chunk_error = chunk_res.error().message;
                    }
                    continue;
                }
                if (auto_tx) rollback_transaction();
                return chunk_res.error();
            }
            auto chunk = std::move(chunk_res.value());
            if (!chunk || chunk->read_only_warning) {
                continue;
            }
            if (!options_.allow_proto_chunk_edits && chunk->is_proto_chunk()) {
                ++total_stats.chunks_skipped_proto;
                continue;
            }
            const std::int32_t bx0 = std::max(x0, cpos.x * 16);
            const std::int32_t bx1 = std::min(x1, cpos.x * 16 + 15);
            const std::int32_t bz0 = std::max(z0, cpos.z * 16);
            const std::int32_t bz1 = std::min(z1, cpos.z * 16 + 15);

            BatchItem item{};
            item.cpos = cpos;
            if (opts.record_undo) {
                std::lock_guard tx_lock(tx_mutex_);
                if (active_tx_.has_value()) {
                    item.had_before_tx = active_tx_->before.contains(cpos);
                    if (!item.had_before_tx) {
                        active_tx_->before.emplace(cpos, capture_snapshot(*chunk));
                        std::unique_lock cache_lock(cache_mutex_);
                        tx_pinned_chunks_.insert(cpos);
                    }
                }
            }
            item.chunk = std::make_shared<ChunkData>(*chunk);
            item.lx0 = block_local_in_section(bx0);
            item.lx1 = block_local_in_section(bx1);
            item.lz0 = block_local_in_section(bz0);
            item.lz1 = block_local_in_section(bz1);
            batch.push_back(std::move(item));
        }

        const std::size_t active_workers =
            (batch.size() >= 2 && workers > 1) ? std::min<std::size_t>(workers, batch.size()) : 1ULL;
        if (active_workers <= 1) {
            for (auto& item : batch) {
                item.result = item.chunk->replace_local_box(
                    item.lx0, item.lx1, y0, y1, item.lz0, item.lz1, match_pred, to_state);
            }
        } else {
            std::atomic<std::size_t> next_i{0};
            std::vector<std::thread> pool;
            pool.reserve(active_workers);
            for (std::size_t t = 0; t < active_workers; ++t) {
                pool.emplace_back([&]() {
                    while (true) {
                        const std::size_t idx = next_i.fetch_add(1, std::memory_order_relaxed);
                        if (idx >= batch.size()) {
                            break;
                        }
                        auto& item = batch[idx];
                        item.result = item.chunk->replace_local_box(
                            item.lx0, item.lx1, y0, y1, item.lz0, item.lz1, match_pred, to_state);
                    }
                });
            }
            for (auto& th : pool) {
                th.join();
            }
        }

        for (const auto& item : batch) {
            if (item.result.blocks_changed > 0) {
                total_stats.blocks_changed += item.result.blocks_changed;
                total_stats.block_entities_removed += item.result.block_entities_removed;
                ++total_stats.chunks_touched;
                {
                    std::unique_lock lock(cache_mutex_);
                    ensure_chunk_cached_locked(item.cpos, item.chunk);
                }
            } else if (opts.record_undo && !item.had_before_tx) {
                std::lock_guard tx_lock(tx_mutex_);
                if (active_tx_.has_value()) {
                    active_tx_->before.erase(item.cpos);
                    std::unique_lock cache_lock(cache_mutex_);
                    tx_pinned_chunks_.erase(item.cpos);
                }
            }
        }

        processed_chunks = end;
        if (opts.on_progress) {
            opts.on_progress(processed_chunks, targets.size(), total_stats.blocks_changed);
        }
    }

    if (total_stats.cancelled) {
        if (auto_tx) {
            rollback_transaction();
        }
        return total_stats;
    }

    if (total_stats.blocks_changed > 0) {
        edit_revision_.fetch_add(1, std::memory_order_release);
    }
    if (auto_tx) {
        commit_transaction();
    }
    return total_stats;
}

io::Result<EditStats> WorldSession::set_biome_box_parallel(
    BlockPos min_pos,
    BlockPos max_pos,
    BiomeId biome,
    const BulkEditOptions& opts) {
    if (options_.read_only) {
        return io::make_error("Cannot edit world opened in read-only mode");
    }

    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t y0 = std::max(std::min(min_pos.y, max_pos.y), min_valid_y());
    const std::int32_t y1 = std::min(std::max(min_pos.y, max_pos.y), max_valid_y());
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);
    if (y0 > y1) {
        return EditStats{};
    }

    const std::int32_t cx0 = block_to_chunk(x0);
    const std::int32_t cx1 = block_to_chunk(x1);
    const std::int32_t cz0 = block_to_chunk(z0);
    const std::int32_t cz1 = block_to_chunk(z1);

    std::vector<ChunkPos> targets =
        collect_box_target_chunks(cx0, cx1, cz0, cz1, opts.existing_chunks_filter);

    const bool auto_tx = opts.record_undo && !has_active_transaction();
    if (auto_tx) {
        begin_transaction("Set Biome Box");
    }

    unsigned int workers = opts.thread_count;
    if (workers == 0) {
        const unsigned int hw = std::thread::hardware_concurrency();
        workers = std::clamp(hw > 0 ? hw : 4U, 1U, 12U);
    }
    const std::size_t batch_size = std::max<std::size_t>(64ULL, static_cast<std::size_t>(workers) * 16ULL);

    EditStats total_stats{};
    std::size_t processed_chunks = 0;

    struct BatchItem {
        ChunkPos cpos;
        std::shared_ptr<ChunkData> chunk;
        int lx0 = 0;
        int lx1 = 15;
        int lz0 = 0;
        int lz1 = 15;
        bool had_before_tx = false;
        std::size_t changed = 0;
    };

    for (std::size_t base = 0; base < targets.size(); base += batch_size) {
        if (opts.cancel_flag != nullptr && opts.cancel_flag->load(std::memory_order_relaxed)) {
            total_stats.cancelled = true;
            break;
        }

        const std::size_t end = std::min(targets.size(), base + batch_size);
        std::vector<BatchItem> batch;
        batch.reserve(end - base);

        for (std::size_t i = base; i < end; ++i) {
            const ChunkPos cpos = targets[i];
            auto chunk_res = get_chunk_shared(cpos);
            if (!chunk_res) {
                if (opts.skip_corrupt_chunks) {
                    ++total_stats.chunks_skipped_errors;
                    if (total_stats.first_chunk_error.empty()) {
                        total_stats.first_chunk_error = chunk_res.error().message;
                    }
                    continue;
                }
                if (auto_tx) rollback_transaction();
                return chunk_res.error();
            }
            auto chunk = std::move(chunk_res.value());
            if (!chunk || chunk->read_only_warning) {
                continue;
            }
            if (!options_.allow_proto_chunk_edits && chunk->is_proto_chunk()) {
                ++total_stats.chunks_skipped_proto;
                continue;
            }
            const std::int32_t bx0 = std::max(x0, cpos.x * 16);
            const std::int32_t bx1 = std::min(x1, cpos.x * 16 + 15);
            const std::int32_t bz0 = std::max(z0, cpos.z * 16);
            const std::int32_t bz1 = std::min(z1, cpos.z * 16 + 15);

            BatchItem item{};
            item.cpos = cpos;
            if (opts.record_undo) {
                std::lock_guard tx_lock(tx_mutex_);
                if (active_tx_.has_value()) {
                    item.had_before_tx = active_tx_->before.contains(cpos);
                    if (!item.had_before_tx) {
                        active_tx_->before.emplace(cpos, capture_snapshot(*chunk));
                        std::unique_lock cache_lock(cache_mutex_);
                        tx_pinned_chunks_.insert(cpos);
                    }
                }
            }
            item.chunk = std::make_shared<ChunkData>(*chunk);
            item.lx0 = block_local_in_section(bx0);
            item.lx1 = block_local_in_section(bx1);
            item.lz0 = block_local_in_section(bz0);
            item.lz1 = block_local_in_section(bz1);
            batch.push_back(std::move(item));
        }

        const std::size_t active_workers =
            (batch.size() >= 2 && workers > 1) ? std::min<std::size_t>(workers, batch.size()) : 1ULL;
        if (active_workers <= 1) {
            for (auto& item : batch) {
                item.changed = item.chunk->fill_biome_local_box(
                    item.lx0, item.lx1, y0, y1, item.lz0, item.lz1, biome);
            }
        } else {
            std::atomic<std::size_t> next_i{0};
            std::vector<std::thread> pool;
            pool.reserve(active_workers);
            for (std::size_t t = 0; t < active_workers; ++t) {
                pool.emplace_back([&]() {
                    while (true) {
                        const std::size_t idx = next_i.fetch_add(1, std::memory_order_relaxed);
                        if (idx >= batch.size()) {
                            break;
                        }
                        auto& item = batch[idx];
                        item.changed = item.chunk->fill_biome_local_box(
                            item.lx0, item.lx1, y0, y1, item.lz0, item.lz1, biome);
                    }
                });
            }
            for (auto& th : pool) {
                th.join();
            }
        }

        for (const auto& item : batch) {
            if (item.changed > 0) {
                total_stats.blocks_changed += item.changed;
                ++total_stats.chunks_touched;
                {
                    std::unique_lock lock(cache_mutex_);
                    ensure_chunk_cached_locked(item.cpos, item.chunk);
                }
            } else if (opts.record_undo && !item.had_before_tx) {
                std::lock_guard tx_lock(tx_mutex_);
                if (active_tx_.has_value()) {
                    active_tx_->before.erase(item.cpos);
                    std::unique_lock cache_lock(cache_mutex_);
                    tx_pinned_chunks_.erase(item.cpos);
                }
            }
        }

        processed_chunks = end;
        if (opts.on_progress) {
            opts.on_progress(processed_chunks, targets.size(), total_stats.blocks_changed);
        }
    }

    if (total_stats.cancelled) {
        if (auto_tx) {
            rollback_transaction();
        }
        return total_stats;
    }

    if (total_stats.blocks_changed > 0) {
        edit_revision_.fetch_add(1, std::memory_order_release);
    }
    if (auto_tx) {
        commit_transaction();
    }
    return total_stats;
}

io::Result<bool> WorldSession::undo() {
    TransactionRecord tx;
    {
        std::lock_guard tx_lock(tx_mutex_);
        if (undo_stack_.empty()) {
            return false;
        }
        if (active_tx_.has_value()) {
            return io::make_error("Cannot undo while a transaction is active");
        }
        tx = std::move(undo_stack_.back());
        undo_stack_.pop_back();
        undo_count_.store(undo_stack_.size(), std::memory_order_release);
    }

    // Two-phase atomic Undo: preload ALL referenced chunks as shared_ptr (LRU eviction-safe)
    std::vector<std::pair<ChunkPos, std::shared_ptr<ChunkData>>> loaded;
    loaded.reserve(tx.before.size());
    for (const auto& [cpos, before_snap] : tx.before) {
        (void)before_snap;
        auto chunk_res = get_chunk_shared(cpos);
        if (!chunk_res || !chunk_res.value()) {
            std::lock_guard tx_lock(tx_mutex_);
            undo_stack_.push_back(std::move(tx));
            undo_count_.store(undo_stack_.size(), std::memory_order_release);
            return io::make_error("Failed loading chunk (" + std::to_string(cpos.x) + ", " +
                                  std::to_string(cpos.z) + ") during undo — no chunks were modified");
        }
        loaded.emplace_back(cpos, std::move(chunk_res.value()));
    }

    std::vector<ChunkPos> touched_chunks;
    touched_chunks.reserve(loaded.size());
    {
        std::unique_lock lock(cache_mutex_);
        for (auto& [cpos, chunk_ptr] : loaded) {
            auto it = chunks_.find(cpos);
            if (it != chunks_.end() && it->second.chunk) {
                if (chunk_ptr == it->second.chunk) {
                    chunk_ptr.reset();
                }
                cow_ensure_unique(it->second.chunk);
                apply_snapshot(*it->second.chunk, tx.before.at(cpos));
                it->second.chunk->dirty = true;
                ++it->second.chunk->edit_revision;
                it->second.chunk->border_dirty_mask =
                    kChunkBorderWest | kChunkBorderEast | kChunkBorderNorth | kChunkBorderSouth;
                touch_lru_locked(cpos);
                update_cached_bytes_locked(it->second);
            } else {
                cow_ensure_unique(chunk_ptr);
                apply_snapshot(*chunk_ptr, tx.before.at(cpos));
                chunk_ptr->dirty = true;
                ++chunk_ptr->edit_revision;
                chunk_ptr->border_dirty_mask =
                    kChunkBorderWest | kChunkBorderEast | kChunkBorderNorth | kChunkBorderSouth;
                ensure_chunk_cached_locked(cpos, chunk_ptr);
            }
            touched_chunks.push_back(cpos);
        }
    }

    {
        std::lock_guard tx_lock(tx_mutex_);
        last_undo_redo_chunks_ = std::move(touched_chunks);
        redo_stack_.push_back(std::move(tx));
        redo_count_.store(redo_stack_.size(), std::memory_order_release);
    }
    edit_revision_.fetch_add(1, std::memory_order_release);
    return true;
}

io::Result<bool> WorldSession::redo() {
    TransactionRecord tx;
    {
        std::lock_guard tx_lock(tx_mutex_);
        if (redo_stack_.empty()) {
            return false;
        }
        if (active_tx_.has_value()) {
            return io::make_error("Cannot redo while a transaction is active");
        }
        tx = std::move(redo_stack_.back());
        redo_stack_.pop_back();
        redo_count_.store(redo_stack_.size(), std::memory_order_release);
    }

    // Two-phase atomic Redo: preload ALL referenced chunks as shared_ptr (LRU eviction-safe)
    std::vector<std::pair<ChunkPos, std::shared_ptr<ChunkData>>> loaded;
    loaded.reserve(tx.after.size());
    for (const auto& [cpos, after_snap] : tx.after) {
        (void)after_snap;
        auto chunk_res = get_chunk_shared(cpos);
        if (!chunk_res || !chunk_res.value()) {
            std::lock_guard tx_lock(tx_mutex_);
            redo_stack_.push_back(std::move(tx));
            redo_count_.store(redo_stack_.size(), std::memory_order_release);
            return io::make_error("Failed loading chunk (" + std::to_string(cpos.x) + ", " +
                                  std::to_string(cpos.z) + ") during redo — no chunks were modified");
        }
        loaded.emplace_back(cpos, std::move(chunk_res.value()));
    }

    std::vector<ChunkPos> touched_chunks;
    touched_chunks.reserve(loaded.size());
    {
        std::unique_lock lock(cache_mutex_);
        for (auto& [cpos, chunk_ptr] : loaded) {
            auto it = chunks_.find(cpos);
            if (it != chunks_.end() && it->second.chunk) {
                if (chunk_ptr == it->second.chunk) {
                    chunk_ptr.reset();
                }
                cow_ensure_unique(it->second.chunk);
                apply_snapshot(*it->second.chunk, tx.after.at(cpos));
                it->second.chunk->dirty = true;
                ++it->second.chunk->edit_revision;
                it->second.chunk->border_dirty_mask =
                    kChunkBorderWest | kChunkBorderEast | kChunkBorderNorth | kChunkBorderSouth;
                touch_lru_locked(cpos);
                update_cached_bytes_locked(it->second);
            } else {
                cow_ensure_unique(chunk_ptr);
                apply_snapshot(*chunk_ptr, tx.after.at(cpos));
                chunk_ptr->dirty = true;
                ++chunk_ptr->edit_revision;
                chunk_ptr->border_dirty_mask =
                    kChunkBorderWest | kChunkBorderEast | kChunkBorderNorth | kChunkBorderSouth;
                ensure_chunk_cached_locked(cpos, chunk_ptr);
            }
            touched_chunks.push_back(cpos);
        }
    }

    {
        std::lock_guard tx_lock(tx_mutex_);
        last_undo_redo_chunks_ = std::move(touched_chunks);
        undo_stack_.push_back(std::move(tx));
        trim_undo_stack_to_budget_locked();
    }
    edit_revision_.fetch_add(1, std::memory_order_release);
    return true;
}

void WorldSession::collect_neighbor_light_invalidations(
    const std::map<RegionPos, std::vector<ChunkPos>>& dirty_by_region,
    std::map<RegionPos, std::vector<std::shared_ptr<ChunkData>>>& neighbors_by_region) {
    if (!options_.invalidate_neighbor_lighting_on_save) {
        return;
    }

    std::set<ChunkPos> dirty_set;
    std::set<ChunkPos> candidate_neighbors;
    {
        std::shared_lock lock(cache_mutex_);
        for (const auto& [rpos, clist] : dirty_by_region) {
            (void)rpos;
            for (const ChunkPos cpos : clist) {
                dirty_set.insert(cpos);
                auto it = chunks_.find(cpos);
                if (it == chunks_.end() || !it->second.chunk) {
                    continue;
                }
                const std::uint8_t mask = it->second.chunk->border_dirty_mask;
                if ((mask & kChunkBorderWest) != 0U)  candidate_neighbors.insert(ChunkPos{cpos.x - 1, cpos.z});
                if ((mask & kChunkBorderEast) != 0U)  candidate_neighbors.insert(ChunkPos{cpos.x + 1, cpos.z});
                if ((mask & kChunkBorderNorth) != 0U) candidate_neighbors.insert(ChunkPos{cpos.x, cpos.z - 1});
                if ((mask & kChunkBorderSouth) != 0U) candidate_neighbors.insert(ChunkPos{cpos.x, cpos.z + 1});
            }
        }
    }

    for (const ChunkPos npos : candidate_neighbors) {
        if (dirty_set.contains(npos)) {
            continue;
        }
        auto nres = get_chunk_shared(npos);
        if (!nres || !nres.value()) {
            continue;
        }
        auto& nchunk = nres.value();
        if (nchunk->read_only_warning || (!options_.allow_proto_chunk_edits && nchunk->is_proto_chunk())) {
            continue;
        }
        const RegionPos nrpos{chunk_to_region(npos.x), chunk_to_region(npos.z)};
        neighbors_by_region[nrpos].push_back(nchunk);
    }
}

io::Result<SaveStats> WorldSession::save_dirty_chunks(bool allow_overwrite_in_safe_mode) {
    if (options_.read_only) {
        return io::make_error("Cannot save world opened in read-only mode");
    }
    if (options_.safe_copy_mode && !allow_overwrite_in_safe_mode) {
        return io::make_error(
            "Safe copy mode protects the original world; save to a world copy or confirm direct overwrite");
    }
    if (has_active_transaction()) {
        return io::make_error("Cannot save while a transaction is still open");
    }

    std::optional<SessionLock> temp_lock;
    std::optional<SessionLock> temp_sibling_lock;
    if (session_lock_.has_value()) {
        auto lock_ok = session_lock_->verify_still_owned();
        if (!lock_ok) {
            return lock_ok.error();
        }
        if (sibling_session_lock_.has_value()) {
            auto slock_ok = sibling_session_lock_->verify_still_owned();
            if (!slock_ok) {
                return slock_ok.error();
            }
        } else if (auto sib = detect_sibling_lock_root(world_dir_, dimension_.root_dir)) {
            auto slock = SessionLock::acquire(*sib);
            if (!slock) {
                return slock.error();
            }
            temp_sibling_lock = std::move(slock.value());
        }
    } else {
        // Always acquire session.lock before writing to the original world directory,
        // even if the session was initially opened in safe_copy_mode and later toggled.
        auto lock = SessionLock::acquire(world_dir_);
        if (!lock) {
            return lock.error();
        }
        temp_lock = std::move(lock.value());
        if (auto sib = detect_sibling_lock_root(world_dir_, dimension_.root_dir)) {
            auto slock = SessionLock::acquire(*sib);
            if (!slock) {
                return slock.error();
            }
            temp_sibling_lock = std::move(slock.value());
        }
    }

    std::map<RegionPos, std::vector<ChunkPos>> dirty_by_region;
    std::map<ChunkPos, std::pair<std::shared_ptr<ChunkData>, std::uint64_t>> dirty_chunks_snap;
    {
        std::shared_lock lock(cache_mutex_);
        for (const auto& [cpos, entry] : chunks_) {
            if (entry.chunk && entry.chunk->dirty) {
                const RegionPos rpos{chunk_to_region(cpos.x), chunk_to_region(cpos.z)};
                dirty_by_region[rpos].push_back(cpos);
                dirty_chunks_snap.emplace(cpos, std::make_pair(entry.chunk, entry.chunk->edit_revision));
            }
        }
    }

    std::map<RegionPos, std::vector<std::shared_ptr<ChunkData>>> light_neighbors_by_region;
    collect_neighbor_light_invalidations(dirty_by_region, light_neighbors_by_region);

    std::set<RegionPos> affected_regions;
    for (const auto& [rpos, _] : dirty_by_region) affected_regions.insert(rpos);
    for (const auto& [rpos, _] : light_neighbors_by_region) affected_regions.insert(rpos);

    auto create_atomic_backup_file = [&](const std::filesystem::path& src_file,
                                         bool& created_flag) -> io::Result<bool> {
        created_flag = false;
        std::error_code bec;
        if (!std::filesystem::is_regular_file(src_file, bec) || bec) {
            return true;
        }
        auto bak = src_file;
        bak += ".mmep.bak";
        const bool bak_exists = std::filesystem::is_regular_file(bak, bec) && !bec;
        if (options_.reuse_existing_region_backup && bak_exists) {
            return true;
        }
        auto bak_tmp = bak;
        bak_tmp += ".tmp";
        auto cl = io::clone_or_link_file(src_file, bak_tmp, false);
        if (!cl) {
            std::filesystem::remove(bak_tmp, bec);
            return io::make_error("Failed creating atomic region backup: " + cl.error().message);
        }
        std::filesystem::rename(bak_tmp, bak, bec);
        if (bec) {
            std::error_code rm_ec;
            std::filesystem::remove(bak_tmp, rm_ec);
            return io::make_error("Failed finalizing atomic region backup: " + bec.message());
        }
        created_flag = true;
        return true;
    };

    SaveStats stats;
    for (const RegionPos rpos : affected_regions) {
        const auto rpath = region_file_path(dimension_.region_dir, rpos);

        // One-time atomic region backup before first overwrite (also backs up matching .mcc and poi/.mca)
        if (options_.create_region_backup_on_save && !backed_up_regions_.contains(rpos)) {
            bool created = false;
            if (auto br = create_atomic_backup_file(rpath, created); !br) {
                return br.error();
            }
            if (created) {
                ++stats.backups_created;
            }
            // Also back up POI region file if it will be invalidated
            const auto poi_path = region_file_path(dimension_.poi_dir, rpos);
            bool poi_created = false;
            (void)create_atomic_backup_file(poi_path, poi_created);
            backed_up_regions_.insert(rpos);
        }

        // Back up external .mcc chunk files independently of backed_up_regions_ so newly edited
        // oversized chunks in an already-backed-up region still get their own .mmep.bak!
        if (options_.create_region_backup_on_save) {
            if (const auto dit_bak = dirty_by_region.find(rpos); dit_bak != dirty_by_region.end()) {
                for (ChunkPos cpos : dit_bak->second) {
                    if (backed_up_mcc_chunks_.contains(cpos)) {
                        continue;
                    }
                    const auto mcc_path = dimension_.region_dir /
                        ("c." + std::to_string(cpos.x) + "." + std::to_string(cpos.z) + ".mcc");
                    bool mcc_created = false;
                    (void)create_atomic_backup_file(mcc_path, mcc_created);
                    backed_up_mcc_chunks_.insert(cpos);
                }
            }
        }

        std::map<RegionChunkKey, std::optional<RawChunkPayload>> updates;
        const auto dit = dirty_by_region.find(rpos);
        if (dit != dirty_by_region.end()) {
            for (ChunkPos cpos : dit->second) {
                const ChunkData& chunk = *dirty_chunks_snap.at(cpos).first;
                auto nbt_res = encode_chunk_nbt(
                    chunk, block_interner_, biome_interner_, &legacy_fml_block_ids_);
                if (!nbt_res) {
                    return nbt_res.error();
                }
                auto wire_res = nbt::serialize_nbt(nbt_res.value());
                if (!wire_res) {
                    return wire_res.error();
                }

                RawChunkPayload payload;
                payload.compression_id = chunk.source_compression_id;
                payload.timestamp = 0;
                payload.uncompressed_nbt = std::move(wire_res.value());
                updates[{chunk_local_in_region(cpos.x), chunk_local_in_region(cpos.z)}] = std::move(payload);
            }
        }

        const auto nit = light_neighbors_by_region.find(rpos);
        if (nit != light_neighbors_by_region.end()) {
            for (const auto& nchunk : nit->second) {
                auto nbt_res = encode_chunk_nbt(
                    *nchunk, block_interner_, biome_interner_, &legacy_fml_block_ids_, true);
                if (!nbt_res) {
                    return nbt_res.error();
                }
                auto wire_res = nbt::serialize_nbt(nbt_res.value());
                if (!wire_res) {
                    return wire_res.error();
                }
                RawChunkPayload payload;
                payload.compression_id = nchunk->source_compression_id;
                payload.timestamp = 0;
                payload.uncompressed_nbt = std::move(wire_res.value());
                updates[{chunk_local_in_region(nchunk->pos.x), chunk_local_in_region(nchunk->pos.z)}] =
                    std::move(payload);
                ++stats.neighbor_lighting_chunks_invalidated;
            }
        }

        auto wr = write_region_chunks_atomic(rpath, rpos, updates);
        if (!wr) {
            return wr.error();
        }
        ++stats.regions_written;
        if (dit != dirty_by_region.end()) {
            stats.chunks_written += dit->second.size();
            {
                std::unique_lock lock(cache_mutex_);
                for (ChunkPos cpos : dit->second) {
                    const std::uint64_t saved_rev = dirty_chunks_snap.at(cpos).second;
                    if (auto it = chunks_.find(cpos); it != chunks_.end() && it->second.chunk) {
                        // Only clear dirty flags if no newer edit occurred while writing .mca to disk.
                        if (it->second.chunk->edit_revision == saved_rev) {
                            cow_ensure_unique(it->second.chunk);
                            it->second.chunk->dirty = false;
                            it->second.chunk->border_dirty_mask = 0;
                            sync_dirty_tracking_locked(it->second);
                        }
                    }
                }
            }
            const auto poi_path = region_file_path(dimension_.poi_dir, rpos);
            auto poi_res = invalidate_poi_region(poi_path, rpos, dit->second);
            if (poi_res && poi_res.value()) {
                ++stats.poi_regions_invalidated;
            }
        }
    }

    {
        std::unique_lock lock(cache_mutex_);
        evict_lru_if_needed_locked();
    }
    return stats;
}

io::Result<SaveStats> WorldSession::save_as_world_copy(
    const std::filesystem::path& dest_world_dir,
    std::optional<WorldCopyMode> mode_override) {
    if (has_active_transaction()) {
        return io::make_error("Cannot save a world copy while a transaction is still open");
    }
    if (dest_world_dir.empty()) {
        return io::make_error("Destination world copy path is empty");
    }

    std::error_code ec;
    const auto src_norm = std::filesystem::weakly_canonical(world_dir_, ec);
    const auto dst_norm = std::filesystem::weakly_canonical(dest_world_dir, ec);
    auto is_strictly_inside_or_same = [](const std::filesystem::path& child,
                                         const std::filesystem::path& parent) -> bool {
        if (child.empty() || parent.empty()) {
            return false;
        }
        std::error_code rec;
        const auto rel = std::filesystem::relative(child, parent, rec);
        if (rec || rel.empty() || rel.is_absolute()) {
            return false;
        }
        if (rel == ".") {
            return true;
        }
        const auto first = io::path_to_utf8(*rel.begin());
        return first != "..";
    };
    if (!src_norm.empty() && !dst_norm.empty()) {
        if (src_norm == dst_norm) {
            return io::make_error("Destination world copy path must differ from source world directory");
        }
        if (is_strictly_inside_or_same(dst_norm, src_norm)) {
            return io::make_error("Destination world copy path cannot be inside the source world directory");
        }
    }

    std::filesystem::create_directories(dest_world_dir, ec);
    if (ec) {
        return io::make_error("Failed creating destination world directory: " + ec.message());
    }

    const WorldCopyMode copy_mode = mode_override.value_or(options_.world_copy_mode);
    SaveStats stats;

    // Clone source tree safely (skip session.lock and backup files).
    // ReflinkOrCopy uses true CoW reflinks (FICLONE on Btrfs/XFS, 0 SSD bytes & isolated from Minecraft's
    // in-place RandomAccessFile writes) and falls back to an independent copy on ext4/NTFS.
    // HardlinkOrReflink is only used when explicitly requested for archive-only copies.
    auto clone_tree = [&](const std::filesystem::path& src_root,
                          const std::filesystem::path& dst_root) -> io::Result<bool> {
        std::error_code tec;
        std::filesystem::create_directories(dst_root, tec);
        if (tec) {
            return io::make_error("Failed creating directory in world copy: " + tec.message());
        }
        for (auto it = std::filesystem::recursive_directory_iterator(
                 src_root, std::filesystem::directory_options::skip_permission_denied, tec);
             !tec && it != std::filesystem::recursive_directory_iterator();
             it.increment(tec)) {
            const auto rel_path = std::filesystem::relative(it->path(), src_root, tec);
            if (tec || rel_path.empty()) {
                continue;
            }
            const std::string fname = io::path_to_utf8(it->path().filename());
            if (fname == "session.lock" || fname.ends_with(".mmep.bak")) {
                continue;
            }

            const auto dst_path = dst_root / rel_path;
            if (it->is_directory(tec)) {
                std::filesystem::create_directories(dst_path, tec);
                if (tec) {
                    return io::make_error("Failed creating directory in world copy: " + tec.message());
                }
            } else if (it->is_regular_file(tec)) {
                if (copy_mode == WorldCopyMode::ReflinkOrCopy ||
                    copy_mode == WorldCopyMode::HardlinkOrReflink) {
                    const bool allow_hardlink = (copy_mode == WorldCopyMode::HardlinkOrReflink);
                    bool zero_copy = false;
                    auto cl = io::clone_or_link_file(it->path(), dst_path, allow_hardlink, &zero_copy);
                    if (!cl) {
                        return cl.error();
                    }
                    if (zero_copy) {
                        ++stats.zero_copy_files_linked;
                    }
                } else {
                    std::filesystem::create_directories(dst_path.parent_path(), tec);
                    std::filesystem::copy_file(
                        it->path(), dst_path, std::filesystem::copy_options::overwrite_existing, tec);
                    if (tec) {
                        return io::make_error("Failed copying file '" + fname + "': " + tec.message());
                    }
                    const auto fsz = std::filesystem::file_size(dst_path, tec);
                    if (!tec) {
                        io::add_session_bytes_written(fsz);
                    }
                }
            }
        }
        return true;
    };

    if (auto main_copy = clone_tree(world_dir_, dest_world_dir); !main_copy) {
        return main_copy.error();
    }

    // Compute destination dimension region & poi paths without EVER escaping dest_world_dir.
    // Paper/Spigot/Bukkit store Nether/End in sibling folders (../<world>_nether/DIM-1),
    // so relative(dimension_.root_dir, world_dir_) starts with ".." and MUST NOT be joined onto dest_world_dir!
    const auto src_dim_norm = std::filesystem::weakly_canonical(dimension_.root_dir, ec);
    const auto src_region_norm = std::filesystem::weakly_canonical(dimension_.region_dir, ec);
    const auto dst_root_norm = std::filesystem::weakly_canonical(dest_world_dir, ec);

    std::filesystem::path dest_dim_root;
    bool copied_external_dim = false;
    if (!src_dim_norm.empty() && !src_norm.empty() && is_strictly_inside_or_same(src_dim_norm, src_norm)) {
        const auto rel_dim = std::filesystem::relative(src_dim_norm, src_norm, ec);
        dest_dim_root = (!ec && !rel_dim.empty() && rel_dim != ".")
            ? (dest_world_dir / rel_dim)
            : dest_world_dir;
    } else {
        // Sibling / external dimension: fold cleanly inside dest_world_dir as a self-contained world copy.
        if (dimension_.id == "minecraft:the_nether") {
            dest_dim_root = dest_world_dir / "DIM-1";
        } else if (dimension_.id == "minecraft:the_end") {
            dest_dim_root = dest_world_dir / "DIM1";
        } else {
            auto sanitize_part = [](std::string_view sv) {
                std::string out;
                out.reserve(sv.size());
                for (char ch : sv) {
                    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                                    (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
                    out.push_back(ok ? ch : '_');
                }
                return out.empty() ? std::string("custom") : out;
            };
            const auto colon = dimension_.id.find(':');
            const std::string ns = (colon != std::string::npos)
                ? sanitize_part(std::string_view(dimension_.id).substr(0, colon))
                : std::string("minecraft");
            const std::string nm = (colon != std::string::npos)
                ? sanitize_part(std::string_view(dimension_.id).substr(colon + 1))
                : sanitize_part(dimension_.id);
            dest_dim_root = dest_world_dir / "dimensions" / ns / nm;
        }
        copied_external_dim = true;
    }

    const auto dest_dim_norm = std::filesystem::weakly_canonical(dest_dim_root, ec);
    const auto dest_region_dir = dest_dim_root / "region";
    const auto dest_poi_dir = dest_dim_root / "poi";
    const auto dest_region_norm = std::filesystem::weakly_canonical(dest_region_dir, ec);

    if (!is_strictly_inside_or_same(dest_dim_norm, dst_root_norm) ||
        (!src_dim_norm.empty() && dest_dim_norm == src_dim_norm) ||
        (!src_region_norm.empty() && dest_region_norm == src_region_norm)) {
        return io::make_error(
            "Safety abort: world copy destination dimension path escapes copy directory or aliases source dimension");
    }

    if (copied_external_dim) {
        if (auto dim_copy = clone_tree(dimension_.root_dir, dest_dim_root); !dim_copy) {
            return dim_copy.error();
        }
    }

    std::filesystem::create_directories(dest_region_dir, ec);
    if (ec) {
        return io::make_error("Failed creating region directory in world copy: " + ec.message());
    }

    std::map<RegionPos, std::vector<ChunkPos>> dirty_by_region;
    std::map<ChunkPos, std::pair<std::shared_ptr<ChunkData>, std::uint64_t>> dirty_chunks_snap;
    {
        std::shared_lock lock(cache_mutex_);
        for (const auto& [cpos, entry] : chunks_) {
            if (entry.chunk && entry.chunk->dirty) {
                const RegionPos rpos{chunk_to_region(cpos.x), chunk_to_region(cpos.z)};
                dirty_by_region[rpos].push_back(cpos);
                dirty_chunks_snap.emplace(cpos, std::make_pair(entry.chunk, entry.chunk->edit_revision));
            }
        }
    }

    std::map<RegionPos, std::vector<std::shared_ptr<ChunkData>>> light_neighbors_by_region;
    collect_neighbor_light_invalidations(dirty_by_region, light_neighbors_by_region);

    std::set<RegionPos> affected_regions;
    for (const auto& [rpos, _] : dirty_by_region) affected_regions.insert(rpos);
    for (const auto& [rpos, _] : light_neighbors_by_region) affected_regions.insert(rpos);

    for (const RegionPos rpos : affected_regions) {
        const auto rpath = region_file_path(dest_region_dir, rpos);
        std::map<RegionChunkKey, std::optional<RawChunkPayload>> updates;

        const auto dit = dirty_by_region.find(rpos);
        if (dit != dirty_by_region.end()) {
            for (ChunkPos cpos : dit->second) {
                const ChunkData& chunk = *dirty_chunks_snap.at(cpos).first;
                auto nbt_res = encode_chunk_nbt(
                    chunk, block_interner_, biome_interner_, &legacy_fml_block_ids_);
                if (!nbt_res) {
                    return nbt_res.error();
                }
                auto wire_res = nbt::serialize_nbt(nbt_res.value());
                if (!wire_res) {
                    return wire_res.error();
                }

                RawChunkPayload payload;
                payload.compression_id = chunk.source_compression_id;
                payload.timestamp = 0;
                payload.uncompressed_nbt = std::move(wire_res.value());
                updates[{chunk_local_in_region(cpos.x), chunk_local_in_region(cpos.z)}] = std::move(payload);
            }
        }

        const auto nit = light_neighbors_by_region.find(rpos);
        if (nit != light_neighbors_by_region.end()) {
            for (const auto& nchunk : nit->second) {
                auto nbt_res = encode_chunk_nbt(
                    *nchunk, block_interner_, biome_interner_, &legacy_fml_block_ids_, true);
                if (!nbt_res) {
                    return nbt_res.error();
                }
                auto wire_res = nbt::serialize_nbt(nbt_res.value());
                if (!wire_res) {
                    return wire_res.error();
                }
                RawChunkPayload payload;
                payload.compression_id = nchunk->source_compression_id;
                payload.timestamp = 0;
                payload.uncompressed_nbt = std::move(wire_res.value());
                updates[{chunk_local_in_region(nchunk->pos.x), chunk_local_in_region(nchunk->pos.z)}] =
                    std::move(payload);
                ++stats.neighbor_lighting_chunks_invalidated;
            }
        }

        auto wr = write_region_chunks_atomic(rpath, rpos, updates);
        if (!wr) {
            return wr.error();
        }
        ++stats.regions_written;
        if (dit != dirty_by_region.end()) {
            stats.chunks_written += dit->second.size();
            const auto poi_path = region_file_path(dest_poi_dir, rpos);
            auto poi_res = invalidate_poi_region(poi_path, rpos, dit->second);
            if (poi_res && poi_res.value()) {
                ++stats.poi_regions_invalidated;
            }
        }
    }

    return stats;
}

namespace {

io::Result<bool> write_file_atomic_bytes(
    const std::filesystem::path& target,
    std::span<const std::uint8_t> bytes) {
    return io::write_file_atomic_durable(target, bytes);
}

std::filesystem::path autosave_chunk_file(
    const std::filesystem::path& snapshot_dir,
    ChunkPos cpos) {
    return snapshot_dir / "chunks" /
           ("c." + std::to_string(cpos.x) + "." + std::to_string(cpos.z) + ".nbt");
}

} // namespace

io::Result<std::optional<AutosaveSnapshotInfo>> inspect_autosave_snapshot(
    const std::filesystem::path& snapshot_dir) {
    const std::filesystem::path manifest_path = snapshot_dir / "manifest.nbt";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(manifest_path, ec) || ec) {
        return std::optional<AutosaveSnapshotInfo>{std::nullopt};
    }

    auto parsed = nbt::read_nbt_file(manifest_path);
    if (!parsed) {
        return parsed.error();
    }
    const auto* root = parsed.value().tag.as_compound();
    if (root == nullptr) {
        return io::make_error("Autosave manifest root is not a compound tag");
    }

    AutosaveSnapshotInfo info{};
    if (const auto* s = root->get_string("dimension_id")) {
        info.dimension_id = *s;
    }
    if (const auto v = root->get_long("saved_at_unix")) {
        info.saved_at_unix = *v;
    }

    const nbt::IntArray* xs = nullptr;
    const nbt::IntArray* zs = nullptr;
    if (const auto* x_tag = root->get("chunk_x")) {
        xs = x_tag->as_int_array();
    }
    if (const auto* z_tag = root->get("chunk_z")) {
        zs = z_tag->as_int_array();
    }
    if (xs != nullptr && zs != nullptr && xs->size() == zs->size()) {
        info.chunks.reserve(xs->size());
        for (std::size_t i = 0; i < xs->size(); ++i) {
            info.chunks.push_back(ChunkPos{(*xs)[i], (*zs)[i]});
        }
    }

    if (info.chunks.empty()) {
        return std::optional<AutosaveSnapshotInfo>{std::nullopt};
    }
    return std::optional<AutosaveSnapshotInfo>{std::move(info)};
}

void clear_autosave_snapshot(const std::filesystem::path& snapshot_dir) noexcept {
    std::error_code ec;
    std::filesystem::remove_all(snapshot_dir, ec);
}

io::Result<std::size_t> WorldSession::write_autosave_snapshot(
    const std::filesystem::path& snapshot_dir,
    const std::filesystem::path& prev_snapshot_dir) {
    if (options_.read_only) {
        return io::make_error("Cannot write autosave snapshot in read-only mode");
    }
    if (has_active_transaction()) {
        return io::make_error("Cannot write autosave snapshot while a transaction is active");
    }

    std::vector<std::pair<ChunkPos, std::shared_ptr<ChunkData>>> dirty_list;
    {
        std::shared_lock lock(cache_mutex_);
        for (const auto& [cpos, entry] : chunks_) {
            if (entry.chunk && entry.chunk->dirty) {
                dirty_list.emplace_back(cpos, entry.chunk);
            }
        }
    }
    if (dirty_list.empty()) {
        clear_autosave_snapshot(snapshot_dir);
        return std::size_t{0};
    }

    // Load previous chunk edit revisions for incremental zero-write-amplification autosave
    std::filesystem::path ref_dir = prev_snapshot_dir.empty() ? snapshot_dir : prev_snapshot_dir;
    std::map<ChunkPos, std::int64_t> prev_revisions;
    if (options_.incremental_autosave && !ref_dir.empty()) {
        std::error_code ec;
        const auto prev_manifest = ref_dir / "manifest.nbt";
        if (std::filesystem::is_regular_file(prev_manifest, ec) && !ec) {
            if (auto parsed = nbt::read_nbt_file(prev_manifest)) {
                if (const auto* root = parsed.value().tag.as_compound()) {
                    const auto* prev_dim = root->get_string("dimension_id");
                    const auto prev_token = root->get_long("session_token");
                    if (prev_dim != nullptr && *prev_dim == dimension_.id &&
                        prev_token.has_value() && *prev_token == autosave_session_token_) {
                        const auto* xs = root->get("chunk_x") ? root->get("chunk_x")->as_int_array() : nullptr;
                        const auto* zs = root->get("chunk_z") ? root->get("chunk_z")->as_int_array() : nullptr;
                        const auto* revs = root->get("chunk_rev") ? root->get("chunk_rev")->as_long_array() : nullptr;
                        if (xs && zs && revs && xs->size() == zs->size() && xs->size() == revs->size()) {
                            for (std::size_t i = 0; i < xs->size(); ++i) {
                                prev_revisions[ChunkPos{(*xs)[i], (*zs)[i]}] = (*revs)[i];
                            }
                        }
                    }
                }
            }
        }
    }

    nbt::WriteOptions w_opts{};
    w_opts.compression = nbt::CompressionKind::Zlib;
    w_opts.compression_level = 3; // Быстрое сжатие для незаметного автосохранения

    std::vector<std::int32_t> xs;
    std::vector<std::int32_t> zs;
    nbt::LongArray revs;
    nbt::ByteArray comps;
    xs.reserve(dirty_list.size());
    zs.reserve(dirty_list.size());
    revs.reserve(dirty_list.size());
    comps.reserve(dirty_list.size());

    std::set<std::string> active_chunk_filenames;
    for (const auto& [cpos, chunk_ptr] : dirty_list) {
        const ChunkData& chunk = *chunk_ptr;
        const std::int64_t cur_rev = static_cast<std::int64_t>(chunk.edit_revision);
        const auto dst_file = autosave_chunk_file(snapshot_dir, cpos);
        active_chunk_filenames.insert(io::path_to_utf8(dst_file.filename()));

        bool reused = false;
        if (options_.incremental_autosave && cur_rev > 0) {
            auto pit = prev_revisions.find(cpos);
            if (pit != prev_revisions.end() && pit->second == cur_rev) {
                const auto src_file = autosave_chunk_file(ref_dir, cpos);
                std::error_code ec;
                if (std::filesystem::is_regular_file(src_file, ec) && !ec) {
                    if (src_file == dst_file) {
                        reused = true;
                    } else if (io::clone_or_link_file(src_file, dst_file, true).ok()) {
                        reused = true;
                    }
                }
            }
        }

        if (!reused) {
            auto nbt_res = encode_chunk_nbt(
                chunk, block_interner_, biome_interner_, &legacy_fml_block_ids_);
            if (!nbt_res) {
                return nbt_res.error();
            }
            auto wire = nbt::serialize_nbt(nbt_res.value(), w_opts);
            if (!wire) {
                return wire.error();
            }
            auto wr = write_file_atomic_bytes(dst_file, wire.value());
            if (!wr) {
                return wr.error();
            }
        }

        xs.push_back(cpos.x);
        zs.push_back(cpos.z);
        revs.push_back(cur_rev);
        comps.push_back(static_cast<std::int8_t>(chunk.source_compression_id));
    }

    const std::int64_t now_unix = std::chrono::duration_cast<std::chrono::seconds>(
                                      std::chrono::system_clock::now().time_since_epoch())
                                      .count();

    nbt::NbtCompound manifest_compound;
    manifest_compound.set("format_version", nbt::NbtTag(std::int32_t{2}));
    manifest_compound.set("dimension_id", nbt::NbtTag(dimension_.id));
    manifest_compound.set("session_token", nbt::NbtTag(autosave_session_token_));
    manifest_compound.set("saved_at_unix", nbt::NbtTag(now_unix));
    manifest_compound.set("chunk_x", nbt::NbtTag(std::move(xs)));
    manifest_compound.set("chunk_z", nbt::NbtTag(std::move(zs)));
    manifest_compound.set("chunk_rev", nbt::NbtTag(std::move(revs)));
    manifest_compound.set("chunk_comp", nbt::NbtTag(std::move(comps)));

    nbt::NamedTag manifest_root{"MMEPAutosave", nbt::NbtTag(std::move(manifest_compound))};
    auto m_wire = nbt::serialize_nbt(manifest_root, w_opts);
    if (!m_wire) {
        return m_wire.error();
    }
    auto m_wr = write_file_atomic_bytes(snapshot_dir / "manifest.nbt", m_wire.value());
    if (!m_wr) {
        return m_wr.error();
    }

    // Prune stale chunk files ONLY AFTER the new manifest.nbt has been atomically committed.
    {
        std::error_code ec;
        const auto chunks_dir = snapshot_dir / "chunks";
        if (std::filesystem::is_directory(chunks_dir, ec) && !ec) {
            for (const auto& entry : std::filesystem::directory_iterator(chunks_dir, ec)) {
                if (ec) break;
                if (entry.is_regular_file(ec) && !active_chunk_filenames.contains(io::path_to_utf8(entry.path().filename()))) {
                    std::filesystem::remove(entry.path(), ec);
                }
            }
        }
    }

    return dirty_list.size();
}

io::Result<std::size_t> WorldSession::restore_autosave_snapshot(
    const std::filesystem::path& snapshot_dir) {
    if (options_.read_only) {
        return io::make_error("Cannot restore autosave snapshot into read-only session");
    }
    if (has_active_transaction()) {
        return io::make_error("Cannot restore autosave snapshot while a transaction is active");
    }

    auto info_res = inspect_autosave_snapshot(snapshot_dir);
    if (!info_res) {
        return info_res.error();
    }
    if (!info_res.value().has_value()) {
        return std::size_t{0};
    }
    const auto& info = *info_res.value();
    if (!info.dimension_id.empty() && info.dimension_id != dimension_.id) {
        return io::make_error(
            "Autosave dimension mismatch: snapshot is for '" + info.dimension_id +
            "', active dimension is '" + dimension_.id + "'");
    }

    std::map<ChunkPos, std::uint8_t> saved_comp_ids;
    if (auto mp = nbt::read_nbt_file(snapshot_dir / "manifest.nbt")) {
        if (const auto* mroot = mp.value().tag.as_compound()) {
            const auto* mxs = mroot->get("chunk_x") ? mroot->get("chunk_x")->as_int_array() : nullptr;
            const auto* mzs = mroot->get("chunk_z") ? mroot->get("chunk_z")->as_int_array() : nullptr;
            const auto* mcs = mroot->get("chunk_comp") ? mroot->get("chunk_comp")->as_byte_array() : nullptr;
            if (mxs && mzs && mcs && mxs->size() == mzs->size() && mxs->size() == mcs->size()) {
                for (std::size_t i = 0; i < mxs->size(); ++i) {
                    saved_comp_ids[ChunkPos{(*mxs)[i], (*mzs)[i]}] = static_cast<std::uint8_t>((*mcs)[i]);
                }
            }
        }
    }

    // Two-phase atomic restore: decode ALL snapshot chunks before mutating cache_ or clearing Undo!
    std::vector<std::pair<ChunkPos, std::shared_ptr<ChunkData>>> decoded_chunks;
    decoded_chunks.reserve(info.chunks.size());
    for (const ChunkPos cpos : info.chunks) {
        const auto cpath = autosave_chunk_file(snapshot_dir, cpos);
        auto parsed = nbt::read_nbt_file(cpath);
        if (!parsed) {
            return io::make_error("Failed reading autosave chunk: " + parsed.error().message);
        }
        std::uint8_t comp_id = 2;
        if (auto cit = saved_comp_ids.find(cpos); cit != saved_comp_ids.end() && cit->second != 0) {
            comp_id = cit->second;
        }
        auto decoded = decode_chunk_nbt(
            parsed.value(), block_interner_, biome_interner_, comp_id, &legacy_fml_block_ids_);
        if (!decoded) {
            return io::make_error("Failed decoding autosave chunk: " + decoded.error().message);
        }

        auto chunk_ptr = std::make_shared<ChunkData>(std::move(decoded.value()));
        chunk_ptr->pos = cpos;
        chunk_ptr->dirty = true;
        chunk_ptr->border_dirty_mask =
            kChunkBorderWest | kChunkBorderEast | kChunkBorderNorth | kChunkBorderSouth;
        load_chunk_entities_if_missing(*chunk_ptr, RegionPos{chunk_to_region(cpos.x), chunk_to_region(cpos.z)});
        decoded_chunks.emplace_back(cpos, std::move(chunk_ptr));
    }

    {
        std::unique_lock lock(cache_mutex_);
        for (const auto& [cpos, chunk_ptr] : decoded_chunks) {
            ensure_chunk_cached_locked(cpos, chunk_ptr);
        }
    }
    const std::size_t restored = decoded_chunks.size();

    {
        std::lock_guard tx_lock(tx_mutex_);
        undo_stack_.clear();
        redo_stack_.clear();
        undo_count_.store(0, std::memory_order_release);
        redo_count_.store(0, std::memory_order_release);
    }
    if (restored > 0) {
        edit_revision_.fetch_add(1, std::memory_order_release);
    }
    return restored;
}

} // namespace mmep::world
