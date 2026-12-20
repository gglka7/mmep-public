// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_benchmark.hpp"

#include "app_logging.hpp"
#include "ui_icons.hpp"

#include "mmep/assets/asset_vfs.hpp"
#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/export/glb_exporter.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/mesher/world_mesher.hpp"
#include "mmep/render/world_map_2d.hpp"
#include "mmep/world/region_file.hpp"
#include "mmep/world/world_generator.hpp"
#include "mmep/world/world_session.hpp"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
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

struct BenchUiRunner {
    std::mutex mutex;
    std::thread worker;
    std::atomic<bool> running{false};
    std::atomic<bool> cancel{false};

    int chunks_count = 64;
    int threads_count = 0; // 0 = auto

    int progress_step = 0;
    int progress_total = 6;
    std::string current_stage;
    std::string error_msg;
    bool has_result = false;
    int overall_score = 0;
    double mt_speedup = 1.0;
    unsigned used_threads = 1;
    bool used_vanilla_jar = false;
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

    void start(const AppState& state) {
        join_if_done();
        if (running.load()) {
            return;
        }
        cancel.store(false);
        running.store(true);

        const int req_chunks = std::clamp(chunks_count, 16, 256);
        const unsigned hw_threads = std::max(1U, std::thread::hardware_concurrency());
        const unsigned req_threads = (threads_count > 0)
            ? static_cast<unsigned>(std::clamp(threads_count, 1, 64))
            : hw_threads;
        const std::shared_ptr<mmep::assets::AssetVfs> vfs_copy = state.vfs;
        const bool has_jar = state.has_vanilla_client_loaded();
        const std::string gpu_label = state.active_gpu_driver;
        const auto hw_gpu = query_gpu_hardware_info();
        const std::uint64_t ram_mib = query_total_system_ram_bytes() / (1024ULL * 1024ULL);

        {
            std::lock_guard lock(mutex);
            progress_step = 0;
            progress_total = 6;
            current_stage = "Подготовка временной площадки...";
            error_msg.clear();
            has_result = false;
            overall_score = 0;
            mt_speedup = 1.0;
            used_threads = req_threads;
            used_vanilla_jar = has_jar;
            rows.clear();
            clipboard_report.clear();
        }

        worker = std::thread([this, req_chunks, req_threads, vfs_copy, has_jar, gpu_label, hw_gpu, ram_mib]() {
            const auto run_id = static_cast<std::uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            const std::filesystem::path tmp_root =
                std::filesystem::temp_directory_path() / ("mmep_perf_bench_" + std::to_string(run_id));
            const std::filesystem::path world_dir = tmp_root / "world";
            const std::filesystem::path glb_path = tmp_root / "export_bench.glb";

            auto cleanup = [&]() {
                std::error_code ec;
                std::filesystem::remove_all(tmp_root, ec);
            };
            auto set_stage = [&](int step, std::string msg) {
                std::lock_guard lock(mutex);
                progress_step = step;
                current_stage = std::move(msg);
            };
            auto fail = [&](std::string err) {
                cleanup();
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

            // 1. Генерация и запись Anvil (.mca + Zlib)
            set_stage(0, "1/6: Генерация и сжатие Anvil (.mca + Zlib)...");
            mmep::world::BenchWorldOptions wopt{};
            wopt.output_dir = world_dir;
            wopt.preset = "standard";
            wopt.chunks = req_chunks;
            wopt.seed = 202604ULL;
            const auto t1_0 = std::chrono::steady_clock::now();
            auto gen_res = mmep::world::generate_bench_world(wopt);
            const double t1_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t1_0).count();
            if (!gen_res) {
                fail("Ошибка генерации стенда: " + gen_res.error().message);
                return;
            }
            if (cancel.load()) {
                fail("Бенчмарк отменён пользователем.");
                return;
            }
            const std::size_t actual_chunks = std::max<std::size_t>(1, gen_res.value().chunks_written);
            const double gen_cps = (static_cast<double>(actual_chunks) * 1000.0) / std::max(0.1, t1_ms);
            {
                char tp[64], det[96];
                std::snprintf(tp, sizeof(tp), "%.0f ч./сек", gen_cps);
                std::snprintf(det, sizeof(det), "%zu чанков (%zu рег., Zlib)", actual_chunks, gen_res.value().regions_written);
                push_row({"1. Запись Anvil (.mca)", t1_ms, tp, det});
            }

            // 2. Холодное чтение и декодирование Anvil / NBT
            set_stage(1, "2/6: Холодное чтение и декодер Anvil / NBT...");
            mmep::world::WorldSessionOptions sopt{};
            sopt.read_only = false;
            sopt.safe_copy_mode = false;
            auto sess_res = mmep::world::WorldSession::open(world_dir, "minecraft:overworld", sopt);
            if (!sess_res) {
                fail("Ошибка открытия стенда: " + sess_res.error().message);
                return;
            }
            auto& sess = *sess_res.value();
            std::vector<mmep::world::ChunkPos> all_chunks;
            for (const auto& rf : mmep::world::list_region_files(sess.dimension().region_dir)) {
                if (auto keys = mmep::world::list_region_chunks(rf.path)) {
                    for (const auto& k : keys.value()) {
                        all_chunks.push_back(mmep::world::ChunkPos{
                            rf.pos.x * 32 + k.local_x,
                            rf.pos.z * 32 + k.local_z,
                        });
                    }
                }
            }
            const auto t2_0 = std::chrono::steady_clock::now();
            std::size_t decoded_cnt = 0;
            std::vector<mmep::world::ChunkPos> loaded_list;
            loaded_list.reserve(all_chunks.size());
            for (const auto& cp : all_chunks) {
                if (cancel.load()) {
                    fail("Бенчмарк отменён пользователем.");
                    return;
                }
                auto ch = sess.get_chunk_shared(cp);
                if (ch && ch.value() != nullptr) {
                    ++decoded_cnt;
                    loaded_list.push_back(cp);
                }
            }
            const double t2_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t2_0).count();
            const double dec_cps = (static_cast<double>(std::max<std::size_t>(1, decoded_cnt)) * 1000.0) / std::max(0.1, t2_ms);
            {
                char tp[64], det[96];
                std::snprintf(tp, sizeof(tp), "%.0f ч./сек", dec_cps);
                std::snprintf(det, sizeof(det), "%zu чанков декодировано с диска", decoded_cnt);
                push_row({"2. Декодер Anvil / NBT", t2_ms, tp, det});
            }

            // Подготовка общего lock-free снапшота для мешера
            mmep::mesher::ChunkGridSnapshot snap{};
            snap.block_interner = &sess.block_interner();
            snap.biome_interner = &sess.biome_interner();
            for (const auto& cp : loaded_list) {
                if (auto ch = sess.find_loaded_chunk_shared(cp)) {
                    snap.chunks.emplace(cp, std::move(ch));
                }
            }

            mmep::assets::AssetVfs empty_vfs;
            const mmep::assets::AssetVfs& active_vfs = (vfs_copy != nullptr) ? *vfs_copy : empty_vfs;
            mmep::assets::ModelResolver models(active_vfs);
            mmep::assets::TextureRegistry textures(active_vfs);
            mmep::assets::BiomeColorRegistry biomes(active_vfs);

            mmep::mesher::MeshOptions mopt{};
            mopt.face_culling = true;
            mopt.surface_only = false;
            mopt.include_fluids = true;
            mopt.include_entities = true;
            mopt.biome_blend_radius = 1;

            // Прогрев кэша моделей/текстур на 1 чанке
            if (!loaded_list.empty()) {
                const auto cp0 = loaded_list.front();
                (void)mmep::mesher::mesh_snapshot_box(
                    snap, models, textures, biomes,
                    {cp0.x * 16, 0, cp0.z * 16}, {cp0.x * 16 + 15, 112, cp0.z * 16 + 15}, mopt);
            }

            // 3. Однопоточный vs Многопоточный 3D-мешер CPU
            set_stage(2, "3/6: 3D-мешер CPU (1 поток vs " + std::to_string(req_threads) + " пот.)...");
            const std::size_t st_sample = std::min<std::size_t>(loaded_list.size(), 16);
            std::uint64_t st_tris = 0;
            const auto t3_st0 = std::chrono::steady_clock::now();
            for (std::size_t i = 0; i < st_sample; ++i) {
                if (cancel.load()) {
                    fail("Бенчмарк отменён пользователем.");
                    return;
                }
                const auto cp = loaded_list[i];
                auto r = mmep::mesher::mesh_snapshot_box(
                    snap, models, textures, biomes,
                    {cp.x * 16, 0, cp.z * 16}, {cp.x * 16 + 15, 112, cp.z * 16 + 15}, mopt);
                if (r) st_tris += r.value().stats.total_triangles;
            }
            const double t3_st_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t3_st0).count();
            const double st_cps = (static_cast<double>(std::max<std::size_t>(1, st_sample)) * 1000.0) / std::max(0.1, t3_st_ms);

            std::atomic<std::size_t> next_idx{0};
            std::atomic<std::uint64_t> mt_tris{0};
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
                                {cp.x * 16, 0, cp.z * 16}, {cp.x * 16 + 15, 112, cp.z * 16 + 15}, mopt);
                            if (r) mt_tris.fetch_add(r.value().stats.total_triangles);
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
            const double mt_cps = (static_cast<double>(std::max<std::size_t>(1, loaded_list.size())) * 1000.0) / std::max(0.1, t3_mt_ms);
            const double mt_mtris_s = (static_cast<double>(mt_tris.load()) / 1'000'000.0) / std::max(0.0001, t3_mt_ms / 1000.0);
            const double speedup = mt_cps / std::max(0.1, st_cps);
            (void)st_tris;
            {
                char tp[64], det[128];
                std::snprintf(tp, sizeof(tp), "%.2f M треуг./с (%.0f ч./с)", mt_mtris_s, mt_cps);
                std::snprintf(det, sizeof(det), "%llu треуг., ускорение %.2fx (%u пот.)",
                              static_cast<unsigned long long>(mt_tris.load()), speedup, req_threads);
                push_row({"3. 3D-мешер CPU (MT)", t3_mt_ms, tp, det});
            }

            // 4. Построение 2D-карты (WorldMap2D)
            set_stage(3, "4/6: Построение 2D-карты (WorldMap2D)...");
            mmep::render::Map2DBuildOptions map_opt{};
            map_opt.max_chunks_per_axis = 128;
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
            const double map_cps = (static_cast<double>(std::max<std::size_t>(1, loaded_list.size())) * 1000.0) / std::max(0.1, t4_ms);
            {
                char tp[64], det[96];
                std::snprintf(tp, sizeof(tp), "%.0f ч./сек", map_cps);
                if (map_res) {
                    std::snprintf(det, sizeof(det), "%dx%d px (%zu чанков)",
                                  map_res.value().width, map_res.value().height, map_res.value().chunks_rendered);
                } else {
                    std::snprintf(det, sizeof(det), "ошибка: %s", map_res.error().message.c_str());
                }
                push_row({"4. Рендер 2D-карты", t4_ms, tp, det});
            }

            // 5. Экспорт glTF 2.0 (.glb) с атласом текстур
            set_stage(4, "5/6: Экспорт 3D в бинарный GLB (+ атлас)...");
            const auto t5_0 = std::chrono::steady_clock::now();
            mmep::mesher::MeshOptions exp_mopt = mopt;
            exp_mopt.deduplicate_double_sided_faces = true;
            auto exp_mesh = mmep::mesher::mesh_snapshot_box(
                snap, models, textures, biomes, {0, 0, 0}, {63, 112, 63}, exp_mopt);
            std::uint64_t glb_bytes = 0;
            std::uint64_t glb_tris = 0;
            if (exp_mesh) {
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
            const double glb_mb = static_cast<double>(glb_bytes) / (1024.0 * 1024.0);
            const double glb_mbs = glb_mb / std::max(0.0001, t5_ms / 1000.0);
            {
                char tp[64], det[96];
                std::snprintf(tp, sizeof(tp), "%.1f МиБ/сек", glb_mbs);
                std::snprintf(det, sizeof(det), "16 ч., %.2f МиБ, %llu треуг.",
                              glb_mb, static_cast<unsigned long long>(glb_tris));
                push_row({"5. Экспорт GLB + атлас", t5_ms, tp, det});
            }

            // 6. Параллельный Bulk-редактор (Fill + Replace на 1 млн блоков)
            set_stage(5, "6/6: Параллельный Bulk-редактор (Fill + Replace)...");
            const auto stone_id = sess.block_interner().intern_simple("minecraft:stone");
            const auto brick_id = sess.block_interner().intern_simple("minecraft:stone_bricks");
            mmep::world::BulkEditOptions bopt{};
            bopt.thread_count = req_threads;
            bopt.record_undo = false;
            bopt.cancel_flag = &cancel;
            const auto t6_0 = std::chrono::steady_clock::now();
            (void)sess.fill_box_parallel({0, 16, 0}, {127, 47, 127}, stone_id, bopt);
            (void)sess.replace_matching_box_parallel(
                {0, 16, 0},
                {127, 47, 127},
                [stone_id](mmep::world::RuntimeStateId id) { return id == stone_id; },
                brick_id,
                bopt);
            const double t6_ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t6_0).count();
            // 128 x 32 x 128 = 524,288 блоков x 2 прохода = 1,048,576 операций
            constexpr double kBulkOps = 128.0 * 32.0 * 128.0 * 2.0;
            const double bulk_mbs = (kBulkOps / 1'000'000.0) / std::max(0.0001, t6_ms / 1000.0);
            {
                char tp[64], det[96];
                std::snprintf(tp, sizeof(tp), "%.1f млн бл./сек", bulk_mbs);
                std::snprintf(det, sizeof(det), "1.05 млн блоков (Fill + Replace, %u пот.)", req_threads);
                push_row({"6. Bulk-редактор (MT)", t6_ms, tp, det});
            }

            cleanup();

            // Сводный индекс производительности (нормирован так, чтобы современный 8-ядерник давал ~1000)
            const double score_f =
                std::clamp(dec_cps / 20.0, 10.0, 2000.0) * 0.20 +
                std::clamp(mt_mtris_s * 220.0, 10.0, 3000.0) * 0.35 +
                std::clamp(map_cps / 2.5, 10.0, 2000.0) * 0.15 +
                std::clamp(glb_mbs * 25.0, 10.0, 2000.0) * 0.15 +
                std::clamp(bulk_mbs * 3.0, 10.0, 2000.0) * 0.15;
            const int final_score = static_cast<int>(std::llround(score_f));

            std::ostringstream rep;
            rep << "=== MMEP Performance Benchmark ===\n";
            rep << "Score: " << final_score << " pts | Threads: " << req_threads
                << " | RAM: " << ram_mib << " MiB | GPU: "
                << (hw_gpu.device_name.empty() ? gpu_label : hw_gpu.device_name)
                << " (" << (hw_gpu.dedicated_vram_bytes / (1024ULL * 1024ULL)) << " MiB VRAM)\n";
            rep << "Chunks: " << actual_chunks << " | Assets: "
                << (has_jar ? "client.jar loaded" : "procedural fallback") << "\n";
            {
                std::lock_guard lock(mutex);
                for (const auto& r : rows) {
                    char line[256];
                    std::snprintf(line, sizeof(line), "  %-24s | %7.1f ms | %-22s | %s\n",
                                  r.stage.c_str(), r.elapsed_ms, r.throughput.c_str(), r.details.c_str());
                    rep << line;
                }
                progress_step = 6;
                current_stage = "Готово";
                overall_score = final_score;
                mt_speedup = speedup;
                has_result = true;
                clipboard_report = rep.str();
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

void draw_benchmark_modal(SDL_Window* /*window*/, AppState& state, const UiColors& colors) {
    auto& br = get_bench_runner();
    br.join_if_done();

    if (state.show_benchmark_modal) {
        ImGui::OpenPopup("Бенчмарк производительности MMEP");
        state.show_benchmark_modal = false;
    }

    ImGui::SetNextWindowSize(ImVec2(760.0f, 520.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(620.0f, 400.0f), ImVec2(1200.0f, 900.0f));
    bool open = true;
    if (!ImGui::BeginPopupModal("Бенчмарк производительности MMEP", &open, ImGuiWindowFlags_NoCollapse)) {
        return;
    }
    if (!open && !br.running.load()) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }

    const bool is_running = br.running.load();
    const unsigned hw_threads = std::max(1U, std::thread::hardware_concurrency());
    const auto hw_gpu = query_gpu_hardware_info();
    const std::uint64_t ram_mib = query_total_system_ram_bytes() / (1024ULL * 1024ULL);

    ImGui::TextWrapped(
        "Настоящий тест производительности движка MMEP на временном 1.21.4 мире в /tmp "
        "(запись/декодер Anvil .mca, многопоточный 3D-мешер CPU, 2D-карта, экспорт GLB и Bulk-редактор). "
        "Ваши реальные миры и настройки не затрагиваются.");
    ImGui::Spacing();
    ImGui::TextDisabled("Система: CPU %u пот. | RAM %llu МиБ | GPU: %s (%llu МиБ VRAM) | Текстуры: %s",
                        hw_threads,
                        static_cast<unsigned long long>(ram_mib),
                        hw_gpu.device_name.empty() ? state.active_gpu_driver.c_str() : hw_gpu.device_name.c_str(),
                        static_cast<unsigned long long>(hw_gpu.dedicated_vram_bytes / (1024ULL * 1024ULL)),
                        state.has_vanilla_client_loaded() ? "client.jar" : "процедурные");

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::BeginDisabled(is_running);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Чанков:");
    ImGui::SameLine(0.0f, 6.0f);
    for (const int n : {32, 64, 128}) {
        char lbl[24];
        std::snprintf(lbl, sizeof(lbl), "%d##BenchCh%d", n, n);
        const bool act = (br.chunks_count == n);
        if (act) ImGui::PushStyleColor(ImGuiCol_Button, colors.accent_subtle);
        if (ImGui::SmallButton(lbl)) br.chunks_count = n;
        if (act) ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 4.0f);
    }
    ImGui::SameLine(0.0f, 12.0f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Потоки:");
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::SetNextItemWidth(110.0f);
    ImGui::SliderInt("##BenchThr", &br.threads_count, 0, static_cast<int>(std::min(hw_threads, 32U)),
                     br.threads_count == 0 ? "Авто" : "%d пот.");
    ImGui::SameLine(0.0f, 12.0f);
    if (draw_icon_button(UiIcon::Refresh, "Запустить бенчмарк", colors, true, ImVec2(180.0f, 28.0f))) {
        br.start(state);
    }
    ImGui::EndDisabled();

    if (is_running) {
        ImGui::SameLine(0.0f, 8.0f);
        if (draw_icon_button(UiIcon::Stop, "Стоп", colors, false, ImVec2(80.0f, 28.0f))) {
            br.cancel.store(true);
        }
    }

    ImGui::Spacing();

    // Копия состояния под мьютексом для безопасной отрисовки
    int p_step = 0, p_tot = 6, score = 0;
    double speedup = 1.0;
    bool done = false;
    std::string stg, err, clip;
    std::vector<BenchStageRow> rows_copy;
    {
        std::lock_guard lock(br.mutex);
        p_step = br.progress_step;
        p_tot = std::max(1, br.progress_total);
        score = br.overall_score;
        speedup = br.mt_speedup;
        done = br.has_result;
        stg = br.current_stage;
        err = br.error_msg;
        clip = br.clipboard_report;
        rows_copy = br.rows;
    }

    if (is_running) {
        ImGui::TextColored(colors.accent, "%s", stg.c_str());
        ImGui::ProgressBar(static_cast<float>(p_step) / static_cast<float>(p_tot), ImVec2(-1.0f, 0.0f));
        ImGui::Spacing();
    } else if (!err.empty()) {
        ImGui::TextColored(colors.status_err, "%s", err.c_str());
        ImGui::Spacing();
    } else if (done) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 8.0f));
        if (ImGui::BeginChild("##BenchScoreBanner", ImVec2(-1.0f, 0.0f),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
            if (state.fonts.heading != nullptr) ImGui::PushFont(state.fonts.heading);
            ImGui::TextColored(colors.status_ok, "MMEP Score: %d", score);
            if (state.fonts.heading != nullptr) ImGui::PopFont();
            ImGui::SameLine(0.0f, 16.0f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Многопоточное ускорение мешера: %.2fx", speedup);
            ImGui::SameLine();
            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 10.0f, ImGui::GetWindowContentRegionMax().x - 165.0f));
            if (draw_icon_small_button(UiIcon::Copy, "Копировать отчёт", colors, true)) {
                SDL_SetClipboardText(clip.c_str());
                state.log_status(StatusSeverity::Success, "Отчёт бенчмарка скопирован в буфер обмена.");
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    const float tbl_h = std::max(180.0f, ImGui::GetContentRegionAvail().y - 38.0f);
    if (ImGui::BeginTable("##BenchResultsTbl", 4,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(-1.0f, tbl_h))) {
        ImGui::TableSetupColumn("Этап", ImGuiTableColumnFlags_WidthFixed, 185.0f);
        ImGui::TableSetupColumn("Время", ImGuiTableColumnFlags_WidthFixed, 82.0f);
        ImGui::TableSetupColumn("Скорость", ImGuiTableColumnFlags_WidthFixed, 175.0f);
        ImGui::TableSetupColumn("Подробности", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        for (const auto& r : rows_copy) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(r.stage.c_str());
            ImGui::TableSetColumnIndex(1);
            if (state.fonts.mono != nullptr) ImGui::PushFont(state.fonts.mono);
            ImGui::Text("%.1f мс", r.elapsed_ms);
            ImGui::TableSetColumnIndex(2);
            ImGui::TextColored(colors.accent_hover, "%s", r.throughput.c_str());
            if (state.fonts.mono != nullptr) ImGui::PopFont();
            ImGui::TableSetColumnIndex(3);
            ImGui::TextDisabled("%s", r.details.c_str());
        }
        if (rows_copy.empty() && !is_running) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextDisabled("Нажмите «Запустить бенчмарк», чтобы измерить производительность ПК.");
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    ImGui::BeginDisabled(is_running);
    if (ImGui::Button("Закрыть", ImVec2(120.0f, 0.0f))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();

    ImGui::EndPopup();
}

} // namespace mmep::desktop
