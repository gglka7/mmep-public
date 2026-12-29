// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "cmd_bench.hpp"
#include "cli_utils.hpp"

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/export/schem_exporter.hpp"
#include "mmep/io/atomic_file.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_session.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace mmep::cli {
namespace {

std::uint64_t bench_process_id() noexcept {
#ifdef _WIN32
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

struct ScopedBenchDir {
    std::filesystem::path dir;

    ScopedBenchDir() {
        std::error_code ec;
        const auto base = std::filesystem::temp_directory_path(ec);
        if (ec || base.empty()) {
            return;
        }
        std::random_device rd;
        std::mt19937_64 rng(
            (static_cast<std::uint64_t>(rd()) << 32U) ^
            static_cast<std::uint64_t>(rd()) ^
            static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
        const std::uint64_t pid = bench_process_id();
        for (int attempt = 0; attempt < 16; ++attempt) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "mmep_bench_%llu_%016llx",
                          static_cast<unsigned long long>(pid),
                          static_cast<unsigned long long>(rng()));
            const auto candidate = base / buf;
            ec.clear();
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                dir = candidate;
                return;
            }
        }
    }

    ~ScopedBenchDir() {
        if (!dir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    }
};

double elapsed_ms(std::chrono::steady_clock::time_point t0) noexcept {
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
}

} // namespace

int cmd_bench(int argc, char** argv) {
    int side_chunks = 4; // 4x4 = 16 chunks by default
    unsigned int threads = std::max(1U, std::thread::hardware_concurrency());

    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--chunks" && i + 1 < argc) {
            const std::string_view sv(argv[++i]);
            int raw_n = 0;
            const auto r = std::from_chars(sv.data(), sv.data() + sv.size(), raw_n);
            if (r.ec != std::errc{} || r.ptr != sv.data() + sv.size() || raw_n <= 0) {
                spdlog::error("Invalid --chunks value '{}'", sv);
                return 1;
            }
            const int n = std::clamp(raw_n, 4, 256);
            side_chunks = std::max(2, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(n)))));
        } else if (arg == "--threads" && i + 1 < argc) {
            const std::string_view sv(argv[++i]);
            int raw_t = 0;
            const auto r = std::from_chars(sv.data(), sv.data() + sv.size(), raw_t);
            if (r.ec != std::errc{} || r.ptr != sv.data() + sv.size() || raw_t <= 0) {
                spdlog::error("Invalid --threads value '{}'", sv);
                return 1;
            }
            threads = static_cast<unsigned int>(std::clamp(raw_t, 1, 64));
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: mmep-cli bench [--chunks N] [--threads T]\n";
            return 0;
        } else {
            spdlog::error("Unknown option or missing value for bench: '{}'", arg);
            return 1;
        }
    }

    const int total_chunks = side_chunks * side_chunks;
    ScopedBenchDir tmp;
    if (tmp.dir.empty()) {
        spdlog::error("Bench failed: unable to resolve temporary directory");
        return 1;
    }
    const auto world_dir = tmp.dir / "world";
    std::error_code dir_ec;
    std::filesystem::create_directories(world_dir / "region", dir_ec);
    if (dir_ec) {
        spdlog::error("Bench failed creating world dir: {}", dir_ec.message());
        return 1;
    }

    // 1. Seed synthetic multi-layer terrain across multiple regions (including untouched region for SSD copy bench)
    const auto t_seed = std::chrono::steady_clock::now();
    {
        world::BlockStateInterner b_int;
        world::BiomeInterner bm_int;
        const auto stone = b_int.intern_simple("minecraft:stone");
        const auto dirt = b_int.intern_simple("minecraft:dirt");
        const auto grass = b_int.intern_simple("minecraft:grass_block");
        const auto water = b_int.intern_simple("minecraft:water");
        const auto plains = bm_int.intern("minecraft:plains");

        std::map<world::RegionChunkKey, std::optional<world::RawChunkPayload>> reg0;
        for (int cz = 0; cz < side_chunks; ++cz) {
            for (int cx = 0; cx < side_chunks; ++cx) {
                world::ChunkData c;
                c.pos = {cx, cz};
                c.data_version = 4189;
                c.status = "minecraft:full";
                for (int lz = 0; lz < 16; ++lz) {
                    for (int lx = 0; lx < 16; ++lx) {
                        const int wx = cx * 16 + lx;
                        const int wz = cz * 16 + lz;
                        const int h = 24 + static_cast<int>(
                            8.0 * std::sin(static_cast<double>(wx) * 0.11) +
                            6.0 * std::cos(static_cast<double>(wz) * 0.13));
                        for (int y = 0; y < h - 3; ++y) c.set_block(lx, y, lz, stone);
                        for (int y = std::max(0, h - 3); y < h; ++y) c.set_block(lx, y, lz, dirt);
                        c.set_block(lx, h, lz, (h < 22) ? dirt : grass);
                        if (h < 22) {
                            for (int y = h + 1; y <= 22; ++y) c.set_block(lx, y, lz, water);
                        }
                        c.set_biome(lx, 16, lz, plains);
                    }
                }
                c.dirty = false;
                auto nbt_res = world::encode_chunk_nbt(c, b_int, bm_int);
                if (!nbt_res) {
                    spdlog::error("Bench encode failed: {}", nbt_res.error().message);
                    return 1;
                }
                auto wire = nbt::serialize_nbt(nbt_res.value());
                if (!wire) {
                    spdlog::error("Bench serialize failed: {}", wire.error().message);
                    return 1;
                }
                reg0[{cx, cz}] = world::RawChunkPayload{world::kChunkCompZlib, 1000, std::move(wire.value())};
            }
        }
        auto wr = world::write_region_chunks_atomic(world_dir / "region" / "r.0.0.mca", world::RegionPos{0, 0}, reg0);
        if (!wr) {
            spdlog::error("Bench write r.0.0.mca failed: {}", wr.error().message);
            return 1;
        }
        // Add a second untouched region r.1.0.mca so HardlinkOrReflink vs FullCopy SSD savings show clearly
        auto wr2 = world::write_region_chunks_atomic(world_dir / "region" / "r.1.0.mca", world::RegionPos{1, 0}, reg0);
        if (!wr2) {
            spdlog::error("Bench write r.1.0.mca failed: {}", wr2.error().message);
            return 1;
        }
    }
    const double seed_ms = elapsed_ms(t_seed);

    world::WorldSessionOptions wopt;
    wopt.safe_copy_mode = true;
    wopt.max_cache_bytes = 512ULL * 1024ULL * 1024ULL;
    auto ws_res = world::WorldSession::open(world_dir, "minecraft:overworld", wopt);
    if (!ws_res) {
        spdlog::error("Bench open failed: {}", ws_res.error().message);
        return 1;
    }
    auto& ws = *ws_res.value();

    // 2. Cold .mca chunk decode benchmark
    const auto t_dec = std::chrono::steady_clock::now();
    std::vector<world::ChunkPos> all_chunks;
    all_chunks.reserve(static_cast<std::size_t>(total_chunks));
    for (int cz = 0; cz < side_chunks; ++cz) {
        for (int cx = 0; cx < side_chunks; ++cx) {
            all_chunks.push_back({cx, cz});
            auto cr = ws.get_chunk_shared({cx, cz});
            if (!cr || !cr.value()) {
                spdlog::error("Bench chunk load failed");
                return 1;
            }
        }
    }
    const double decode_ms = elapsed_ms(t_dec);

    // 3. Meshing benchmark (1 thread vs N threads)
    assets::AssetVfs vfs;
    assets::ModelResolver models(vfs);
    assets::TextureRegistry textures(vfs);
    assets::BiomeColorRegistry biomes(vfs);

    mesher::ChunkGridSnapshot snap{};
    snap.block_interner = &ws.block_interner();
    snap.biome_interner = &ws.biome_interner();
    for (const auto cp : all_chunks) {
        snap.chunks.emplace(cp, ws.find_loaded_chunk_shared(cp));
    }

    mesher::MeshOptions mopt;
    mopt.face_culling = true;
    mopt.cull_caves = false;
    mopt.colorize_missing_blocks = true;

    const auto t_mesh1 = std::chrono::steady_clock::now();
    std::size_t total_faces_1 = 0;
    for (const auto cp : all_chunks) {
        auto r = mesher::mesh_snapshot_box(
            snap, models, textures, biomes,
            {cp.x * 16, 0, cp.z * 16}, {cp.x * 16 + 15, 48, cp.z * 16 + 15}, mopt);
        if (r) total_faces_1 += r.value().stats.faces_emitted;
    }
    const double mesh_1t_ms = elapsed_ms(t_mesh1);

    const auto t_mesh_mt = std::chrono::steady_clock::now();
    std::atomic<std::size_t> next_c{0};
    std::atomic<std::size_t> total_faces_mt{0};
    std::vector<std::thread> pool;
    const unsigned int active_t = std::min<unsigned int>(threads, static_cast<unsigned int>(all_chunks.size()));
    for (unsigned int t = 0; t < active_t; ++t) {
        pool.emplace_back([&]() {
            while (true) {
                const std::size_t idx = next_c.fetch_add(1, std::memory_order_relaxed);
                if (idx >= all_chunks.size()) break;
                const auto cp = all_chunks[idx];
                auto r = mesher::mesh_snapshot_box(
                    snap, models, textures, biomes,
                    {cp.x * 16, 0, cp.z * 16}, {cp.x * 16 + 15, 48, cp.z * 16 + 15}, mopt);
                if (r) total_faces_mt.fetch_add(r.value().stats.faces_emitted, std::memory_order_relaxed);
            }
        });
    }
    for (auto& th : pool) th.join();
    const double mesh_mt_ms = elapsed_ms(t_mesh_mt);

    // 4. Exports benchmark (.glb + .schem)
    const world::BlockPos box_min{0, 0, 0};
    const world::BlockPos box_max{side_chunks * 16 - 1, 48, side_chunks * 16 - 1};
    auto full_mesh = mesher::mesh_snapshot_box(snap, models, textures, biomes, box_min, box_max, mopt);
    if (!full_mesh) {
        spdlog::error("Bench full mesh failed: {}", full_mesh.error().message);
        return 1;
    }
    const auto t_glb = std::chrono::steady_clock::now();
    auto glb_res = exporter::export_mesh_to_glb(full_mesh.value(), textures, tmp.dir / "bench.glb");
    const double glb_ms = elapsed_ms(t_glb);

    const auto t_schem = std::chrono::steady_clock::now();
    auto schem_res = exporter::export_world_box_to_schem_v2(ws, box_min, box_max, tmp.dir / "bench.schem");
    const double schem_ms = elapsed_ms(t_schem);

    // 5. Parallel bulk Fill & Replace benchmark
    const auto stone_id = ws.block_interner().intern_simple("minecraft:stone");
    const auto gold_id = ws.block_interner().intern_simple("minecraft:gold_block");
    world::BulkEditOptions bopt;
    bopt.thread_count = threads;
    bopt.record_undo = true;

    const auto t_fill = std::chrono::steady_clock::now();
    auto fill_res = ws.fill_box_parallel(
        {0, 32, 0}, {side_chunks * 16 - 1, 47, side_chunks * 16 - 1}, gold_id, bopt);
    const double fill_ms = elapsed_ms(t_fill);

    const auto t_rep = std::chrono::steady_clock::now();
    auto rep_res = ws.replace_matching_box_parallel(
        {0, 32, 0}, {side_chunks * 16 - 1, 47, side_chunks * 16 - 1},
        [gold_id](world::RuntimeStateId sid) { return sid == gold_id; },
        stone_id,
        bopt);
    const double replace_ms = elapsed_ms(t_rep);

    // 6. SSD Write Amplification benchmarks
    io::reset_session_bytes_written();
    const auto t_copy_full = std::chrono::steady_clock::now();
    auto cp_full = ws.save_as_world_copy(tmp.dir / "copy_full", world::WorldCopyMode::FullCopy);
    const double copy_full_ms = elapsed_ms(t_copy_full);
    const std::uint64_t copy_full_bytes = io::session_bytes_written();

    io::reset_session_bytes_written();
    const auto t_copy_link = std::chrono::steady_clock::now();
    auto cp_link = ws.save_as_world_copy(tmp.dir / "copy_zero", world::WorldCopyMode::HardlinkOrReflink);
    const double copy_link_ms = elapsed_ms(t_copy_link);
    const std::uint64_t copy_link_bytes = io::session_bytes_written();

    // Autosave full vs incremental after 1-block edit
    io::reset_session_bytes_written();
    auto as1 = ws.write_autosave_snapshot(tmp.dir / "autosave_1");
    const std::uint64_t as1_bytes = io::session_bytes_written();

    (void)ws.set_block({1, 40, 1}, gold_id);
    io::reset_session_bytes_written();
    auto as2 = ws.write_autosave_snapshot(tmp.dir / "autosave_2", tmp.dir / "autosave_1");
    const std::uint64_t as2_bytes = io::session_bytes_written();

    const double fill_blocks = fill_res ? static_cast<double>(fill_res.value().blocks_changed) : 0.0;
    const double rep_blocks = rep_res ? static_cast<double>(rep_res.value().blocks_changed) : 0.0;
    const double as_saved_pct = (as1_bytes > 0)
        ? (100.0 * (1.0 - static_cast<double>(as2_bytes) / static_cast<double>(as1_bytes)))
        : 0.0;
    const double copy_saved_pct = (copy_full_bytes > 0)
        ? (100.0 * (1.0 - static_cast<double>(copy_link_bytes) / static_cast<double>(copy_full_bytes)))
        : 0.0;

    nlohmann::json report = {
        {"chunks", total_chunks},
        {"threads", active_t},
        {"seed_ms", seed_ms},
        {"mca_decode", {
            {"ms", decode_ms},
            {"chunks_per_sec", decode_ms > 0.0 ? (total_chunks * 1000.0 / decode_ms) : 0.0}
        }},
        {"meshing", {
            {"single_thread_ms", mesh_1t_ms},
            {"multi_thread_ms", mesh_mt_ms},
            {"speedup_x", mesh_mt_ms > 0.0 ? (mesh_1t_ms / mesh_mt_ms) : 1.0},
            {"triangles", total_faces_1 * 2},
            {"m_tris_per_sec_mt", mesh_mt_ms > 0.0 ? ((total_faces_mt.load() * 2.0) / (mesh_mt_ms * 1000.0)) : 0.0}
        }},
        {"bulk_edits", {
            {"fill_ms", fill_ms},
            {"fill_m_blocks_per_sec", fill_ms > 0.0 ? (fill_blocks / (fill_ms * 1000.0)) : 0.0},
            {"replace_ms", replace_ms},
            {"replace_m_blocks_per_sec", replace_ms > 0.0 ? (rep_blocks / (replace_ms * 1000.0)) : 0.0}
        }},
        {"exports", {
            {"glb_ms", glb_ms},
            {"glb_bytes", glb_res ? glb_res.value().glb_bytes : 0},
            {"schem_ms", schem_ms},
            {"schem_bytes", schem_res ? schem_res.value().file_bytes : 0}
        }},
        {"ssd_write_amplification", {
            {"world_copy_full_bytes", copy_full_bytes},
            {"world_copy_full_ms", copy_full_ms},
            {"world_copy_zero_copy_bytes", copy_link_bytes},
            {"world_copy_zero_copy_ms", copy_link_ms},
            {"world_copy_zero_copy_files_linked", cp_link ? cp_link.value().zero_copy_files_linked : 0},
            {"world_copy_ssd_savings_pct", copy_saved_pct},
            {"autosave_initial_chunks", as1 ? as1.value() : 0},
            {"autosave_initial_bytes", as1_bytes},
            {"autosave_incremental_1block_chunks", as2 ? as2.value() : 0},
            {"autosave_incremental_1block_bytes", as2_bytes},
            {"autosave_incremental_ssd_savings_pct", as_saved_pct}
        }}
    };
    bool bench_ok = true;
    auto check_bench = [&](const char* label, const auto& r) {
        if (!r) {
            spdlog::error("Benchmark stage '{}' failed: {}", label, r.error().message);
            bench_ok = false;
        }
    };
    check_bench("export_glb", glb_res);
    check_bench("export_schem", schem_res);
    check_bench("fill_box_parallel", fill_res);
    check_bench("replace_matching_box_parallel", rep_res);
    check_bench("save_as_world_copy_full", cp_full);
    check_bench("save_as_world_copy_zero", cp_link);
    check_bench("autosave_1", as1);
    check_bench("autosave_2", as2);

    std::cout << dump_json_safe(report) << '\n';
    return bench_ok ? 0 : 1;
}

} // namespace mmep::cli
