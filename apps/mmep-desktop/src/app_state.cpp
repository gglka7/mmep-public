// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_state.hpp"

#include "mmep/assets/biome_colors.hpp"
#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/path_utf8.hpp"

#include <SDL3/SDL.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <set>
#include <sstream>

namespace mmep::desktop {

namespace {

void wake_ui_loop() {
    SDL_Event wake{};
    wake.type = SDL_EVENT_USER;
    SDL_PushEvent(&wake);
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
    std::string trimmed;
    for (char ch : raw) {
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            trimmed.push_back(ch);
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

std::vector<std::string> default_fallback_block_ids() {
    return {
        "minecraft:air",
        "minecraft:stone",
        "minecraft:cobblestone",
        "minecraft:deepslate",
        "minecraft:grass_block",
        "minecraft:dirt",
        "minecraft:sand",
        "minecraft:gravel",
        "minecraft:oak_planks",
        "minecraft:spruce_planks",
        "minecraft:oak_log",
        "minecraft:oak_leaves",
        "minecraft:bricks",
        "minecraft:stone_bricks",
        "minecraft:glass",
        "minecraft:oak_stairs",
        "minecraft:oak_slab",
        "minecraft:lantern",
        "minecraft:water",
        "minecraft:lava",
    };
}

} // namespace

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
        pending.push_back(DialogEvent{action, std::move(path)});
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
    : vfs(std::make_unique<mmep::assets::AssetVfs>()) {
    apply_export_preset(ExportPreset::BlenderGlb);
    vfs_block_ids = default_fallback_block_ids();
    refresh_local_instances();
    log_status(StatusSeverity::Info, "MMEP готов к работе. Выберите мир или инстанс лаунчера.");
}

AppState::~AppState() {
    if (worker_thread_.joinable()) {
        worker_thread_.join();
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
    if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения текущего экспорта перед сменой VFS.");
        return;
    }

    const std::filesystem::path prev_vanilla_jar = asset_profile.vanilla_client_jar;
    asset_profile = mmep::assets::build_profile_from_instance(inst);
    if (asset_profile.vanilla_client_jar.empty() && !prev_vanilla_jar.empty()) {
        asset_profile.vanilla_client_jar = prev_vanilla_jar;
    }
    if (session != nullptr) {
        asset_profile.target_pack_format = infer_pack_format(session->world_data_version());
    }
    rebuild_vfs();
    log_status(
        StatusSeverity::Success,
        "Ассеты инстанса \"" + inst.name + "\" подключены: модов " +
            std::to_string(asset_profile.mods.size()) + ", ресурспаков " +
            std::to_string(asset_profile.resource_packs.size()));
}

bool AppState::open_world(
    const std::filesystem::path& world_dir,
    std::string_view preferred_dimension_id) {
    if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Нельзя открыть другой мир во время фонового экспорта.");
        return false;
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

    // Закрываем предыдущую сессию перед захватом session.lock на новом мире
    session.reset();

    mmep::world::WorldSessionOptions opts{};
    opts.read_only = open_read_only;
    opts.create_region_backup_on_save = true;

    auto opened = mmep::world::WorldSession::open(
        world_dir,
        found_dims[static_cast<std::size_t>(target_idx)].id,
        opts);
    if (!opened) {
        log_status(
            StatusSeverity::Error,
            "Ошибка открытия мира: " + opened.error().message);
        return false;
    }

    session = std::move(opened.value());
    current_world_dir = world_dir;
    dimensions = std::move(found_dims);
    selected_dimension_idx = target_idx;

    const int fmt = infer_pack_format(session->world_data_version());
    asset_profile.target_pack_format = fmt;
    if (vfs != nullptr) {
        vfs->set_target_pack_format(fmt);
        vfs_indexed_files = vfs->indexed_file_count();
    }

    {
        std::lock_guard lock(job.mutex);
        job.has_mesh_stats = false;
        job.last_export_summary.clear();
    }

    std::ostringstream oss;
    oss << "Мир открыт: " << mmep::io::path_to_utf8(world_dir.filename())
        << " | Измерение: " << session->dimension().id
        << " | DataVersion: " << session->world_data_version()
        << (session->is_read_only() ? " [Read-Only]" : " [Edit]");
    log_status(StatusSeverity::Success, oss.str());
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
    return open_world(current_world_dir, target_id);
}

void AppState::close_world() {
    if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед закрытием мира.");
        return;
    }
    session.reset();
    current_world_dir.clear();
    dimensions.clear();
    selected_dimension_idx = 0;
    log_status(StatusSeverity::Info, "Мир закрыт.");
}

void AppState::set_vanilla_jar(const std::filesystem::path& jar_path) {
    if (is_job_running()) {
        log_status(StatusSeverity::Warning, "Дождитесь завершения фоновой задачи перед сменой client.jar.");
        return;
    }
    asset_profile.vanilla_client_jar = jar_path;
    rebuild_vfs();
    log_status(
        StatusSeverity::Success,
        "Подключен client.jar: " + mmep::io::path_to_utf8(jar_path.filename()));
}

void AppState::add_mod_source(const std::filesystem::path& path) {
    if (is_job_running()) {
        return;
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
    rebuild_vfs();
    log_status(StatusSeverity::Success, "Добавлен мод: " + filename);
}

void AppState::add_mods_from_directory(const std::filesystem::path& dir_path) {
    if (is_job_running()) {
        return;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(dir_path, ec) || ec) {
        log_status(StatusSeverity::Error, "Папка модов не найдена: " + mmep::io::path_to_utf8(dir_path));
        return;
    }

    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(dir_path, ec)) {
        if (ec) {
            break;
        }
        if (!entry.is_regular_file(ec) || ec) {
            continue;
        }
        const std::string lower = to_lower_ascii(mmep::io::path_to_utf8(entry.path().filename()));
        if (lower.ends_with(".jar") || lower.ends_with(".zip") || lower.ends_with(".jar.disabled")) {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());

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

    rebuild_vfs();
    log_status(
        StatusSeverity::Success,
        "Добавлено модов из папки: " + std::to_string(added) +
            " (всего в стеке: " + std::to_string(asset_profile.mods.size()) + ")");
}

void AppState::add_resource_pack_source(const std::filesystem::path& path) {
    if (is_job_running()) {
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
    rebuild_vfs();
    log_status(StatusSeverity::Success, "Добавлен ресурспак: " + filename);
}

void AppState::set_mod_enabled(std::size_t idx, bool enabled) {
    if (is_job_running() || idx >= asset_profile.mods.size()) {
        return;
    }
    asset_profile.mods[idx].enabled = enabled;
    if (vfs != nullptr && vfs->set_source_enabled(asset_profile.mods[idx].id, enabled)) {
        vfs_indexed_files = vfs->indexed_file_count();
        rebuild_vfs_block_index();
    } else {
        rebuild_vfs();
    }
}

void AppState::set_resource_pack_enabled(std::size_t idx, bool enabled) {
    if (is_job_running() || idx >= asset_profile.resource_packs.size()) {
        return;
    }
    asset_profile.resource_packs[idx].enabled = enabled;
    if (vfs != nullptr && vfs->set_source_enabled(asset_profile.resource_packs[idx].id, enabled)) {
        vfs_indexed_files = vfs->indexed_file_count();
        rebuild_vfs_block_index();
    } else {
        rebuild_vfs();
    }
}

void AppState::move_resource_pack(std::size_t idx, int delta) {
    if (is_job_running() || idx >= asset_profile.resource_packs.size()) {
        return;
    }
    const int target = static_cast<int>(idx) + delta;
    if (target < 0 || target >= static_cast<int>(asset_profile.resource_packs.size())) {
        return;
    }
    std::swap(
        asset_profile.resource_packs[idx],
        asset_profile.resource_packs[static_cast<std::size_t>(target)]);
    rebuild_vfs();
}

void AppState::remove_mod(std::size_t idx) {
    if (is_job_running() || idx >= asset_profile.mods.size()) {
        return;
    }
    asset_profile.mods.erase(asset_profile.mods.begin() + static_cast<std::ptrdiff_t>(idx));
    rebuild_vfs();
}

void AppState::remove_resource_pack(std::size_t idx) {
    if (is_job_running() || idx >= asset_profile.resource_packs.size()) {
        return;
    }
    asset_profile.resource_packs.erase(
        asset_profile.resource_packs.begin() + static_cast<std::ptrdiff_t>(idx));
    rebuild_vfs();
}

void AppState::rebuild_vfs() {
    if (is_job_running()) {
        return;
    }

    // Нормализуем порядок приоритета внутри слоёв:
    // верхний ресурспак в списке -> наибольший order_in_layer (перекрывает нижние)
    const int rp_count = static_cast<int>(asset_profile.resource_packs.size());
    for (int i = 0; i < rp_count; ++i) {
        asset_profile.resource_packs[static_cast<std::size_t>(i)].layer =
            mmep::assets::SourceLayer::ResourcePack;
        asset_profile.resource_packs[static_cast<std::size_t>(i)].order_in_layer = rp_count - i;
    }
    for (std::size_t i = 0; i < asset_profile.mods.size(); ++i) {
        asset_profile.mods[i].layer = mmep::assets::SourceLayer::Mod;
        asset_profile.mods[i].order_in_layer = static_cast<int>(i);
    }

    auto fresh_vfs = std::make_unique<mmep::assets::AssetVfs>();
    fresh_vfs->set_target_pack_format(asset_profile.target_pack_format);

    auto res = mmep::assets::apply_profile_to_vfs(asset_profile, *fresh_vfs);
    if (!res) {
        log_status(
            StatusSeverity::Warning,
            "Предупреждение при монтировании Asset VFS: " + res.error().message);
    }

    vfs = std::move(fresh_vfs);
    vfs_indexed_files = vfs->indexed_file_count();
    rebuild_vfs_block_index();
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
    state.id = normalize_block_id(active_block_id);
    for (const auto& prop : active_block_props) {
        if (!prop.key.empty() && !prop.value.empty()) {
            state.properties[prop.key] = prop.value;
        }
    }
    return state;
}

void AppState::execute_fill_selection() {
    if (session == nullptr || is_job_running()) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }

    const auto [lo, hi] = normalized_selection();
    const std::int64_t dx = static_cast<std::int64_t>(hi.x) - lo.x + 1;
    const std::int64_t dy = static_cast<std::int64_t>(hi.y) - lo.y + 1;
    const std::int64_t dz = static_cast<std::int64_t>(hi.z) - lo.z + 1;
    const std::int64_t volume = dx * dy * dz;
    if (volume > 16'000'000) {
        log_status(
            StatusSeverity::Warning,
            "Слишком большое выделение для разового Fill (" + std::to_string(volume) +
                " блоков > 16M). Уменьшите область.");
        return;
    }

    const mmep::world::BlockState state = build_active_block_state();
    const std::string key = state.canonical_key();
    const mmep::world::RuntimeStateId state_id = session->block_interner().intern(state);

    session->begin_transaction("Fill " + key);
    auto res = session->fill_box(lo, hi, state_id);
    if (!res) {
        session->rollback_transaction();
        log_status(StatusSeverity::Error, "Ошибка Fill: " + res.error().message);
        return;
    }

    session->commit_transaction();
    log_status(
        StatusSeverity::Success,
        "Fill выполнен (" + key + "): изменено блоков " +
            std::to_string(res.value().blocks_changed) +
            ", чанков " + std::to_string(res.value().chunks_touched));
}

void AppState::execute_replace_selection() {
    if (session == nullptr || is_job_running()) {
        return;
    }
    if (session->is_read_only()) {
        log_status(StatusSeverity::Warning, "Мир открыт в режиме только для чтения (Read-Only).");
        return;
    }

    const auto [lo, hi] = normalized_selection();
    const std::int64_t dx = static_cast<std::int64_t>(hi.x) - lo.x + 1;
    const std::int64_t dy = static_cast<std::int64_t>(hi.y) - lo.y + 1;
    const std::int64_t dz = static_cast<std::int64_t>(hi.z) - lo.z + 1;
    const std::int64_t volume = dx * dy * dz;
    if (volume > 16'000'000) {
        log_status(StatusSeverity::Warning, "Выделение превышает 16M блоков. Уменьшите область.");
        return;
    }

    const std::string from_id_str = normalize_block_id(replace_target_block_id);
    const mmep::world::RuntimeStateId from_id = session->block_interner().intern_simple(from_id_str);
    const mmep::world::BlockState to_state = build_active_block_state();
    const std::string to_key = to_state.canonical_key();
    const mmep::world::RuntimeStateId to_id = session->block_interner().intern(to_state);

    session->begin_transaction("Replace " + from_id_str + " -> " + to_key);
    auto res = session->replace_box(lo, hi, from_id, to_id);
    if (!res) {
        session->rollback_transaction();
        log_status(StatusSeverity::Error, "Ошибка Replace: " + res.error().message);
        return;
    }

    session->commit_transaction();
    log_status(
        StatusSeverity::Success,
        "Replace (" + from_id_str + " -> " + to_key + "): изменено блоков " +
            std::to_string(res.value().blocks_changed));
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
}

void AppState::save_world_changes() {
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

    auto res = session->save_dirty_chunks();
    if (!res) {
        log_status(StatusSeverity::Error, "Ошибка сохранения мира: " + res.error().message);
        return;
    }

    const auto& s = res.value();
    std::ostringstream oss;
    oss << "Мир сохранен: регионов " << s.regions_written
        << ", чанков " << s.chunks_written
        << ", бэкапов (.mmep.bak) " << s.backups_created;
    log_status(StatusSeverity::Success, oss.str());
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

bool AppState::is_job_running() const {
    std::lock_guard lock(job.mutex);
    return job.running;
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

void AppState::poll_background_job() {
    join_worker_if_needed();

    bool has_notice = false;
    StatusSeverity severity = StatusSeverity::Info;
    std::string msg;
    {
        std::lock_guard lock(job.mutex);
        if (job.has_completion_notice) {
            has_notice = true;
            severity = job.completion_severity;
            msg = std::move(job.completion_message);
            job.has_completion_notice = false;
        }
    }
    if (has_notice) {
        log_status(severity, std::move(msg));
    }
}

void AppState::start_mesh_preview_job() {
    join_worker_if_needed();
    if (is_job_running()) {
        return;
    }
    if (session == nullptr) {
        log_status(StatusSeverity::Warning, "Откройте мир перед расчетом геометрии.");
        return;
    }
    if (vfs == nullptr) {
        log_status(StatusSeverity::Warning, "Asset VFS не инициализирована.");
        return;
    }

    const auto [lo, hi] = normalized_selection();
    const mmep::mesher::MeshOptions m_opts = mesh_options;
    mmep::world::WorldSession* session_ptr = session.get();
    const mmep::assets::AssetVfs* vfs_ptr = vfs.get();

    {
        std::lock_guard lock(job.mutex);
        job.running = true;
        job.worker_finished = false;
        job.stage = "Построение меша и подсчет статистики...";
    }

    worker_thread_ = std::thread([this, session_ptr, vfs_ptr, lo, hi, m_opts]() {
        const auto t0 = std::chrono::steady_clock::now();
        mmep::assets::ModelResolver models(*vfs_ptr);
        mmep::assets::TextureRegistry textures(*vfs_ptr);
        mmep::assets::BiomeColorRegistry biomes(*vfs_ptr);

        auto mesh_res = mmep::mesher::mesh_world_box(*session_ptr, models, textures, biomes, lo, hi, m_opts);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

        {
            std::lock_guard lock(job.mutex);
            if (!mesh_res) {
                job.completion_severity = StatusSeverity::Error;
                job.completion_message = "Ошибка мешинга: " + mesh_res.error().message;
            } else {
                job.has_mesh_stats = true;
                job.last_mesh_stats = mesh_res.value().stats;
                job.last_texture_count = mesh_res.value().texture_ids.size();
                job.completion_severity = StatusSeverity::Success;
                job.completion_message =
                    "Меш рассчитан за " + std::to_string(ms) + " мс: треугольников " +
                    std::to_string(job.last_mesh_stats.total_triangles) +
                    ", текстур " + std::to_string(job.last_texture_count) +
                    ", отсутствующих моделей " + std::to_string(job.last_mesh_stats.missing_model_blocks);
            }
            job.running = false;
            job.worker_finished = true;
            job.stage.clear();
            job.has_completion_notice = true;
        }
        wake_ui_loop();
    });
}

void AppState::start_export_job(const std::filesystem::path& output_path) {
    join_worker_if_needed();
    if (is_job_running()) {
        return;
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

} // namespace mmep::desktop
