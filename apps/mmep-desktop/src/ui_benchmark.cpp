// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_benchmark.hpp"

#include "app_logging.hpp"
#include "ui_icons.hpp"
#include "ui_panels.hpp"

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/instance_scanner.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/nbt/nbt_io.hpp"
#include "mmep/render/world_map_2d.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_metadata.hpp"
#include "mmep/world/world_session.hpp"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace mmep::desktop {
namespace {

struct BenchStageRow {
    std::string stage;
    double elapsed_ms = 0.0;
    std::string throughput;
    std::string details;
};

std::string to_lower_ascii_bench(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::optional<mmep::world::ChunkPos> probe_world_spawn_chunk(const std::filesystem::path& world_dir) {
    const auto level_dat = world_dir / "level.dat";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(level_dat, ec) || ec) {
        return std::nullopt;
    }
    auto parsed = mmep::nbt::read_nbt_file(level_dat);
    if (!parsed) {
        return std::nullopt;
    }
    const auto* root = parsed.value().tag.as_compound();
    const auto* data = (root != nullptr) ? root->get_compound("Data") : nullptr;
    if (data == nullptr) {
        return std::nullopt;
    }
    if (const auto* spawn_comp = data->get_compound("spawn")) {
        if (const auto* pos_tag = spawn_comp->get("pos")) {
            if (const auto* ia = pos_tag->as_int_array(); ia != nullptr && ia->size() >= 3) {
                return mmep::world::ChunkPos{
                    mmep::world::block_to_chunk((*ia)[0]),
                    mmep::world::block_to_chunk((*ia)[2]),
                };
            }
            if (const auto* lst = pos_tag->as_list(); lst != nullptr && lst->size() >= 3) {
                const auto sx = lst->items[0].as_int();
                const auto sz = lst->items[2].as_int();
                if (sx && sz) {
                    return mmep::world::ChunkPos{
                        mmep::world::block_to_chunk(*sx),
                        mmep::world::block_to_chunk(*sz),
                    };
                }
            }
        }
    }
    const auto sx = data->get_int("SpawnX");
    const auto sz = data->get_int("SpawnZ");
    if (sx && sz) {
        return mmep::world::ChunkPos{
            mmep::world::block_to_chunk(*sx),
            mmep::world::block_to_chunk(*sz),
        };
    }
    return std::nullopt;
}

std::vector<std::filesystem::path> scan_mod_files_in_dir(const std::filesystem::path& dir) {
    auto scan_one = [](const std::filesystem::path& p) {
        std::vector<std::filesystem::path> res;
        std::error_code ec;
        if (!std::filesystem::is_directory(p, ec) || ec) {
            return res;
        }
        for (const auto& entry : std::filesystem::directory_iterator(p, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec) || ec) continue;
            const std::string low = to_lower_ascii_bench(mmep::io::path_to_utf8(entry.path().filename()));
            if (low.ends_with(".jar") || low.ends_with(".zip")) {
                res.push_back(entry.path());
            }
        }
        std::sort(res.begin(), res.end());
        return res;
    };

    auto files = scan_one(dir);
    if (!files.empty()) return files;
    for (const auto& sub : {dir / "mods", dir / "minecraft" / "mods", dir / ".minecraft" / "mods"}) {
        files = scan_one(sub);
        if (!files.empty()) return files;
    }
    return {};
}

struct BenchUiRunner {
    std::mutex mutex;
    std::thread worker;
    std::atomic<bool> running{false};
    std::atomic<bool> cancel{false};

    // Конфигурация (UI-поток)
    int source_mode = 0;  // 0 = текущая открытая карта, 1 = папка мира на диске
    int area_mode = 1;    // 0 = R=4, 1 = R=8, 2 = R=16, 3 = Выделение, 4 = Вся карта (до 2048 ч.)
    int threads_count = 0; // 0 = auto
    bool surface_only = false;
    bool include_gpu_pass = true;

    // Кэш измерений для выбранной папки с диска
    std::filesystem::path cached_disk_world_dir;
    std::vector<mmep::world::DimensionInfo> disk_dimensions;
    int disk_dim_idx = 0;

    // Состояние исполнения
    int progress_step = 0;
    int progress_total = 6;
    std::string current_stage;
    std::string error_msg;
    bool cpu_done_pending_gpu = false;
    bool gpu_pass_requested_for_run = false;
    bool has_result = false;
    double mt_speedup = 1.0;
    unsigned used_threads = 1;
    std::string summary_headline;
    std::string report_header;
    std::vector<BenchStageRow> rows;
    std::string clipboard_report;

    ~BenchUiRunner() {
        cancel.store(true);
        if (worker.joinable()) {
            worker.join();
        }
    }

    void join_if_done() {
        if (!running.load() && worker.joinable()) {
            worker.join();
        }
    }

    void refresh_disk_world_cache(const std::filesystem::path& dir) {
        if (dir == cached_disk_world_dir) {
            return;
        }
        cached_disk_world_dir = dir;
        disk_dimensions.clear();
        disk_dim_idx = 0;
        if (!dir.empty()) {
            disk_dimensions = mmep::world::discover_dimensions(dir);
        }
    }

    void rebuild_clipboard_report_locked() {
        std::ostringstream rep;
        rep << report_header;
        for (const auto& r : rows) {
            char line[320];
            std::snprintf(
                line,
                sizeof(line),
                "  %-26s | %8.1f ms | %-24s | %s\n",
                r.stage.c_str(),
                r.elapsed_ms,
                r.throughput.c_str(),
                r.details.c_str());
            rep << line;
        }
        clipboard_report = rep.str();
    }

    void start(const AppState& state) {
        join_if_done();
        if (running.load()) {
            return;
        }

        const bool use_open_world = (source_mode == 0 && state.session != nullptr);
        const std::filesystem::path target_world_dir =
            use_open_world ? state.current_world_dir : state.benchmark_custom_world_dir;
        if (target_world_dir.empty()) {
            std::lock_guard lock(mutex);
            error_msg = "Выберите реальную папку мира или откройте карту в MMEP.";
            return;
        }

        std::string target_dim_id = "minecraft:overworld";
        if (use_open_world) {
            target_dim_id = state.session->dimension().id;
        } else if (disk_dim_idx >= 0 && disk_dim_idx < static_cast<int>(disk_dimensions.size())) {
            target_dim_id = disk_dimensions[static_cast<std::size_t>(disk_dim_idx)].id;
        }

        const int req_area = (area_mode == 3 && !use_open_world) ? 1 : area_mode;
        const bool req_surface = surface_only || (req_area == 4);
        const bool want_gpu = (use_open_world && include_gpu_pass && state.has_loaded_3d_scene);

        mmep::world::ChunkPos req_center_chunk{0, 0};
        bool has_explicit_center = false;
        if (use_open_world) {
            if (state.viewport_mode == ViewportMode::Map2D) {
                req_center_chunk = {
                    mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(state.map_2d_view.center_x))),
                    mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(state.map_2d_view.center_z))),
                };
            } else {
                const glm::dvec3 ref = state.camera.reference_origin();
                req_center_chunk = {
                    mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref.x))),
                    mmep::world::block_to_chunk(static_cast<std::int32_t>(std::floor(ref.z))),
                };
            }
            has_explicit_center = true;
        }
        const auto [sel_lo, sel_hi] = state.normalized_selection();

        const unsigned hw_threads = std::max(1U, std::thread::hardware_concurrency());
        const unsigned req_threads = (threads_count > 0)
            ? static_cast<unsigned>(std::clamp(threads_count, 1, 64))
            : hw_threads;

        const std::shared_ptr<mmep::assets::AssetVfs> open_vfs_copy = use_open_world ? state.vfs : nullptr;
        const std::filesystem::path custom_mods_dir =
            use_open_world ? std::filesystem::path{} : state.benchmark_custom_mods_dir;
        const std::filesystem::path base_jar = state.effective_vanilla_jar();
        const std::vector<mmep::assets::SourceDescriptor> base_rps =
            use_open_world ? std::vector<mmep::assets::SourceDescriptor>{} : state.asset_profile.resource_packs;
        const std::vector<mmep::assets::SourceDescriptor> base_global_mods =
            use_open_world ? std::vector<mmep::assets::SourceDescriptor>{} : state.asset_profile.mods;

        const std::string gpu_label = state.active_gpu_driver;
        const auto hw_gpu = query_gpu_hardware_info();
        const std::uint64_t ram_mib = query_total_system_ram_bytes() / (1024ULL * 1024ULL);

        cancel.store(false);
        running.store(true);
        {
            std::lock_guard lock(mutex);
            progress_step = 0;
            progress_total = 6;
            current_stage = "1/6: Индексация .mca регионов (Read-Only)...";
            error_msg.clear();
            cpu_done_pending_gpu = false;
            gpu_pass_requested_for_run = want_gpu;
            has_result = false;
            mt_speedup = 1.0;
            used_threads = req_threads;
            summary_headline.clear();
            report_header.clear();
            rows.clear();
            clipboard_report.clear();
        }

        worker = std::thread([this,
                              target_world_dir,
                              target_dim_id,
                              use_open_world,
                              req_area,
                              req_surface,
                              want_gpu,
                              req_center_chunk,
                              has_explicit_center,
                              sel_lo,
                              sel_hi,
                              req_threads,
                              open_vfs_copy,
                              custom_mods_dir,
                              base_jar,
                              base_rps,
                              base_global_mods,
                              gpu_label,
                              hw_gpu,
                              ram_mib]() {
            const auto run_id = static_cast<std::uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            const std::filesystem::path tmp_root =
                std::filesystem::temp_directory_path() / ("mmep_real_bench_" + std::to_string(run_id));
            const std::filesystem::path glb_path = tmp_root / "export_bench.glb";

            auto cleanup_tmp = [&]() {
                std::error_code ec;
                std::filesystem::remove_all(tmp_root, ec);
            };
            auto set_stage = [&](int step, std::string msg) {
                std::lock_guard lock(mutex);
                progress_step = step;
                current_stage = std::move(msg);
            };
            auto fail = [&](std::string err) {
                cleanup_tmp();
                {
                    std::lock_guard lock(mutex);
                    error_msg = std::move(err);
                    current_stage = "Остановлено";
                }
                running.store(false);
            };
            auto push_row = [&](BenchStageRow r) {
                std::lock_guard lock(mutex);
                rows.push_back(std::move(r));
            };

            // -----------------------------------------------------------------
            // 1. Открытие мира строго Read-Only + индексация всех .mca регионов
            // -----------------------------------------------------------------
            set_stage(0, "1/6: Индексация .mca регионов карты (Read-Only)...");
            const auto t1_0 = std::chrono::steady_clock::now();

            mmep::world::WorldSessionOptions sopt{};
            sopt.read_only = true;
            sopt.safe_copy_mode = true; // Не создаёт session.lock, гарантированно 0 байт записи в мир
            auto sess_res = mmep::world::WorldSession::open(target_world_dir, target_dim_id, sopt);
            if (!sess_res) {
                fail("Не удалось открыть мир (Read-Only): " + sess_res.error().message);
                return;
            }
            auto& sess = *sess_res.value();

            const auto summary = mmep::world::inspect_world_summary(target_world_dir, target_dim_id, 0);
            const auto reg_files = mmep::world::list_region_files(sess.dimension().region_dir);
            if (reg_files.empty()) {
                fail("В выбранном измерении (" + target_dim_id + ") не найдено .mca файлов регионов.");
                return;
            }

            std::uint64_t total_mca_bytes = 0;
            std::vector<mmep::world::ChunkPos> all_chunks;
            all_chunks.reserve(reg_files.size() * 256);
            std::error_code sz_ec;
            for (const auto& rf : reg_files) {
                if (cancel.load()) {
                    fail("Бенчмарк отменён пользователем.");
                    return;
                }
                const auto fsz = std::filesystem::file_size(rf.path, sz_ec);
                if (!sz_ec) {
                    total_mca_bytes += fsz;
                }
                if (auto keys = mmep::world::list_region_chunks(rf.path)) {
                    for (const auto& k : keys.value()) {
                        all_chunks.push_back(mmep::world::ChunkPos{
                            rf.pos.x * 32 + k.local_x,
                            rf.pos.z * 32 + k.local_z,
                        });
                    }
                }
            }
            if (all_chunks.empty()) {
                fail("В .mca файлах выбранного измерения нет сгенерированных чанков.");
                return;
            }

            // Определяем целевой набор чанков
            mmep::world::ChunkPos center_chunk = req_center_chunk;
            if (!has_explicit_center) {
                if (auto sp = probe_world_spawn_chunk(target_world_dir); sp.has_value()) {
                    center_chunk = *sp;
                }
            }
            // Если вокруг center_chunk пусто (напр. карта смещена далеко от 0,0), привязываемся к ближайшему реальному чанку
            auto dist2_to = [](mmep::world::ChunkPos a, mmep::world::ChunkPos b) -> std::int64_t {
                const std::int64_t dx = static_cast<std::int64_t>(a.x) - b.x;
                const std::int64_t dz = static_cast<std::int64_t>(a.z) - b.z;
                return dx * dx + dz * dz;
            };
            std::vector<mmep::world::ChunkPos> target_chunks;
            if (req_area == 3) {
                const std::int32_t cx0 = mmep::world::block_to_chunk(sel_lo.x);
                const std::int32_t cx1 = mmep::world::block_to_chunk(sel_hi.x);
                const std::int32_t cz0 = mmep::world::block_to_chunk(sel_lo.z);
                const std::int32_t cz1 = mmep::world::block_to_chunk(sel_hi.z);
                for (const auto& cp : all_chunks) {
                    if (cp.x >= cx0 && cp.x <= cx1 && cp.z >= cz0 && cp.z <= cz1) {
                        target_chunks.push_back(cp);
                    }
                }
                if (target_chunks.size() > 2048) {
                    std::sort(target_chunks.begin(), target_chunks.end(), [&](auto a, auto b) {
                        return dist2_to(a, center_chunk) < dist2_to(b, center_chunk);
                    });
                    target_chunks.resize(2048);
                }
            } else if (req_area == 4) {
                target_chunks = all_chunks;
                std::sort(target_chunks.begin(), target_chunks.end(), [&](auto a, auto b) {
                    return dist2_to(a, center_chunk) < dist2_to(b, center_chunk);
                });
                if (target_chunks.size() > 2048) {
                    target_chunks.resize(2048);
                }
            } else {
                const int radius = (req_area == 0) ? 4 : (req_area == 1 ? 8 : 16);
                auto collect_in_radius = [&](mmep::world::ChunkPos c) {
                    std::vector<mmep::world::ChunkPos> out;
                    for (const auto& cp : all_chunks) {
                        if (std::abs(cp.x - c.x) <= radius && std::abs(cp.z - c.z) <= radius) {
                            out.push_back(cp);
                        }
                    }
                    return out;
                };
                target_chunks = collect_in_radius(center_chunk);
                if (target_chunks.size() < 9) {
                    // Авто-центр на ближайший реально существующий чанк карты
                    const auto best_it = std::min_element(all_chunks.begin(), all_chunks.end(), [&](auto a, auto b) {
                        return dist2_to(a, center_chunk) < dist2_to(b, center_chunk);
                    });
                    if (best_it != all_chunks.end()) {
                        center_chunk = *best_it;
                        target_chunks = collect_in_radius(center_chunk);
                    }
                }
                std::sort(target_chunks.begin(), target_chunks.end(), [&](auto a, auto b) {
                    return dist2_to(a, center_chunk) < dist2_to(b, center_chunk);
                });
            }
            if (target_chunks.empty()) {
                fail("В выбранной области замера нет чанков. Расширьте область или выберите радиус вокруг спавна.");
                return;
            }

            const double t1_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t1_0).count();
            const double mca_mb = static_cast<double>(total_mca_bytes) / (1024.0 * 1024.0);
            const double idx_cps = (static_cast<double>(all_chunks.size()) * 1000.0) / std::max(0.1, t1_ms);
            {
                char tp[64], det[160];
                std::snprintf(tp, sizeof(tp), "%.0f ч./сек", idx_cps);
                std::snprintf(
                    det,
                    sizeof(det),
                    "%zu рег. (%.1f МиБ), всего %zu ч., в тесте %zu ч.",
                    reg_files.size(),
                    mca_mb,
                    all_chunks.size(),
                    target_chunks.size());
                push_row({"1. Индексация (.mca)", t1_ms, tp, det});
            }

            // -----------------------------------------------------------------
            // 2. Холодное чтение и декодирование Anvil / NBT (Read-Only)
            // -----------------------------------------------------------------
            set_stage(1, "2/6: Холодный декодер Anvil / NBT (" + std::to_string(target_chunks.size()) + " ч.)...");
            const std::uint64_t rss_before_decode = get_process_rss_bytes();
            const auto t2_0 = std::chrono::steady_clock::now();
            std::vector<mmep::world::ChunkPos> loaded_list;
            loaded_list.reserve(target_chunks.size());
            std::size_t total_be = 0;
            std::size_t total_entities = 0;
            std::size_t total_sections = 0;
            std::size_t decode_errors = 0;

            for (const auto& cp : target_chunks) {
                if (cancel.load()) {
                    fail("Бенчмарк отменён пользователем.");
                    return;
                }
                auto ch = sess.get_chunk_shared(cp);
                if (ch && ch.value() != nullptr) {
                    const auto& c = *ch.value();
                    total_be += c.block_entities.size();
                    total_entities += c.entities.size();
                    total_sections += c.sections.size();
                    loaded_list.push_back(cp);
                } else {
                    ++decode_errors;
                }
            }
            const double t2_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t2_0).count();
            const std::uint64_t rss_after_decode = get_process_rss_bytes();
            if (loaded_list.empty()) {
                fail("Не удалось декодировать ни одного чанка выбранной области.");
                return;
            }
            const double dec_cps = (static_cast<double>(loaded_list.size()) * 1000.0) / std::max(0.1, t2_ms);
            const double approx_read_mb = mca_mb * (static_cast<double>(loaded_list.size()) / std::max(1.0, static_cast<double>(all_chunks.size())));
            const double dec_mbs = approx_read_mb / std::max(0.0001, t2_ms / 1000.0);
            const std::size_t unique_states = sess.block_interner().size();
            {
                char tp[64], det[192];
                std::snprintf(tp, sizeof(tp), "%.0f ч./с (~%.1f МиБ/с)", dec_cps, dec_mbs);
                const double rss_mib = static_cast<double>(rss_after_decode) / (1024.0 * 1024.0);
                const std::int64_t delta_mib = static_cast<std::int64_t>(rss_after_decode / (1024ULL * 1024ULL)) -
                                               static_cast<std::int64_t>(rss_before_decode / (1024ULL * 1024ULL));
                std::snprintf(
                    det,
                    sizeof(det),
                    "%zu ч. (%zu секц.), %zu сост., BE:%zu, Ent:%zu, RAM %.0f МиБ (%+lld)%s",
                    loaded_list.size(),
                    total_sections,
                    unique_states,
                    total_be,
                    total_entities,
                    rss_mib,
                    static_cast<long long>(delta_mib),
                    decode_errors > 0 ? " [пропущено битых]" : "");
                push_row({"2. Декодер Anvil / NBT", t2_ms, tp, det});
            }

            // -----------------------------------------------------------------
            // Подготовка реального Asset VFS (открытой сессии или custom_mods_dir)
            // -----------------------------------------------------------------
            std::shared_ptr<mmep::assets::AssetVfs> local_vfs_holder;
            std::string vfs_desc;
            if (open_vfs_copy != nullptr) {
                local_vfs_holder = open_vfs_copy;
                vfs_desc = "активный VFS карты (" + std::to_string(open_vfs_copy->indexed_file_count()) + " ф.)";
            } else {
                auto temp_vfs = std::make_shared<mmep::assets::AssetVfs>();
                mmep::assets::AssetProfile prof{};
                prof.vanilla_client_jar = base_jar;
                prof.resource_packs = base_rps;
                if (!custom_mods_dir.empty()) {
                    const auto mfiles = scan_mod_files_in_dir(custom_mods_dir);
                    for (std::size_t i = 0; i < mfiles.size(); ++i) {
                        mmep::assets::SourceDescriptor d{};
                        d.id = "bench_mod_" + std::to_string(i);
                        d.display_name = mmep::io::path_to_utf8(mfiles[i].filename());
                        d.layer = mmep::assets::SourceLayer::Mod;
                        d.path = mfiles[i];
                        d.enabled = true;
                        d.order_in_layer = static_cast<int>(i);
                        prof.mods.push_back(std::move(d));
                    }
                    vfs_desc = "client.jar + папка модов (" + std::to_string(prof.mods.size()) + " мод.)";
                } else {
                    prof.mods = base_global_mods;
                    vfs_desc = base_jar.empty()
                        ? "процедурный (без client.jar)"
                        : ("общий VFS (" + std::to_string(prof.mods.size()) + " мод.)");
                }
                (void)mmep::assets::apply_profile_to_vfs(prof, *temp_vfs);
                local_vfs_holder = std::move(temp_vfs);
            }

            mmep::mesher::ChunkGridSnapshot snap{};
            snap.block_interner = &sess.block_interner();
            snap.biome_interner = &sess.biome_interner();
            for (const auto& cp : loaded_list) {
                if (auto ch = sess.find_loaded_chunk_shared(cp)) {
                    snap.chunks.emplace(cp, std::move(ch));
                }
            }

            const mmep::assets::AssetVfs& active_vfs = *local_vfs_holder;
            mmep::assets::ModelResolver models(active_vfs);
            mmep::assets::TextureRegistry textures(active_vfs);
            mmep::assets::BiomeColorRegistry biomes(active_vfs);

            const std::int32_t min_y = sess.min_valid_y();
            const std::int32_t max_y = sess.max_valid_y();

            mmep::mesher::MeshOptions mopt{};
            mopt.face_culling = true;
            mopt.surface_only = req_surface;
            mopt.include_fluids = true;
            mopt.include_entities = true;
            mopt.biome_blend_radius = 1;

            // Прогрев кэша моделей/текстур на 1-м чанке
            {
                const auto cp0 = loaded_list.front();
                (void)mmep::mesher::mesh_snapshot_box(
                    snap, models, textures, biomes,
                    {cp0.x * 16, min_y, cp0.z * 16},
                    {cp0.x * 16 + 15, max_y, cp0.z * 16 + 15},
                    mopt);
            }

            // -----------------------------------------------------------------
            // 3. 3D-мешер CPU (1 поток vs N потоков) на реальных чанках и VFS
            // -----------------------------------------------------------------
            set_stage(2, "3/6: 3D-мешер CPU (1 пот. vs " + std::to_string(req_threads) + " пот., реальный VFS)...");
            const std::size_t st_sample = std::min<std::size_t>(loaded_list.size(), 24);
            const auto t3_st0 = std::chrono::steady_clock::now();
            for (std::size_t i = 0; i < st_sample; ++i) {
                if (cancel.load()) {
                    fail("Бенчмарк отменён пользователем.");
                    return;
                }
                const auto cp = loaded_list[i];
                (void)mmep::mesher::mesh_snapshot_box(
                    snap, models, textures, biomes,
                    {cp.x * 16, min_y, cp.z * 16},
                    {cp.x * 16 + 15, max_y, cp.z * 16 + 15},
                    mopt);
            }
            const double t3_st_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t3_st0).count();
            const double st_cps = (static_cast<double>(std::max<std::size_t>(1, st_sample)) * 1000.0) / std::max(0.1, t3_st_ms);

            std::atomic<std::size_t> next_idx{0};
            std::atomic<std::uint64_t> mt_tris{0};
            std::atomic<std::uint64_t> mt_missing_models{0};
            const auto t3_mt0 = std::chrono::steady_clock::now();
            {
                std::vector<std::thread> pool;
                pool.reserve(req_threads);
                for (unsigned t = 0; t < req_threads; ++t) {
                    pool.emplace_back([&]() {
                        while (!cancel.load()) {
                            const std::size_t idx = next_idx.fetch_add(1);
                            if (idx >= loaded_list.size()) break;
                            const auto cp = loaded_list[idx];
                            auto r = mmep::mesher::mesh_snapshot_box(
                                snap, models, textures, biomes,
                                {cp.x * 16, min_y, cp.z * 16},
                                {cp.x * 16 + 15, max_y, cp.z * 16 + 15},
                                mopt);
                            if (r) {
                                mt_tris.fetch_add(r.value().stats.total_triangles);
                                mt_missing_models.fetch_add(r.value().stats.missing_model_blocks);
                            }
                        }
                    });
                }
                for (auto& th : pool) th.join();
            }
            if (cancel.load()) {
                fail("Бенчмарк отменён пользователем.");
                return;
            }
            const double t3_mt_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t3_mt0).count();
            const double mt_cps = (static_cast<double>(loaded_list.size()) * 1000.0) / std::max(0.1, t3_mt_ms);
            const double mt_mtris_s = (static_cast<double>(mt_tris.load()) / 1'000'000.0) / std::max(0.0001, t3_mt_ms / 1000.0);
            const double speedup = mt_cps / std::max(0.1, st_cps);
            {
                char tp[64], det[192];
                std::snprintf(tp, sizeof(tp), "%.2f M треуг./с (%.0f ч./с)", mt_mtris_s, mt_cps);
                const auto miss = mt_missing_models.load();
                std::snprintf(
                    det,
                    sizeof(det),
                    "%.2fM треуг., ускор. %.2fx (%u пот.)%s%s",
                    static_cast<double>(mt_tris.load()) / 1'000'000.0,
                    speedup,
                    req_threads,
                    req_surface ? ", поверхн." : "",
                    miss > 0 ? (", без модели: " + std::to_string(miss)).c_str() : "");
                push_row({"3. 3D-мешер CPU (1T/MT)", t3_mt_ms, tp, det});
            }

            // -----------------------------------------------------------------
            // 4. Построение 2D-карты (WorldMap2D)
            // -----------------------------------------------------------------
            set_stage(3, "4/6: Рендер 2D-карты реального мира...");
            mmep::render::Map2DBuildOptions map_opt{};
            map_opt.max_chunks_per_axis = 256;
            map_opt.fit_all_chunks_adaptive = true;
            const auto t4_0 = std::chrono::steady_clock::now();
            auto map_res = mmep::render::build_world_map_2d(
                sess, loaded_list, models, textures, biomes, map_opt, &cancel);
            const double t4_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t4_0).count();
            if (cancel.load()) {
                fail("Бенчмарк отменён пользователем.");
                return;
            }
            const double map_cps = (static_cast<double>(loaded_list.size()) * 1000.0) / std::max(0.1, t4_ms);
            {
                char tp[64], det[128];
                std::snprintf(tp, sizeof(tp), "%.0f ч./сек", map_cps);
                if (map_res) {
                    std::snprintf(
                        det,
                        sizeof(det),
                        "%dx%d px (%zu ч.)",
                        map_res.value().width,
                        map_res.value().height,
                        map_res.value().chunks_rendered);
                } else {
                    std::snprintf(det, sizeof(det), "ошибка: %s", map_res.error().message.c_str());
                }
                push_row({"4. Рендер 2D-карты", t4_ms, tp, det});
            }

            // -----------------------------------------------------------------
            // 5. Реальный экспорт GLB + атлас текстур центрального участка 4×4 ч. в /tmp
            // -----------------------------------------------------------------
            set_stage(4, "5/6: Экспорт GLB + атлас в /tmp (удаляется сразу)...");
            const auto c0 = loaded_list.front(); // ближайший к центру реальный чанк
            const mmep::world::BlockPos glb_lo{(c0.x - 1) * 16, min_y, (c0.z - 1) * 16};
            const mmep::world::BlockPos glb_hi{(c0.x + 2) * 16 + 15, max_y, (c0.z + 2) * 16 + 15};
            const auto t5_0 = std::chrono::steady_clock::now();
            mmep::mesher::MeshOptions exp_mopt = mopt;
            exp_mopt.deduplicate_double_sided_faces = true;
            auto exp_mesh = mmep::mesher::mesh_snapshot_box(
                snap, models, textures, biomes, glb_lo, glb_hi, exp_mopt);
            std::uint64_t glb_bytes = 0;
            std::uint64_t glb_tris = 0;
            std::size_t glb_tex = 0;
            if (exp_mesh) {
                glb_tex = exp_mesh.value().texture_ids.size();
                std::error_code mk_ec;
                std::filesystem::create_directories(tmp_root, mk_ec);
                mmep::exporter::GlbExportOptions gopt{};
                gopt.embed_textures = true;
                gopt.atlas_gutter_px = 4;
                auto gres = mmep::exporter::export_mesh_to_glb(exp_mesh.value(), textures, glb_path, gopt);
                if (gres) {
                    glb_bytes = gres.value().glb_bytes;
                    glb_tris = gres.value().triangles_written;
                }
            }
            const double t5_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t5_0).count();
            cleanup_tmp();

            const double glb_mb = static_cast<double>(glb_bytes) / (1024.0 * 1024.0);
            const double glb_mbs = glb_mb / std::max(0.0001, t5_ms / 1000.0);
            {
                char tp[64], det[128];
                std::snprintf(tp, sizeof(tp), "%.1f МиБ/сек", glb_mbs);
                std::snprintf(
                    det,
                    sizeof(det),
                    "4x4 ч. (64x64), %.2f МиБ, %llu треуг., %zu текс.",
                    glb_mb,
                    static_cast<unsigned long long>(glb_tris),
                    glb_tex);
                push_row({"5. Экспорт GLB (/tmp)", t5_ms, tp, det});
            }

            // Заголовок отчёта
            std::ostringstream hdr;
            hdr << "=== MMEP Real-Map Benchmark (Read-Only) ===\n";
            hdr << "World: " << summary.level_name << " [" << target_dim_id << "] | MC: "
                << summary.mc_version_label << " (DV " << summary.data_version << ")\n";
            hdr << "Tested Chunks: " << loaded_list.size() << " / " << all_chunks.size()
                << " | Threads: " << req_threads << " | VFS: " << vfs_desc << "\n";
            hdr << "System: RAM " << ram_mib << " MiB | GPU: "
                << (hw_gpu.device_name.empty() ? gpu_label : hw_gpu.device_name)
                << " (" << (hw_gpu.dedicated_vram_bytes / (1024ULL * 1024ULL)) << " MiB VRAM)\n";

            char head[220];
            std::snprintf(
                head,
                sizeof(head),
                "%s (%s) — %zu ч. | Ускорение CPU: %.2fx (%u пот.)",
                summary.level_name.c_str(),
                summary.mc_version_label.c_str(),
                loaded_list.size(),
                speedup,
                req_threads);

            {
                std::lock_guard lock(mutex);
                report_header = hdr.str();
                summary_headline = head;
                mt_speedup = speedup;
                if (want_gpu) {
                    progress_step = 5;
                    current_stage = "6/6: Живой GPU-замер в 3D-вьюпорте (360° облет, 2.5 с)...";
                    cpu_done_pending_gpu = true;
                } else {
                    rows.push_back({
                        "6. Живой GPU-рендер",
                        0.0,
                        "—",
                        use_open_world
                            ? "Выключено или 3D-сцена не загружена (перейдите в 3D для замера FPS/VRAM)"
                            : "Доступно для открытой 3D-карты во вьюпорте"
                    });
                    progress_step = 6;
                    current_stage = "Готово (Read-Only)";
                    has_result = true;
                    rebuild_clipboard_report_locked();
                }
            }
            running.store(false);
        });
    }
};

BenchUiRunner& get_bench_runner() {
    static BenchUiRunner s_runner;
    return s_runner;
}

} // namespace

void draw_benchmark_modal(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    const UiColors& colors) {
    auto& br = get_bench_runner();
    br.join_if_done();

    if (state.show_benchmark_modal) {
        ImGui::OpenPopup("Бенчмарк реальной карты MMEP");
        state.show_benchmark_modal = false;
        br.source_mode = (state.session != nullptr) ? 0 : 1;
    }

    // Синхронизация этапа 6 (живой GPU-облёт на главном потоке)
    {
        bool start_gpu_now = false;
        {
            std::lock_guard lock(br.mutex);
            if (br.cpu_done_pending_gpu && !state.gpu_bench.active && !state.gpu_bench.completed) {
                br.cpu_done_pending_gpu = false;
                start_gpu_now = true;
            }
        }
        if (start_gpu_now) {
            if (state.active_doc_idx >= 0 && state.has_loaded_3d_scene) {
                auto& gb = state.gpu_bench;
                gb = GpuBenchmarkState{};
                gb.active = true;
                gb.duration_sec = 2.5;
                gb.saved_viewport_mode = state.viewport_mode;
                gb.saved_camera = state.camera;
                if (state.viewport_mode == ViewportMode::Map2D) {
                    state.set_viewport_mode(ViewportMode::Perspective3D);
                }
                gb.orbit_base_yaw = (state.camera.mode() == mmep::render::CameraMode::TopDownOrtho)
                    ? state.camera.top_down_yaw_deg()
                    : state.camera.yaw_deg();
                gb.orbit_base_pitch = state.camera.pitch_deg();
            } else {
                std::lock_guard lock(br.mutex);
                br.rows.push_back({
                    "6. Живой GPU-рендер",
                    0.0,
                    "—",
                    "3D-сцена не загружена — пропуск GPU-этапа"
                });
                br.progress_step = 6;
                br.current_stage = "Готово (Read-Only)";
                br.has_result = true;
                br.rebuild_clipboard_report_locked();
            }
        }
        if (state.gpu_bench.completed) {
            const auto gb = state.gpu_bench;
            state.gpu_bench.completed = false;
            std::lock_guard lock(br.mutex);
            if (gb.cancelled) {
                br.error_msg = "GPU-этап отменён пользователем (камера восстановлена).";
                br.current_stage = "Остановлено";
            } else {
                char tp[64], det[192];
                std::snprintf(tp, sizeof(tp), "%.1f FPS (1%% Low: %.1f)", gb.avg_fps, gb.p1_low_fps);
                std::snprintf(
                    det,
                    sizeof(det),
                    "%.2f мс/кадр (%zu к., %ux%u, %s %s) | %.2fM треуг. | VRAM %.1f МиБ | RAM %.0f МиБ",
                    gb.avg_frame_ms,
                    gb.frame_count,
                    gb.viewport_w,
                    gb.viewport_h,
                    gb.driver_name.c_str(),
                    gb.present_mode.c_str(),
                    static_cast<double>(gb.triangles) / 1'000'000.0,
                    static_cast<double>(gb.vram_bytes) / (1024.0 * 1024.0),
                    static_cast<double>(gb.rss_bytes) / (1024.0 * 1024.0));
                br.rows.push_back({
                    "6. Живой GPU-рендер",
                    gb.duration_sec * 1000.0,
                    tp,
                    det
                });
                br.progress_step = 6;
                br.current_stage = "Готово (Read-Only CPU + GPU)";
                br.has_result = true;
                br.rebuild_clipboard_report_locked();
            }
        }
    }

    ImGui::SetNextWindowSize(ImVec2(820.0f, 590.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(680.0f, 460.0f), ImVec2(1280.0f, 940.0f));
    bool open = true;
    if (!ImGui::BeginPopupModal("Бенчмарк реальной карты MMEP", &open, ImGuiWindowFlags_NoCollapse)) {
        return;
    }

    const bool cpu_running = br.running.load();
    const bool gpu_running = state.gpu_bench.active;
    const bool is_running = cpu_running || gpu_running;

    if (!open && !is_running) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }

    if (state.session == nullptr && br.source_mode == 0) {
        br.source_mode = 1;
    }
    br.refresh_disk_world_cache(state.benchmark_custom_world_dir);

    const unsigned hw_threads = std::max(1U, std::thread::hardware_concurrency());
    const auto hw_gpu = query_gpu_hardware_info();
    const std::uint64_t ram_mib = query_total_system_ram_bytes() / (1024ULL * 1024ULL);

    ImGui::TextWrapped(
        "Реальный Read-Only бенчмарк движка MMEP (CPU + GPU) на настоящем мире Minecraft с реальными "
        ".mca регионами, client.jar, модами и ресурспаками. Исходный мир НЕ изменяется (0 байт записи, "
        "временный .glb создаётся в /tmp и сразу удаляется).");
    ImGui::TextDisabled(
        "Система: CPU %u пот. | RAM %llu МиБ | GPU: %s (%llu МиБ VRAM, %s / %s)",
        hw_threads,
        static_cast<unsigned long long>(ram_mib),
        hw_gpu.device_name.empty() ? state.active_gpu_driver.c_str() : hw_gpu.device_name.c_str(),
        static_cast<unsigned long long>(hw_gpu.dedicated_vram_bytes / (1024ULL * 1024ULL)),
        state.active_gpu_driver.c_str(),
        state.active_present_mode_label.c_str());

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::BeginDisabled(is_running);

    // Выбор источника мира
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Источник:");
    ImGui::SameLine(0.0f, 8.0f);
    ImGui::BeginDisabled(state.session == nullptr);
    if (draw_icon_small_button(UiIcon::World, "Текущая открытая карта", colors, br.source_mode == 0)) {
        br.source_mode = 0;
    }
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, 4.0f);
    if (draw_icon_small_button(UiIcon::Folder, "Папка мира на диске...", colors, br.source_mode == 1)) {
        br.source_mode = 1;
        if (state.benchmark_custom_world_dir.empty()) {
            open_native_dialog(window, state, DialogAction::SelectBenchmarkWorldFolder);
        }
    }

    if (br.source_mode == 0 && state.session != nullptr) {
        const auto gstats = renderer.scene_stats();
        const std::size_t active_mods =
            state.local_mods.size() + (state.session_isolate_global_assets ? 0 : state.asset_profile.mods.size());
        const std::size_t active_rps =
            state.local_resource_packs.size() + (state.session_isolate_global_assets ? 0 : state.asset_profile.resource_packs.size());
        ImGui::TextColored(
            colors.accent_hover,
            "Карта: %s [%s] | MC: %s | Регионов: %zu | VFS: м.%zu, п.%zu | 3D на GPU: %zu ч.",
            state.world_summary.level_name.c_str(),
            state.session->dimension().id.c_str(),
            state.world_summary.mc_version_label.c_str(),
            state.world_region_files.size(),
            active_mods,
            active_rps,
            gstats.chunk_count);
    } else {
        // Выбор произвольной папки реального мира и (опционально) папки модов
        if (draw_icon_small_button(UiIcon::Folder, "Выбрать мир...", colors, state.benchmark_custom_world_dir.empty())) {
            open_native_dialog(window, state, DialogAction::SelectBenchmarkWorldFolder);
        }
        ImGui::SameLine(0.0f, 6.0f);
        if (state.benchmark_custom_world_dir.empty()) {
            ImGui::TextColored(colors.status_warn, "Папка мира не выбрана");
        } else {
            ImGui::TextColored(colors.status_ok, "%s", mmep::io::path_to_utf8(state.benchmark_custom_world_dir).c_str());
        }

        if (!br.disk_dimensions.empty()) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Измерение:");
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::SetNextItemWidth(220.0f);
            if (br.disk_dim_idx >= static_cast<int>(br.disk_dimensions.size())) br.disk_dim_idx = 0;
            if (ImGui::BeginCombo("##BenchDiskDim", br.disk_dimensions[static_cast<std::size_t>(br.disk_dim_idx)].id.c_str())) {
                for (int di = 0; di < static_cast<int>(br.disk_dimensions.size()); ++di) {
                    const auto& d = br.disk_dimensions[static_cast<std::size_t>(di)];
                    if (ImGui::Selectable(d.id.c_str(), di == br.disk_dim_idx)) {
                        br.disk_dim_idx = di;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine(0.0f, 10.0f);
        }
        if (draw_icon_small_button(UiIcon::ModPuzzle, "Папка модов (опц.)...", colors)) {
            open_native_dialog(window, state, DialogAction::SelectBenchmarkModsFolder);
        }
        if (!state.benchmark_custom_mods_dir.empty()) {
            ImGui::SameLine(0.0f, 4.0f);
            ImGui::TextDisabled("%s", mmep::io::path_to_utf8(state.benchmark_custom_mods_dir.filename()).c_str());
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton("×##ClearBenchMods")) {
                state.benchmark_custom_mods_dir.clear();
            }
        }
    }

    ImGui::Spacing();

    // Параметры области и потоков
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Область:");
    ImGui::SameLine(0.0f, 6.0f);
    static constexpr const char* kAreaLabels[] = {
        "R=4 (~81 ч.)", "R=8 (~289 ч.)", "R=16 (~1089 ч.)", "Выделение", "Вся карта (до 2048)"
    };
    for (int ai = 0; ai < 5; ++ai) {
        if (ai == 3 && (br.source_mode != 0 || state.session == nullptr)) continue;
        const bool act = (br.area_mode == ai);
        if (act) ImGui::PushStyleColor(ImGuiCol_Button, colors.accent_subtle);
        char lbl[48];
        std::snprintf(lbl, sizeof(lbl), "%s##BenchArea_%d", kAreaLabels[ai], ai);
        if (ImGui::SmallButton(lbl)) br.area_mode = ai;
        if (act) ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 4.0f);
    }
    ImGui::NewLine();

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Потоки:");
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::SetNextItemWidth(105.0f);
    ImGui::SliderInt("##BenchThr", &br.threads_count, 0, static_cast<int>(std::min(hw_threads, 32U)),
                     br.threads_count == 0 ? "Авто" : "%d пот.");
    ImGui::SameLine(0.0f, 10.0f);
    ImGui::Checkbox("Только поверхность", &br.surface_only);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Ускоряет 3D-мешер (отсекает глубокие пещеры, как в режиме Обзора больших карт)");
    }
    ImGui::SameLine(0.0f, 10.0f);
    const bool can_gpu = (br.source_mode == 0 && state.session != nullptr && state.has_loaded_3d_scene);
    ImGui::BeginDisabled(!can_gpu);
    ImGui::Checkbox("GPU-замер (360°)", &br.include_gpu_pass);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s",
            can_gpu
                ? "Плавно прокрутит 3D-камеру на 360° за 2.5с (замер Avg FPS, 1% Low, VRAM), затем восстановит камеру"
                : "Откройте карту и загрузите 3D-сцену во вьюпорте, чтобы измерить реальный GPU FPS и VRAM");
    }

    const bool can_start =
        (br.source_mode == 0 && state.session != nullptr) ||
        (br.source_mode == 1 && !state.benchmark_custom_world_dir.empty());
    ImGui::SameLine(0.0f, 12.0f);
    ImGui::BeginDisabled(!can_start);
    if (draw_icon_button(UiIcon::Refresh, "Запустить замер", colors, true, ImVec2(160.0f, 26.0f))) {
        br.start(state);
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    if (is_running) {
        ImGui::SameLine(0.0f, 8.0f);
        if (draw_icon_button(UiIcon::Stop, "Стоп", colors, false, ImVec2(76.0f, 26.0f))) {
            br.cancel.store(true);
            if (state.gpu_bench.active) {
                state.gpu_bench.cancelled = true;
            }
        }
    }

    ImGui::Spacing();

    // Копия состояния под мьютексом
    int p_step = 0, p_tot = 6;
    bool done = false;
    std::string stg, err, clip, headline;
    std::vector<BenchStageRow> rows_copy;
    {
        std::lock_guard lock(br.mutex);
        p_step = br.progress_step;
        p_tot = std::max(1, br.progress_total);
        done = br.has_result;
        stg = br.current_stage;
        err = br.error_msg;
        clip = br.clipboard_report;
        headline = br.summary_headline;
        rows_copy = br.rows;
    }

    if (is_running) {
        ImGui::TextColored(colors.accent, "%s", stg.c_str());
        float frac = static_cast<float>(p_step) / static_cast<float>(p_tot);
        if (gpu_running) {
            frac = (5.0f + static_cast<float>(std::clamp(state.gpu_bench.elapsed_sec / std::max(0.5, state.gpu_bench.duration_sec), 0.0, 1.0))) / 6.0f;
        }
        ImGui::ProgressBar(frac, ImVec2(-1.0f, 0.0f));
        ImGui::Spacing();
    } else if (!err.empty()) {
        ImGui::TextColored(colors.status_err, "%s", err.c_str());
        ImGui::Spacing();
    } else if (done) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 7.0f));
        if (ImGui::BeginChild("##BenchSummaryBanner", ImVec2(-1.0f, 0.0f),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(colors.status_ok, "%s", headline.c_str());
            ImGui::SameLine();
            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 10.0f, ImGui::GetWindowContentRegionMax().x - 165.0f));
            if (draw_icon_small_button(UiIcon::Copy, "Копировать отчёт", colors, true)) {
                SDL_SetClipboardText(clip.c_str());
                state.log_status(StatusSeverity::Success, "Отчёт бенчмарка карты скопирован в буфер обмена.");
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    const float tbl_h = std::max(175.0f, ImGui::GetContentRegionAvail().y - 36.0f);
    if (ImGui::BeginTable(
            "##BenchResultsTbl",
            4,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
            ImVec2(-1.0f, tbl_h))) {
        ImGui::TableSetupColumn("Этап", ImGuiTableColumnFlags_WidthFixed, 175.0f);
        ImGui::TableSetupColumn("Время", ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn("Производительность", ImGuiTableColumnFlags_WidthFixed, 185.0f);
        ImGui::TableSetupColumn("Подробности", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        for (const auto& r : rows_copy) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(r.stage.c_str());
            ImGui::TableSetColumnIndex(1);
            if (state.fonts.mono != nullptr) ImGui::PushFont(state.fonts.mono);
            if (r.elapsed_ms > 0.0) {
                ImGui::Text("%.1f мс", r.elapsed_ms);
            } else {
                ImGui::TextDisabled("—");
            }
            ImGui::TableSetColumnIndex(2);
            ImGui::TextColored(colors.accent_hover, "%s", r.throughput.c_str());
            if (state.fonts.mono != nullptr) ImGui::PopFont();
            ImGui::TableSetColumnIndex(3);
            ImGui::TextDisabled("%s", r.details.c_str());
        }
        if (rows_copy.empty() && !is_running) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextDisabled("Выберите карту и нажмите «Запустить замер».");
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    ImGui::BeginDisabled(is_running);
    ImGui::SetCursorPosX(std::max(0.0f, ImGui::GetWindowContentRegionMax().x - 110.0f));
    if (ImGui::Button("Закрыть", ImVec2(110.0f, 0.0f))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();

    ImGui::EndPopup();
}

} // namespace mmep::desktop
