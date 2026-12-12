// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/world/world_session.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"

#include <algorithm>
#include <set>
#include <utility>

namespace mmep::world {
namespace {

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

std::vector<DimensionInfo> discover_dimensions(const std::filesystem::path& world_dir) {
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

    // 1. Modern 26.1+ & modded dimensions: dimensions/<namespace>/<name>/region
    const auto dims_root = world_dir / "dimensions";
    if (std::filesystem::is_directory(dims_root, ec) && !ec) {
        for (const auto& ns_entry : std::filesystem::directory_iterator(dims_root, ec)) {
            if (!ns_entry.is_directory()) {
                continue;
            }
            const std::string ns = ns_entry.path().filename().string();
            for (const auto& dim_entry : std::filesystem::directory_iterator(ns_entry.path(), ec)) {
                if (!dim_entry.is_directory()) {
                    continue;
                }
                const std::string dim_name = dim_entry.path().filename().string();
                add_if_valid(ns + ":" + dim_name, dim_entry.path());
            }
        }
    }

    // 2. Classic 1.18 - 1.21.11 layout
    add_if_valid("minecraft:overworld", world_dir);
    add_if_valid("minecraft:the_nether", world_dir / "DIM-1");
    add_if_valid("minecraft:the_end", world_dir / "DIM1");

    std::sort(result.begin(), result.end(), [](const DimensionInfo& a, const DimensionInfo& b) {
        if (a.id == "minecraft:overworld") return true;
        if (b.id == "minecraft:overworld") return false;
        return a.id < b.id;
    });
    return result;
}

WorldSession::~WorldSession() = default;

io::Result<std::unique_ptr<WorldSession>> WorldSession::open(
    const std::filesystem::path& world_dir,
    std::string_view dimension_id,
    const WorldSessionOptions& options) {
    std::error_code ec;
    if (!std::filesystem::is_directory(world_dir, ec) || ec) {
        return io::make_error("World directory does not exist: " + world_dir.string());
    }

    const auto dims = discover_dimensions(world_dir);
    std::optional<DimensionInfo> chosen;
    for (const auto& d : dims) {
        if (d.id == dimension_id) {
            chosen = d;
            break;
        }
    }
    if (!chosen.has_value()) {
        return io::make_error(
            "Dimension '" + std::string(dimension_id) + "' not found in " + world_dir.string());
    }

    std::unique_ptr<WorldSession> session(new WorldSession());
    session->world_dir_ = world_dir;
    session->dimension_ = std::move(*chosen);
    session->options_ = options;

    // Acquire session.lock before allowing any write operations
    if (!options.read_only) {
        auto lock = SessionLock::acquire(world_dir);
        if (!lock) {
            return lock.error();
        }
        session->session_lock_ = std::move(lock.value());
    }

    // Read optional world-level DataVersion from level.dat
    const auto level_dat = world_dir / "level.dat";
    if (std::filesystem::is_regular_file(level_dat, ec) && !ec) {
        if (auto nbt = nbt::read_nbt_file(level_dat)) {
            if (const auto* root = nbt.value().tag.as_compound()) {
                if (const auto* data = root->get_compound("Data")) {
                    session->world_data_version_ = data->get_int("DataVersion").value_or(0);
                }
            }
        }
    }

    return session;
}

void WorldSession::touch_lru(ChunkPos pos) {
    auto it = chunks_.find(pos);
    if (it == chunks_.end()) {
        return;
    }
    lru_order_.splice(lru_order_.begin(), lru_order_, it->second.lru_it);
}

void WorldSession::update_cached_bytes(CacheEntry& entry) {
    const std::size_t fresh = entry.chunk ? entry.chunk->approximate_memory_bytes() : 0;
    if (cached_bytes_ >= entry.tracked_bytes) {
        cached_bytes_ -= entry.tracked_bytes;
    } else {
        cached_bytes_ = 0;
    }
    entry.tracked_bytes = fresh;
    cached_bytes_ += fresh;
}

void WorldSession::evict_lru_if_needed(std::optional<ChunkPos> pinned_pos) {
    if (cached_bytes_ <= options_.max_cache_bytes) {
        return;
    }

    auto rit = lru_order_.rbegin();
    while (cached_bytes_ > options_.max_cache_bytes && rit != lru_order_.rend()) {
        const ChunkPos pos = *rit;
        auto map_it = chunks_.find(pos);
        if (map_it == chunks_.end()) {
            ++rit;
            continue;
        }

        const bool is_dirty = map_it->second.chunk && map_it->second.chunk->dirty;
        const bool in_active_tx = active_tx_.has_value() && active_tx_->before.contains(pos);
        const bool is_pinned = pinned_pos.has_value() && (*pinned_pos == pos);
        if (is_dirty || in_active_tx || is_pinned) {
            ++rit;
            continue;
        }

        if (cached_bytes_ >= map_it->second.tracked_bytes) {
            cached_bytes_ -= map_it->second.tracked_bytes;
        } else {
            cached_bytes_ = 0;
        }

        auto fwd_it = std::prev(rit.base());
        lru_order_.erase(fwd_it);
        chunks_.erase(map_it);
        rit = lru_order_.rbegin();
    }
}

io::Result<ChunkData*> WorldSession::get_chunk(ChunkPos pos) {
    if (auto it = chunks_.find(pos); it != chunks_.end()) {
        touch_lru(pos);
        return it->second.chunk.get();
    }

    const RegionPos rpos{chunk_to_region(pos.x), chunk_to_region(pos.z)};
    const auto rpath = region_file_path(dimension_.region_dir, rpos);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(rpath, ec) || ec) {
        return static_cast<ChunkData*>(nullptr);
    }

    auto raw = read_region_chunk(rpath, rpos, chunk_local_in_region(pos.x), chunk_local_in_region(pos.z));
    if (!raw) {
        return raw.error();
    }
    if (!raw.value().has_value()) {
        return static_cast<ChunkData*>(nullptr);
    }

    auto parsed = nbt::parse_nbt_raw(raw.value()->uncompressed_nbt);
    if (!parsed) {
        return parsed.error();
    }

    auto decoded = decode_chunk_nbt(
        parsed.value(), block_interner_, biome_interner_, raw.value()->compression_id);
    if (!decoded) {
        return decoded.error();
    }

    auto chunk_ptr = std::make_unique<ChunkData>(std::move(decoded.value()));
    const std::size_t bytes = chunk_ptr->approximate_memory_bytes();

    lru_order_.push_front(pos);
    CacheEntry entry;
    entry.chunk = std::move(chunk_ptr);
    entry.lru_it = lru_order_.begin();
    entry.tracked_bytes = bytes;
    cached_bytes_ += bytes;

    auto [ins_it, inserted] = chunks_.emplace(pos, std::move(entry));
    (void)inserted;
    ChunkData* result_ptr = ins_it->second.chunk.get();

    evict_lru_if_needed(pos);
    return result_ptr;
}

std::shared_ptr<const ChunkSection> WorldSession::get_section_snapshot(
    ChunkPos pos,
    std::int8_t section_y) {
    auto chunk_res = get_chunk(pos);
    if (!chunk_res || chunk_res.value() == nullptr) {
        return nullptr;
    }
    const auto& sections = chunk_res.value()->sections;
    if (auto it = sections.find(section_y); it != sections.end()) {
        return it->second;
    }
    return nullptr;
}

std::size_t WorldSession::dirty_chunk_count() const noexcept {
    std::size_t count = 0;
    for (const auto& [pos, entry] : chunks_) {
        (void)pos;
        if (entry.chunk && entry.chunk->dirty) {
            ++count;
        }
    }
    return count;
}

io::Result<RuntimeStateId> WorldSession::get_block(BlockPos pos) {
    const ChunkPos cpos{block_to_chunk(pos.x), block_to_chunk(pos.z)};
    auto chunk_res = get_chunk(cpos);
    if (!chunk_res) {
        return chunk_res.error();
    }
    if (chunk_res.value() == nullptr) {
        return kAirStateId;
    }
    return chunk_res.value()->get_block(
        block_local_in_section(pos.x), pos.y, block_local_in_section(pos.z));
}

io::Result<BiomeId> WorldSession::get_biome(BlockPos pos) {
    const ChunkPos cpos{block_to_chunk(pos.x), block_to_chunk(pos.z)};
    auto chunk_res = get_chunk(cpos);
    if (!chunk_res) {
        return chunk_res.error();
    }
    if (chunk_res.value() == nullptr) {
        return kDefaultBiomeId;
    }
    return chunk_res.value()->get_biome(
        block_local_in_section(pos.x), pos.y, block_local_in_section(pos.z));
}

WorldSession::ChunkSnapshot WorldSession::capture_snapshot(const ChunkData& chunk) {
    ChunkSnapshot snap;
    snap.sections = chunk.sections; // O(1) COW shared_ptr copy!
    snap.block_entities = chunk.block_entities;
    snap.was_dirty = chunk.dirty;
    return snap;
}

void WorldSession::apply_snapshot(ChunkData& chunk, const ChunkSnapshot& snap) {
    chunk.sections = snap.sections;
    chunk.block_entities = snap.block_entities;
    chunk.dirty = snap.was_dirty;
}

void WorldSession::record_chunk_before_mutation(ChunkPos pos, const ChunkData& chunk) {
    if (!active_tx_.has_value()) {
        return;
    }
    if (!active_tx_->before.contains(pos)) {
        active_tx_->before.emplace(pos, capture_snapshot(chunk));
    }
}

void WorldSession::begin_transaction(std::string label) {
    if (active_tx_.has_value()) {
        commit_transaction();
    }
    TransactionRecord tx;
    tx.label = std::move(label);
    active_tx_ = std::move(tx);
}

void WorldSession::commit_transaction() {
    if (!active_tx_.has_value()) {
        return;
    }
    TransactionRecord tx = std::move(*active_tx_);
    active_tx_.reset();

    if (tx.before.empty()) {
        return;
    }

    for (const auto& [cpos, before_snap] : tx.before) {
        (void)before_snap;
        if (auto it = chunks_.find(cpos); it != chunks_.end() && it->second.chunk) {
            tx.after.emplace(cpos, capture_snapshot(*it->second.chunk));
            update_cached_bytes(it->second);
        }
    }

    undo_stack_.push_back(std::move(tx));
    redo_stack_.clear();

    while (undo_stack_.size() > options_.max_undo_steps) {
        undo_stack_.pop_front();
    }
}

void WorldSession::rollback_transaction() {
    if (!active_tx_.has_value()) {
        return;
    }
    TransactionRecord tx = std::move(*active_tx_);
    active_tx_.reset();

    for (const auto& [cpos, before_snap] : tx.before) {
        if (auto it = chunks_.find(cpos); it != chunks_.end() && it->second.chunk) {
            apply_snapshot(*it->second.chunk, before_snap);
            update_cached_bytes(it->second);
        }
    }
}

io::Result<bool> WorldSession::set_block(BlockPos pos, RuntimeStateId state) {
    if (options_.read_only) {
        return io::make_error("Cannot edit world opened in read-only mode");
    }

    const bool auto_tx = !active_tx_.has_value();
    if (auto_tx) {
        begin_transaction("Set Block");
    }

    const ChunkPos cpos{block_to_chunk(pos.x), block_to_chunk(pos.z)};
    auto chunk_res = get_chunk(cpos);
    if (!chunk_res) {
        if (auto_tx) rollback_transaction();
        return chunk_res.error();
    }
    ChunkData* chunk = chunk_res.value();
    if (chunk == nullptr) {
        if (auto_tx) rollback_transaction();
        return io::make_error("Chunk does not exist on disk at (" +
                              std::to_string(cpos.x) + ", " + std::to_string(cpos.z) + ")");
    }
    if (chunk->read_only_warning) {
        if (auto_tx) rollback_transaction();
        return io::make_error(
            "Refusing to modify chunk with unverified future DataVersion " +
            std::to_string(chunk->data_version));
    }

    const int lx = block_local_in_section(pos.x);
    const int lz = block_local_in_section(pos.z);
    if (chunk->get_block(lx, pos.y, lz) == state) {
        if (auto_tx) commit_transaction();
        return false;
    }

    record_chunk_before_mutation(cpos, *chunk);
    chunk->set_block(lx, pos.y, lz, state);
    chunk->remove_block_entity_at(pos);

    if (auto_tx) {
        commit_transaction();
    }
    return true;
}

io::Result<bool> WorldSession::set_biome(BlockPos pos, BiomeId biome) {
    if (options_.read_only) {
        return io::make_error("Cannot edit world opened in read-only mode");
    }

    const bool auto_tx = !active_tx_.has_value();
    if (auto_tx) {
        begin_transaction("Set Biome");
    }

    const ChunkPos cpos{block_to_chunk(pos.x), block_to_chunk(pos.z)};
    auto chunk_res = get_chunk(cpos);
    if (!chunk_res) {
        if (auto_tx) rollback_transaction();
        return chunk_res.error();
    }
    ChunkData* chunk = chunk_res.value();
    if (chunk == nullptr) {
        if (auto_tx) rollback_transaction();
        return io::make_error("Chunk does not exist on disk");
    }
    if (chunk->read_only_warning) {
        if (auto_tx) rollback_transaction();
        return io::make_error("Refusing to modify chunk with unverified future DataVersion");
    }

    const int lx = block_local_in_section(pos.x);
    const int lz = block_local_in_section(pos.z);
    if (chunk->get_biome(lx, pos.y, lz) == biome) {
        if (auto_tx) commit_transaction();
        return false;
    }

    record_chunk_before_mutation(cpos, *chunk);
    chunk->set_biome(lx, pos.y, lz, biome);

    if (auto_tx) {
        commit_transaction();
    }
    return true;
}

io::Result<EditStats> WorldSession::fill_box(
    BlockPos min_pos,
    BlockPos max_pos,
    RuntimeStateId state) {
    if (options_.read_only) {
        return io::make_error("Cannot edit world opened in read-only mode");
    }

    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t y0 = std::min(min_pos.y, max_pos.y);
    const std::int32_t y1 = std::max(min_pos.y, max_pos.y);
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);

    const bool auto_tx = !active_tx_.has_value();
    if (auto_tx) {
        begin_transaction("Fill Box");
    }

    EditStats stats;
    std::set<ChunkPos> touched;

    for (std::int32_t cz = block_to_chunk(z0); cz <= block_to_chunk(z1); ++cz) {
        for (std::int32_t cx = block_to_chunk(x0); cx <= block_to_chunk(x1); ++cx) {
            const ChunkPos cpos{cx, cz};
            auto chunk_res = get_chunk(cpos);
            if (!chunk_res) {
                if (auto_tx) rollback_transaction();
                return chunk_res.error();
            }
            ChunkData* chunk = chunk_res.value();
            if (chunk == nullptr || chunk->read_only_warning) {
                continue;
            }

            const std::int32_t bx0 = std::max(x0, cx * 16);
            const std::int32_t bx1 = std::min(x1, cx * 16 + 15);
            const std::int32_t bz0 = std::max(z0, cz * 16);
            const std::int32_t bz1 = std::min(z1, cz * 16 + 15);

            for (std::int32_t y = y0; y <= y1; ++y) {
                for (std::int32_t z = bz0; z <= bz1; ++z) {
                    const int lz = block_local_in_section(z);
                    for (std::int32_t x = bx0; x <= bx1; ++x) {
                        const int lx = block_local_in_section(x);
                        if (chunk->get_block(lx, y, lz) == state) {
                            continue;
                        }
                        record_chunk_before_mutation(cpos, *chunk);
                        chunk->set_block(lx, y, lz, state);
                        if (chunk->remove_block_entity_at(BlockPos{x, y, z})) {
                            ++stats.block_entities_removed;
                        }
                        ++stats.blocks_changed;
                        touched.insert(cpos);
                    }
                }
            }
        }
    }

    stats.chunks_touched = touched.size();
    if (auto_tx) {
        commit_transaction();
    }
    return stats;
}

io::Result<EditStats> WorldSession::replace_box(
    BlockPos min_pos,
    BlockPos max_pos,
    RuntimeStateId from_state,
    RuntimeStateId to_state) {
    if (options_.read_only) {
        return io::make_error("Cannot edit world opened in read-only mode");
    }
    if (from_state == to_state) {
        return EditStats{};
    }

    const std::int32_t x0 = std::min(min_pos.x, max_pos.x);
    const std::int32_t x1 = std::max(min_pos.x, max_pos.x);
    const std::int32_t y0 = std::min(min_pos.y, max_pos.y);
    const std::int32_t y1 = std::max(min_pos.y, max_pos.y);
    const std::int32_t z0 = std::min(min_pos.z, max_pos.z);
    const std::int32_t z1 = std::max(min_pos.z, max_pos.z);

    const bool auto_tx = !active_tx_.has_value();
    if (auto_tx) {
        begin_transaction("Replace Box");
    }

    EditStats stats;
    std::set<ChunkPos> touched;

    for (std::int32_t cz = block_to_chunk(z0); cz <= block_to_chunk(z1); ++cz) {
        for (std::int32_t cx = block_to_chunk(x0); cx <= block_to_chunk(x1); ++cx) {
            const ChunkPos cpos{cx, cz};
            auto chunk_res = get_chunk(cpos);
            if (!chunk_res) {
                if (auto_tx) rollback_transaction();
                return chunk_res.error();
            }
            ChunkData* chunk = chunk_res.value();
            if (chunk == nullptr || chunk->read_only_warning) {
                continue;
            }

            const std::int32_t bx0 = std::max(x0, cx * 16);
            const std::int32_t bx1 = std::min(x1, cx * 16 + 15);
            const std::int32_t bz0 = std::max(z0, cz * 16);
            const std::int32_t bz1 = std::min(z1, cz * 16 + 15);

            for (std::int32_t y = y0; y <= y1; ++y) {
                for (std::int32_t z = bz0; z <= bz1; ++z) {
                    const int lz = block_local_in_section(z);
                    for (std::int32_t x = bx0; x <= bx1; ++x) {
                        const int lx = block_local_in_section(x);
                        if (chunk->get_block(lx, y, lz) != from_state) {
                            continue;
                        }
                        record_chunk_before_mutation(cpos, *chunk);
                        chunk->set_block(lx, y, lz, to_state);
                        if (chunk->remove_block_entity_at(BlockPos{x, y, z})) {
                            ++stats.block_entities_removed;
                        }
                        ++stats.blocks_changed;
                        touched.insert(cpos);
                    }
                }
            }
        }
    }

    stats.chunks_touched = touched.size();
    if (auto_tx) {
        commit_transaction();
    }
    return stats;
}

io::Result<bool> WorldSession::undo() {
    if (undo_stack_.empty()) {
        return false;
    }
    if (active_tx_.has_value()) {
        return io::make_error("Cannot undo while a transaction is active");
    }

    TransactionRecord tx = std::move(undo_stack_.back());
    undo_stack_.pop_back();

    for (const auto& [cpos, before_snap] : tx.before) {
        auto chunk_res = get_chunk(cpos);
        if (!chunk_res || chunk_res.value() == nullptr) {
            return io::make_error("Failed loading chunk during undo");
        }
        apply_snapshot(*chunk_res.value(), before_snap);
        chunk_res.value()->dirty = true;
        if (auto it = chunks_.find(cpos); it != chunks_.end()) {
            update_cached_bytes(it->second);
        }
    }

    redo_stack_.push_back(std::move(tx));
    return true;
}

io::Result<bool> WorldSession::redo() {
    if (redo_stack_.empty()) {
        return false;
    }
    if (active_tx_.has_value()) {
        return io::make_error("Cannot redo while a transaction is active");
    }

    TransactionRecord tx = std::move(redo_stack_.back());
    redo_stack_.pop_back();

    for (const auto& [cpos, after_snap] : tx.after) {
        auto chunk_res = get_chunk(cpos);
        if (!chunk_res || chunk_res.value() == nullptr) {
            return io::make_error("Failed loading chunk during redo");
        }
        apply_snapshot(*chunk_res.value(), after_snap);
        chunk_res.value()->dirty = true;
        if (auto it = chunks_.find(cpos); it != chunks_.end()) {
            update_cached_bytes(it->second);
        }
    }

    undo_stack_.push_back(std::move(tx));
    return true;
}

io::Result<SaveStats> WorldSession::save_dirty_chunks() {
    if (options_.read_only) {
        return io::make_error("Cannot save world opened in read-only mode");
    }
    if (active_tx_.has_value()) {
        return io::make_error("Cannot save while a transaction is still open");
    }

    std::map<RegionPos, std::vector<ChunkPos>> dirty_by_region;
    for (const auto& [cpos, entry] : chunks_) {
        if (entry.chunk && entry.chunk->dirty) {
            const RegionPos rpos{chunk_to_region(cpos.x), chunk_to_region(cpos.z)};
            dirty_by_region[rpos].push_back(cpos);
        }
    }

    SaveStats stats;
    for (const auto& [rpos, chunk_list] : dirty_by_region) {
        const auto rpath = region_file_path(dimension_.region_dir, rpos);

        // One-time region backup before first overwrite in this session
        if (options_.create_region_backup_on_save && !backed_up_regions_.contains(rpos)) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(rpath, ec) && !ec) {
                auto bak = rpath;
                bak += ".mmep.bak";
                std::filesystem::copy_file(
                    rpath, bak, std::filesystem::copy_options::overwrite_existing, ec);
                if (ec) {
                    return io::make_error("Failed creating region backup: " + ec.message());
                }
                ++stats.backups_created;
            }
            backed_up_regions_.insert(rpos);
        }

        std::map<RegionChunkKey, std::optional<RawChunkPayload>> updates;
        for (ChunkPos cpos : chunk_list) {
            const ChunkData& chunk = *chunks_.at(cpos).chunk;
            auto nbt_res = encode_chunk_nbt(chunk, block_interner_, biome_interner_);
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

        auto wr = write_region_chunks_atomic(rpath, rpos, updates);
        if (!wr) {
            return wr.error();
        }
        ++stats.regions_written;
        stats.chunks_written += chunk_list.size();

        // Mark saved chunks clean
        for (ChunkPos cpos : chunk_list) {
            chunks_.at(cpos).chunk->dirty = false;
        }

        // Invalidate POI sections if poi/ region exists
        const auto poi_path = region_file_path(dimension_.poi_dir, rpos);
        auto poi_res = invalidate_poi_region(poi_path, rpos, chunk_list);
        if (poi_res && poi_res.value()) {
            ++stats.poi_regions_invalidated;
        }
    }

    evict_lru_if_needed();
    return stats;
}

} // namespace mmep::world
