// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/world/block_state.hpp"
#include "mmep/world/chunk.hpp"
#include "mmep/world/coords.hpp"
#include "mmep/world/session_lock.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>

namespace mmep::world {

struct DimensionInfo {
    std::string id; // e.g. "minecraft:overworld", "minecraft:the_nether", "modid:custom_dim"
    std::filesystem::path root_dir;
    std::filesystem::path region_dir;
    std::filesystem::path poi_dir;
    std::filesystem::path entities_dir;
};

enum class WorldCopyMode : std::uint8_t {
    ReflinkOrCopy     = 0, // Safe default: true CoW reflink (Btrfs/XFS, 0 SSD bytes) or independent copy on ext4/NTFS so Minecraft in-place writes NEVER mutate source!
    FullCopy          = 1, // Traditional full byte-for-byte copy of every file
    HardlinkOrReflink = 2, // Explicit opt-in for read-only archives only (unsafe if Minecraft opens the copy in write mode on ext4/NTFS)
};

struct WorldSessionOptions {
    bool read_only = false;
    bool safe_copy_mode = false; // Protects original world directory: avoids session.lock & blocks accidental in-place overwrites
    bool create_region_backup_on_save = true;
    bool reuse_existing_region_backup = true;         // Avoid rewriting existing .mmep.bak on SSD across sessions
    bool allow_proto_chunk_edits = false;             // Guard ungenerated proto-chunks (Status != minecraft:full)
    bool invalidate_neighbor_lighting_on_save = true; // Reset lighting on 1-chunk neighbor ring when border blocks change
    bool incremental_autosave = true;                 // Reuse unchanged dirty chunks in autosave snapshots to reduce SSD wear
    WorldCopyMode world_copy_mode = WorldCopyMode::ReflinkOrCopy;
    std::size_t max_cache_bytes = 2ULL * 1024ULL * 1024ULL * 1024ULL; // 2 GiB LRU cap
    std::size_t max_undo_steps = 128;
    std::size_t max_undo_bytes = 512ULL * 1024ULL * 1024ULL; // 512 MiB adaptive COW undo memory budget
    // Chunks exceeding this uncompressed NBT size (e.g., book-ban chests) fall back to fast geometry-only decode
    // and are write-protected so MMEP never freezes/OOMs or loses their block entities.
    std::size_t oversized_chunk_nbt_threshold_bytes = 8ULL * 1024ULL * 1024ULL;
};

struct EditStats {
    std::size_t blocks_changed = 0;
    std::size_t block_entities_removed = 0;
    std::size_t chunks_touched = 0;
    std::size_t chunks_skipped_errors = 0;
    std::size_t chunks_skipped_proto = 0;
    std::string first_chunk_error;
    bool cancelled = false;
};

struct BulkEditOptions {
    unsigned int thread_count = 0; // 0 = auto (hardware_concurrency)
    bool record_undo = true;
    bool skip_corrupt_chunks = true; // Skip individual corrupt/missing-.mcc chunks instead of aborting bulk edits
    const std::vector<ChunkPos>* existing_chunks_filter = nullptr;
    const std::atomic<bool>* cancel_flag = nullptr;
    std::function<void(std::size_t chunks_done, std::size_t chunks_total, std::size_t blocks_changed)> on_progress;
};

struct SaveStats {
    std::size_t regions_written = 0;
    std::size_t chunks_written = 0;
    std::size_t neighbor_lighting_chunks_invalidated = 0;
    std::size_t poi_regions_invalidated = 0;
    std::size_t backups_created = 0;
    std::size_t zero_copy_files_linked = 0;
};

struct AutosaveSnapshotInfo {
    std::string dimension_id;
    std::int64_t saved_at_unix = 0;
    std::vector<ChunkPos> chunks;
};

// Inspects an isolated crash-recovery autosave directory (returns std::nullopt if none exists).
[[nodiscard]] io::Result<std::optional<AutosaveSnapshotInfo>> inspect_autosave_snapshot(
    const std::filesystem::path& snapshot_dir);

// Deletes an autosave snapshot directory safely (no-op if it doesn't exist).
void clear_autosave_snapshot(const std::filesystem::path& snapshot_dir) noexcept;

// Discovers all dimensions in a Minecraft save directory (supports both classic 1.18-1.21 and 26.1+ layouts
// as well as modded dimensions under dimensions/<namespace>/<name>/).
[[nodiscard]] std::vector<DimensionInfo> discover_dimensions(const std::filesystem::path& world_dir);

class WorldSession {
public:
    ~WorldSession();
    WorldSession(const WorldSession&) = delete;
    WorldSession& operator=(const WorldSession&) = delete;

    [[nodiscard]] static io::Result<std::unique_ptr<WorldSession>> open(
        const std::filesystem::path& world_dir,
        std::string_view dimension_id = "minecraft:overworld",
        const WorldSessionOptions& options = {});

    [[nodiscard]] const std::filesystem::path& world_dir() const noexcept { return world_dir_; }
    [[nodiscard]] const DimensionInfo& dimension() const noexcept { return dimension_; }
    [[nodiscard]] bool is_read_only() const noexcept { return options_.read_only; }
    [[nodiscard]] bool is_safe_copy_mode() const noexcept { return options_.safe_copy_mode; }
    [[nodiscard]] bool allow_proto_chunk_edits() const noexcept { return options_.allow_proto_chunk_edits; }
    [[nodiscard]] bool is_chunk_editable(const ChunkData& chunk) const noexcept {
        return !options_.read_only &&
               !chunk.read_only_warning &&
               (options_.allow_proto_chunk_edits || !chunk.is_proto_chunk());
    }
    [[nodiscard]] bool holds_session_lock() const noexcept {
        return session_lock_.has_value() && session_lock_->holds_lock();
    }
    [[nodiscard]] io::Result<bool> verify_session_lock() const {
        if (!session_lock_.has_value()) {
            return true;
        }
        auto main_ok = session_lock_->verify_still_owned();
        if (!main_ok) return main_ok;
        if (sibling_session_lock_.has_value()) {
            return sibling_session_lock_->verify_still_owned();
        }
        return true;
    }
    void set_safe_copy_mode(bool enabled) noexcept { options_.safe_copy_mode = enabled; }
    void set_world_copy_mode(WorldCopyMode mode) noexcept { options_.world_copy_mode = mode; }
    void set_incremental_autosave(bool enabled) noexcept { options_.incremental_autosave = enabled; }
    void set_reuse_existing_region_backup(bool enabled) noexcept { options_.reuse_existing_region_backup = enabled; }
    [[nodiscard]] std::size_t oversized_chunks_protected() const noexcept {
        return oversized_chunks_protected_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::int32_t world_data_version() const noexcept { return world_data_version_; }
    [[nodiscard]] std::int32_t min_valid_y() const noexcept {
        return min_valid_y_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::int32_t max_valid_y() const noexcept {
        return max_valid_y_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] const std::unordered_map<std::uint16_t, std::string>& legacy_fml_block_ids() const noexcept {
        return legacy_fml_block_ids_;
    }

    [[nodiscard]] BlockStateInterner& block_interner() noexcept { return block_interner_; }
    [[nodiscard]] const BlockStateInterner& block_interner() const noexcept { return block_interner_; }
    [[nodiscard]] BiomeInterner& biome_interner() noexcept { return biome_interner_; }
    [[nodiscard]] const BiomeInterner& biome_interner() const noexcept { return biome_interner_; }

    // Chunk access & cache stats
    [[nodiscard]] io::Result<ChunkData*> get_chunk(ChunkPos pos);
    [[nodiscard]] io::Result<std::shared_ptr<ChunkData>> get_chunk_shared(ChunkPos pos);
    // Lock/I/O-free lookup of already loaded chunks (never reads .mca from disk or mutates LRU)
    [[nodiscard]] std::shared_ptr<const ChunkData> find_loaded_chunk_shared(ChunkPos pos) const noexcept;
    // Snapshots all currently dirty in-memory chunks (for fast 2D map overlay without thrashing LRU)
    [[nodiscard]] std::map<ChunkPos, std::shared_ptr<const ChunkData>> snapshot_dirty_chunks() const;
    [[nodiscard]] std::shared_ptr<const ChunkSection> get_section_snapshot(
        ChunkPos pos,
        std::int8_t section_y);
    [[nodiscard]] std::size_t loaded_chunk_count() const noexcept {
        return loaded_chunk_count_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::size_t dirty_chunk_count() const noexcept {
        return dirty_chunk_count_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::size_t cached_memory_bytes() const noexcept {
        return cached_bytes_.load(std::memory_order_relaxed);
    }
    void set_max_cache_bytes(std::size_t bytes);
    // Evicts all clean (non-dirty, non-active-tx) cached chunks immediately to free RAM.
    void clear_clean_cache();
    void set_max_undo_bytes(std::size_t bytes);
    [[nodiscard]] std::size_t undo_memory_bytes() const noexcept;
    [[nodiscard]] std::uint64_t edit_revision() const noexcept {
        return edit_revision_.load(std::memory_order_acquire);
    }
    [[nodiscard]] const std::vector<ChunkPos>& last_undo_redo_chunks() const noexcept {
        return last_undo_redo_chunks_;
    }

    // Block / biome queries
    [[nodiscard]] io::Result<RuntimeStateId> get_block(BlockPos pos);
    [[nodiscard]] io::Result<BiomeId> get_biome(BlockPos pos);

    // Transactional editing (all edits record COW section + BlockEntity snapshots for instant Undo/Redo)
    void begin_transaction(std::string label);
    void commit_transaction();
    void rollback_transaction();
    [[nodiscard]] bool has_active_transaction() const noexcept {
        return has_active_tx_.load(std::memory_order_acquire);
    }
    // Low-level hooks for high-throughput bulk/clipboard editors
    void record_chunk_for_transaction(ChunkPos pos, const ChunkData& chunk);
    void notify_chunk_mutated(ChunkPos pos);
    void publish_mutated_chunk(ChunkPos pos, std::shared_ptr<ChunkData> chunk);

    [[nodiscard]] io::Result<bool> set_block(BlockPos pos, RuntimeStateId state);
    [[nodiscard]] io::Result<bool> set_block_entity(const RawBlockEntity& be, bool record_undo = true);
    [[nodiscard]] io::Result<bool> set_biome(BlockPos pos, BiomeId biome);
    [[nodiscard]] io::Result<EditStats> fill_box(BlockPos min_pos, BlockPos max_pos, RuntimeStateId state);
    [[nodiscard]] io::Result<EditStats> replace_box(
        BlockPos min_pos,
        BlockPos max_pos,
        RuntimeStateId from_state,
        RuntimeStateId to_state);

    // Multithreaded, section-accelerated bulk operations with unlimited area, progress & cancel
    [[nodiscard]] io::Result<EditStats> fill_box_parallel(
        BlockPos min_pos,
        BlockPos max_pos,
        RuntimeStateId state,
        const BulkEditOptions& opts = {});
    [[nodiscard]] io::Result<EditStats> replace_matching_box_parallel(
        BlockPos min_pos,
        BlockPos max_pos,
        const std::function<bool(RuntimeStateId)>& match_pred,
        RuntimeStateId to_state,
        const BulkEditOptions& opts = {});
    [[nodiscard]] io::Result<EditStats> set_biome_box_parallel(
        BlockPos min_pos,
        BlockPos max_pos,
        BiomeId biome,
        const BulkEditOptions& opts = {});

    // Undo / Redo
    [[nodiscard]] bool can_undo() const noexcept {
        return undo_count_.load(std::memory_order_acquire) > 0;
    }
    [[nodiscard]] bool can_redo() const noexcept {
        return redo_count_.load(std::memory_order_acquire) > 0;
    }
    [[nodiscard]] std::size_t undo_count() const noexcept {
        return undo_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::size_t redo_count() const noexcept {
        return redo_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] io::Result<bool> undo();
    [[nodiscard]] io::Result<bool> redo();

    // Persists only dirty chunks atomically (creates one-time .mmep.bak per modified region if enabled).
    // When safe_copy_mode is enabled, requires allow_overwrite_in_safe_mode=true or use save_as_world_copy().
    [[nodiscard]] io::Result<SaveStats> save_dirty_chunks(bool allow_overwrite_in_safe_mode = false);

    // Clones the source world directory to dest_world_dir (skipping session.lock and *.mmep.bak)
    // and writes all dirty chunks atomically into the copy, leaving the original world 100% untouched.
    [[nodiscard]] io::Result<SaveStats> save_as_world_copy(
        const std::filesystem::path& dest_world_dir,
        std::optional<WorldCopyMode> mode_override = std::nullopt);

    // Crash-recovery autosave: writes/restores dirty chunks to an isolated snapshot directory
    // WITHOUT modifying original .mca region files or clearing dirty flags.
    // When prev_snapshot_dir is provided (or snapshot_dir already has a manifest), unchanged dirty
    // chunks are reused via reflink/hardlink with zero extra SSD writes.
    [[nodiscard]] io::Result<std::size_t> write_autosave_snapshot(
        const std::filesystem::path& snapshot_dir,
        const std::filesystem::path& prev_snapshot_dir = {});
    [[nodiscard]] io::Result<std::size_t> restore_autosave_snapshot(
        const std::filesystem::path& snapshot_dir);

private:
    struct ChunkSnapshot {
        std::map<std::int8_t, std::shared_ptr<const ChunkSection>> sections;
        std::vector<RawBlockEntity> block_entities;
        std::map<std::string, nbt::NbtTag> scheduled_ticks;
        bool biomes_modified = false;
        bool was_dirty = false;
    };

    struct TransactionRecord {
        std::string label;
        std::map<ChunkPos, ChunkSnapshot> before;
        std::map<ChunkPos, ChunkSnapshot> after;
    };

    struct CacheEntry {
        std::shared_ptr<ChunkData> chunk;
        std::list<ChunkPos>::iterator lru_it;
        std::size_t tracked_bytes = 0;
        bool tracked_dirty = false;
    };

    WorldSession() = default;

    void touch_lru_locked(ChunkPos pos);
    void update_cached_bytes_locked(CacheEntry& entry);
    void sync_dirty_tracking_locked(CacheEntry& entry) noexcept;
    void ensure_chunk_cached_locked(ChunkPos pos, const std::shared_ptr<ChunkData>& chunk);
    void evict_lru_if_needed_locked(std::optional<ChunkPos> pinned_pos = std::nullopt);
    [[nodiscard]] std::size_t undo_memory_bytes_locked() const noexcept;
    void trim_undo_stack_to_budget_locked();
    void commit_transaction_locked();
    void expand_valid_y_from_chunk(const ChunkData& chunk) noexcept;
    void record_chunk_before_mutation(ChunkPos pos, const ChunkData& chunk);
    [[nodiscard]] std::vector<ChunkPos> collect_box_target_chunks(
        std::int32_t cx0,
        std::int32_t cx1,
        std::int32_t cz0,
        std::int32_t cz1,
        const std::vector<ChunkPos>* existing_chunks_filter) const;
    void load_chunk_entities_if_missing(ChunkData& chunk, RegionPos rpos) const;
    void collect_neighbor_light_invalidations(
        const std::map<RegionPos, std::vector<ChunkPos>>& dirty_by_region,
        std::map<RegionPos, std::vector<std::shared_ptr<ChunkData>>>& neighbors_by_region);
    [[nodiscard]] static ChunkSnapshot capture_snapshot(const ChunkData& chunk);
    void apply_snapshot(ChunkData& chunk, const ChunkSnapshot& snap);

    std::filesystem::path world_dir_;
    DimensionInfo dimension_;
    WorldSessionOptions options_;
    std::int32_t world_data_version_ = 0;
    std::int64_t autosave_session_token_ = 0;
    std::atomic<std::int32_t> min_valid_y_{-64};
    std::atomic<std::int32_t> max_valid_y_{319};
    std::unordered_map<std::uint16_t, std::string> legacy_fml_block_ids_;
    std::optional<SessionLock> session_lock_;
    std::optional<SessionLock> sibling_session_lock_;

    BlockStateInterner block_interner_;
    BiomeInterner biome_interner_;

    mutable std::shared_mutex cache_mutex_;
    std::map<ChunkPos, CacheEntry> chunks_;
    std::list<ChunkPos> lru_order_; // front = most recently used, back = eviction candidate
    std::set<ChunkPos> tx_pinned_chunks_; // protected by cache_mutex_; mirrors active_tx_->before keys
    std::atomic<std::size_t> cached_bytes_{0};
    std::atomic<std::size_t> loaded_chunk_count_{0};
    std::atomic<std::size_t> dirty_chunk_count_{0};
    std::atomic<std::size_t> oversized_chunks_protected_{0};
    std::set<RegionPos> backed_up_regions_;
    std::set<ChunkPos> backed_up_mcc_chunks_;

    // Lock order: ALWAYS lock tx_mutex_ BEFORE cache_mutex_.
    mutable std::mutex tx_mutex_;
    std::optional<TransactionRecord> active_tx_;
    std::deque<TransactionRecord> undo_stack_;
    std::deque<TransactionRecord> redo_stack_;
    std::atomic<std::size_t> undo_count_{0};
    std::atomic<std::size_t> redo_count_{0};
    std::atomic<bool> has_active_tx_{false};
    std::atomic<std::uint64_t> edit_revision_{0};
    std::vector<ChunkPos> last_undo_redo_chunks_;
};

} // namespace mmep::world
