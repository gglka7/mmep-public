// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_layout.hpp"

#include "ui_panels.hpp"
#include "ui_theme.hpp"
#include "ui_viewport.hpp"

#include "mmep/io/path_utf8.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <memory>
#include <string>

namespace mmep::desktop {

namespace {

struct DialogCallbackContext {
    DialogQueue* queue = nullptr;
    DialogAction action = DialogAction::None;
};

void SDLCALL on_sdl_dialog_completed(void* userdata, const char* const* filelist, int filter) {
    (void)filter;
    std::unique_ptr<DialogCallbackContext> ctx(static_cast<DialogCallbackContext*>(userdata));
    if (ctx == nullptr || ctx->queue == nullptr) {
        return;
    }
    if (filelist == nullptr || filelist[0] == nullptr) {
        return;
    }
    ctx->queue->push(ctx->action, mmep::io::path_from_utf8(filelist[0]));
}

ImVec4 severity_color(const UiColors& colors, StatusSeverity sev) noexcept {
    switch (sev) {
        case StatusSeverity::Info:    return colors.text_muted;
        case StatusSeverity::Success: return colors.status_ok;
        case StatusSeverity::Warning: return colors.status_warn;
        case StatusSeverity::Error:   return colors.status_err;
    }
    return colors.text_muted;
}

std::string format_recovery_timestamp(std::int64_t unix_sec) {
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

void open_log_folder_in_os(AppState& state) {
    if (state.active_log_path.empty()) {
        state.log_status(StatusSeverity::Warning, "Файл логов не настроен.");
        return;
    }
    const std::filesystem::path dir = state.active_log_path.parent_path();
    const std::string url = "file://" + mmep::io::path_to_utf8(dir);
    if (!SDL_OpenURL(url.c_str())) {
        state.log_status(
            StatusSeverity::Info,
            "Папка логов: " + mmep::io::path_to_utf8(dir));
    }
}

void draw_viewport_mode_pill(
    const char* label,
    ViewportMode target,
    AppState& state,
    const UiColors& colors) {
    const bool active = (state.viewport_mode == target);
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, colors.accent_active);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.09f, 0.11f, 1.0f));
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, colors.bg_control);
    }
    if (ImGui::Button(label)) {
        state.set_viewport_mode(target);
    }
    ImGui::PopStyleColor(active ? 4 : 1);
}

void draw_panel_toggle_btn(
    const char* label,
    bool& flag,
    const UiColors& colors) {
    if (flag) {
        ImGui::PushStyleColor(ImGuiCol_Button, colors.accent_subtle);
        ImGui::PushStyleColor(ImGuiCol_Border, colors.accent);
    }
    if (ImGui::Button(label)) {
        flag = !flag;
    }
    if (flag) {
        ImGui::PopStyleColor(2);
    }
}

void draw_top_header_strip(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    const ImVec2& pos,
    float width,
    float height) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(width, height));

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, colors.bg_header);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 5.0f));

    if (ImGui::Begin("##MMEP_TopHeaderStrip", nullptr, flags)) {
        const bool busy = state.is_job_running();
        const bool non_stream_busy = busy && !state.is_streaming_3d_running();

        // 1. Левая группа: переключение боковых панелей + текущий мир и измерение
        draw_panel_toggle_btn("Проект", state.show_left_panel, colors);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Показать/скрыть левую панель (Мир, Ресурсы, Modrinth)");
        }
        ImGui::SameLine(0.0f, 3.0f);
        draw_panel_toggle_btn("Инструменты", state.show_right_panel, colors);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Показать/скрыть правую панель (Редактор, Экспорт, HD PNG)");
        }

        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextDisabled("|");
        ImGui::SameLine(0.0f, 8.0f);

        if (state.session == nullptr) {
            ImGui::BeginDisabled(non_stream_busy);
            ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.09f, 0.11f, 1.0f));
            if (ImGui::Button("Открыть мир...##HeaderOpenWorld")) {
                open_native_dialog(window, state, DialogAction::OpenWorldFolder);
            }
            ImGui::PopStyleColor(3);
            ImGui::EndDisabled();
        } else {
            const std::string world_name = mmep::io::path_to_utf8(state.current_world_dir.filename());
            ImGui::TextUnformatted(world_name.c_str());

            if (!state.dimensions.empty()) {
                ImGui::SameLine(0.0f, 6.0f);
                ImGui::BeginDisabled(non_stream_busy);
                const std::string& cur_dim =
                    state.dimensions[static_cast<std::size_t>(state.selected_dimension_idx)].id;
                const char* short_dim = cur_dim.c_str();
                if (cur_dim == "minecraft:overworld") {
                    short_dim = "Overworld";
                } else if (cur_dim == "minecraft:the_nether") {
                    short_dim = "Nether";
                } else if (cur_dim == "minecraft:the_end") {
                    short_dim = "The End";
                }
                ImGui::SetNextItemWidth(108.0f);
                if (ImGui::BeginCombo("##HeaderDimCombo", short_dim)) {
                    for (int i = 0; i < static_cast<int>(state.dimensions.size()); ++i) {
                        const bool sel = (i == state.selected_dimension_idx);
                        if (ImGui::Selectable(
                                state.dimensions[static_cast<std::size_t>(i)].id.c_str(), sel)) {
                            state.switch_dimension(i);
                        }
                        if (sel) {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::EndDisabled();
            }

            if (state.session->is_read_only()) {
                ImGui::SameLine(0.0f, 5.0f);
                ImGui::TextColored(colors.status_warn, "[RO]");
            } else if (const std::size_t dirty = state.session->dirty_chunk_count(); dirty > 0) {
                ImGui::SameLine(0.0f, 5.0f);
                ImGui::TextColored(colors.status_warn, "[*%zu]", dirty);
            }
        }

        // 2. Центральная группа: 4 понятных режима вида (в одном месте, без дубляжа!)
        ImGui::SameLine(0.0f, 12.0f);
        ImGui::TextDisabled("|");
        ImGui::SameLine(0.0f, 10.0f);

        draw_viewport_mode_pill("2D Карта", ViewportMode::Map2D, state, colors);
        ImGui::SameLine(0.0f, 3.0f);
        draw_viewport_mode_pill("3D Вид", ViewportMode::Perspective3D, state, colors);
        ImGui::SameLine(0.0f, 3.0f);
        draw_viewport_mode_pill("Орто Сверху", ViewportMode::TopDownOrtho3D, state, colors);
        ImGui::SameLine(0.0f, 3.0f);
        draw_viewport_mode_pill("2.5D Изометрия", ViewportMode::IsometricIndev, state, colors);

        // 3. Правая группа: Undo/Redo, Сохранить, Логи и GPU-бейдж
        ImGui::SameLine(0.0f, 12.0f);
        ImGui::TextDisabled("|");
        ImGui::SameLine(0.0f, 8.0f);

        const bool can_undo = (state.session != nullptr && !busy && state.session->can_undo());
        const bool can_redo = (state.session != nullptr && !busy && state.session->can_redo());
        const std::size_t undo_cnt = (state.session != nullptr) ? state.session->undo_count() : 0;
        const std::size_t redo_cnt = (state.session != nullptr) ? state.session->redo_count() : 0;
        const std::size_t dirty_cnt = (state.session != nullptr) ? state.session->dirty_chunk_count() : 0;

        char undo_label[48];
        char redo_label[48];
        std::snprintf(undo_label, sizeof(undo_label), "Отмена (%zu)##TopUndo", undo_cnt);
        std::snprintf(redo_label, sizeof(redo_label), "Повтор (%zu)##TopRedo", redo_cnt);

        ImGui::BeginDisabled(!can_undo);
        if (ImGui::Button(undo_label)) {
            state.perform_undo();
        }
        ImGui::EndDisabled();

        ImGui::SameLine(0.0f, 3.0f);
        ImGui::BeginDisabled(!can_redo);
        if (ImGui::Button(redo_label)) {
            state.perform_redo();
        }
        ImGui::EndDisabled();

        ImGui::SameLine(0.0f, 5.0f);
        const bool can_save = (state.session != nullptr && !state.session->is_read_only() && !busy && dirty_cnt > 0);
        ImGui::BeginDisabled(!can_save);
        if (can_save) {
            ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.09f, 0.11f, 1.0f));
        }
        if (ImGui::Button("Сохранить##TopSave")) {
            state.show_save_confirm_modal = true;
        }
        if (can_save) {
            ImGui::PopStyleColor(3);
        }
        ImGui::EndDisabled();

        // Крайняя правая часть: Логи + GPU
        const ImGuiStyle& style = ImGui::GetStyle();
        const std::string gpu_badge = "GPU:" + state.active_gpu_driver;
        float gpu_text_w = 0.0f;
        if (state.fonts.mono != nullptr) {
            ImGui::PushFont(state.fonts.mono);
            gpu_text_w = ImGui::CalcTextSize(gpu_badge.c_str()).x;
            ImGui::PopFont();
        } else {
            gpu_text_w = ImGui::CalcTextSize(gpu_badge.c_str()).x;
        }
        const float log_btn_w = ImGui::CalcTextSize("Логи").x + style.FramePadding.x * 2.0f + 4.0f;
        const float right_block_w = log_btn_w + 8.0f + gpu_text_w + style.WindowPadding.x;
        const float cursor_target_x = std::max(ImGui::GetCursorPosX() + 10.0f, width - right_block_w);
        ImGui::SameLine();
        ImGui::SetCursorPosX(cursor_target_x);

        draw_panel_toggle_btn("Логи", state.show_log_panel, colors);
        if (ImGui::IsItemHovered() && !state.active_log_path.empty()) {
            ImGui::SetTooltip("Открыть журнал событий\nФайл: %s",
                              mmep::io::path_to_utf8(state.active_log_path).c_str());
        }

        ImGui::SameLine(0.0f, 8.0f);
        if (state.fonts.mono != nullptr) {
            ImGui::PushFont(state.fonts.mono);
        }
        ImGui::TextColored(colors.accent, "%s", gpu_badge.c_str());
        if (state.fonts.mono != nullptr) {
            ImGui::PopFont();
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void draw_bottom_status_bar(
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    const UiColors& colors,
    const ImVec2& pos,
    float width,
    float height) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(width, height));

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, colors.bg_canvas);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 3.0f));

    if (ImGui::Begin("##MMEP_BottomStatusBar", nullptr, flags)) {
        if (const StatusEntry* latest = state.latest_status(); latest != nullptr) {
            ImGui::TextColored(severity_color(colors, latest->severity), "%s", latest->text.c_str());
            if (ImGui::IsItemClicked()) {
                state.show_log_panel = !state.show_log_panel;
            }
        } else {
            ImGui::TextDisabled("Готово");
        }

        const auto st = renderer.scene_stats();
        const double vram_mb = static_cast<double>(st.gpu_geometry_bytes) / (1024.0 * 1024.0);
        const double cache_mb = (state.session != nullptr)
            ? (static_cast<double>(state.session->cached_memory_bytes()) / (1024.0 * 1024.0))
            : 0.0;
        const double rss_mb = static_cast<double>(state.cached_rss_bytes) / (1024.0 * 1024.0);

        char right_buf[220];
        if (!state.last_autosave_label.empty()) {
            std::snprintf(
                right_buf,
                sizeof(right_buf),
                "Автосохр:%s | 3D:%zu ч. | VRAM:%.0f МиБ | Кэш:%.0f МиБ | RAM:%.0f МиБ",
                state.last_autosave_label.c_str(),
                st.chunk_count,
                vram_mb,
                cache_mb,
                rss_mb);
        } else {
            std::snprintf(
                right_buf,
                sizeof(right_buf),
                "3D:%zu ч. | VRAM:%.0f МиБ | Кэш:%.0f МиБ | RAM:%.0f МиБ",
                st.chunk_count,
                vram_mb,
                cache_mb,
                rss_mb);
        }

        const ImGuiStyle& style = ImGui::GetStyle();
        if (state.fonts.mono != nullptr) {
            ImGui::PushFont(state.fonts.mono);
        }
        const float right_text_w = ImGui::CalcTextSize(right_buf).x + style.WindowPadding.x;
        ImGui::SameLine();
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 12.0f, width - right_text_w));
        ImGui::TextDisabled("%s", right_buf);
        if (state.fonts.mono != nullptr) {
            ImGui::PopFont();
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void draw_log_panel_if_open(AppState& state, const UiColors& colors) {
    if (!state.show_log_panel) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(760.0f, 300.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Журнал событий и Логи###LogPanel", &state.show_log_panel)) {
        if (ImGui::SmallButton("Очистить")) {
            state.status_log.clear();
        }
        if (!state.active_log_path.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Открыть папку логов")) {
                open_log_folder_in_os(state);
            }
            ImGui::SameLine();
            if (state.fonts.mono != nullptr) {
                ImGui::PushFont(state.fonts.mono);
            }
            ImGui::TextDisabled("%s", mmep::io::path_to_utf8(state.active_log_path).c_str());
            if (state.fonts.mono != nullptr) {
                ImGui::PopFont();
            }
        }
        ImGui::Separator();
        if (ImGui::BeginChild("##LogScrollRegion")) {
            for (const auto& entry : state.status_log) {
                ImGui::TextColored(severity_color(colors, entry.severity), "%s", entry.text.c_str());
            }
            if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
                ImGui::SetScrollHereY(1.0f);
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();
}

void handle_global_shortcuts(SDL_Window* window, AppState& state) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) {
        return;
    }

    if (io.KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
            if (io.KeyShift) {
                state.perform_redo();
            } else {
                state.perform_undo();
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
            state.perform_redo();
        } else if (ImGui::IsKeyPressed(ImGuiKey_O, false)) {
            open_native_dialog(window, state, DialogAction::OpenWorldFolder);
        } else if (ImGui::IsKeyPressed(ImGuiKey_S, false)) {
            if (state.session != nullptr &&
                !state.session->is_read_only() &&
                state.session->dirty_chunk_count() > 0) {
                state.show_save_confirm_modal = true;
            }
        }
        return;
    }

    if (!io.KeyAlt && !io.KeyShift) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && state.is_streaming_3d_running()) {
            state.cancel_background_job();
        } else if (ImGui::IsKeyPressed(ImGuiKey_1, false)) {
            state.set_viewport_mode(ViewportMode::Map2D);
        } else if (ImGui::IsKeyPressed(ImGuiKey_2, false)) {
            state.set_viewport_mode(ViewportMode::Perspective3D);
        } else if (ImGui::IsKeyPressed(ImGuiKey_3, false)) {
            state.set_viewport_mode(ViewportMode::TopDownOrtho3D);
        } else if (ImGui::IsKeyPressed(ImGuiKey_4, false)) {
            state.set_viewport_mode(ViewportMode::IsometricIndev);
        }
    }
}

} // namespace

void open_native_dialog(SDL_Window* window, AppState& state, DialogAction action) {
    auto* ctx = new DialogCallbackContext{&state.dialog_queue, action};

    static const SDL_DialogFileFilter kJarFilters[] = {
        {"Minecraft / Mod JAR & ZIP", "jar;zip"},
        {"Все файлы", "*"},
    };
    static const SDL_DialogFileFilter kJsonFilters[] = {
        {"Профиль MMEP (JSON)", "json"},
        {"Все файлы", "*"},
    };
    static const SDL_DialogFileFilter kGlbFilters[] = {
        {"glTF 2.0 Binary", "glb"},
    };
    static const SDL_DialogFileFilter kObjFilters[] = {
        {"Wavefront OBJ", "obj"},
    };
    static const SDL_DialogFileFilter kSchemFilters[] = {
        {"Sponge Schematic v2", "schem"},
    };
    static const SDL_DialogFileFilter kPngFilters[] = {
        {"PNG Image (HD Render)", "png"},
    };
    static const SDL_DialogFileFilter kMrpackFilters[] = {
        {"Modrinth Modpack (.mrpack)", "mrpack"},
        {"Все файлы", "*"},
    };

    switch (action) {
        case DialogAction::OpenWorldFolder:
        case DialogAction::ScanInstanceFolder:
        case DialogAction::AddModsFolder:
        case DialogAction::AddResourcePackFolder:
            SDL_ShowOpenFolderDialog(on_sdl_dialog_completed, ctx, window, nullptr, false);
            break;

        case DialogAction::SelectVanillaJar:
        case DialogAction::AddModFile:
        case DialogAction::AddResourcePackFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kJarFilters, 2, nullptr, false);
            break;

        case DialogAction::LoadProfileJson:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kJsonFilters, 2, nullptr, false);
            break;

        case DialogAction::SaveProfileJson:
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kJsonFilters, 2, "mmep_profile.json");
            break;

        case DialogAction::ExportOutputFile:
            if (state.export_format == ExportFormat::Glb) {
                SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kGlbFilters, 1, "mmep_export.glb");
            } else if (state.export_format == ExportFormat::Obj) {
                SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kObjFilters, 1, "mmep_export.obj");
            } else {
                SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kSchemFilters, 1, "mmep_export.schem");
            }
            break;

        case DialogAction::ExportIndevPng:
            SDL_ShowSaveFileDialog(on_sdl_dialog_completed, ctx, window, kPngFilters, 1, "mmep_indev_hd.png");
            break;

        case DialogAction::ImportMrpackFile:
            SDL_ShowOpenFileDialog(on_sdl_dialog_completed, ctx, window, kMrpackFilters, 2, nullptr, false);
            break;

        case DialogAction::None:
            delete ctx;
            break;
    }
}

void process_pending_dialogs(AppState& state) {
    const auto events = state.dialog_queue.drain();
    for (const auto& ev : events) {
        if (ev.path.empty()) {
            continue;
        }
        switch (ev.action) {
            case DialogAction::OpenWorldFolder:
                state.open_world(ev.path);
                break;
            case DialogAction::ScanInstanceFolder:
                state.scan_and_add_instance(ev.path);
                break;
            case DialogAction::SelectVanillaJar:
                state.set_vanilla_jar(ev.path);
                break;
            case DialogAction::AddModFile:
                state.add_mod_source(ev.path);
                break;
            case DialogAction::AddModsFolder:
                state.add_mods_from_directory(ev.path);
                break;
            case DialogAction::AddResourcePackFile:
            case DialogAction::AddResourcePackFolder:
                state.add_resource_pack_source(ev.path);
                break;
            case DialogAction::SaveProfileJson:
                state.save_asset_profile(ev.path);
                break;
            case DialogAction::LoadProfileJson:
                state.load_asset_profile(ev.path);
                break;
            case DialogAction::ExportOutputFile:
                state.start_export_job(ev.path);
                break;
            case DialogAction::ExportIndevPng:
                state.hd_screenshot.pending_output_path = ev.path;
                if (!state.has_loaded_3d_scene && state.session != nullptr && !state.is_job_running()) {
                    state.start_viewport_mesh_job();
                }
                break;
            case DialogAction::ImportMrpackFile:
                state.start_mrpack_install_and_mount(ev.path);
                break;
            case DialogAction::None:
                break;
        }
    }
}

bool draw_desktop_ui(
    SDL_Window* window,
    AppState& state,
    const mmep::render::VoxelRenderer& renderer,
    float dt_seconds) {
    bool keep_running = true;
    const UiColors colors = make_ui_colors(state.accent);

    handle_global_shortcuts(window, state);

    // 1. Классическое десктопное главное меню
    if (ImGui::BeginMainMenuBar()) {
        const bool busy = state.is_job_running();

        if (ImGui::BeginMenu("Файл")) {
            if (ImGui::MenuItem("Открыть папку мира...", "Ctrl+O", false, !busy)) {
                open_native_dialog(window, state, DialogAction::OpenWorldFolder);
            }
            if (ImGui::MenuItem("Сканировать папку инстанса...", nullptr, false, !busy)) {
                open_native_dialog(window, state, DialogAction::ScanInstanceFolder);
            }
            if (ImGui::MenuItem("Выбрать client.jar...", nullptr, false, !busy)) {
                open_native_dialog(window, state, DialogAction::SelectVanillaJar);
            }
            ImGui::Separator();

            const bool can_save =
                (state.session != nullptr && !state.session->is_read_only() &&
                 !busy && state.session->dirty_chunk_count() > 0);
            if (ImGui::MenuItem("Сохранить изменения мира", "Ctrl+S", false, can_save)) {
                state.show_save_confirm_modal = true;
            }
            if (ImGui::BeginMenu("Автосохранение")) {
                ImGui::MenuItem("Включить автосохранение", nullptr, &state.autosave_enabled);
                ImGui::Separator();
                ImGui::TextDisabled("Интервал:");
                if (ImGui::MenuItem("Каждую 1 минуту", nullptr, state.autosave_interval_sec == 60)) {
                    state.autosave_interval_sec = 60;
                }
                if (ImGui::MenuItem("Каждые 2 минуты (рек.)", nullptr, state.autosave_interval_sec == 120)) {
                    state.autosave_interval_sec = 120;
                }
                if (ImGui::MenuItem("Каждые 5 минут", nullptr, state.autosave_interval_sec == 300)) {
                    state.autosave_interval_sec = 300;
                }
                if (ImGui::MenuItem("Каждые 10 минут", nullptr, state.autosave_interval_sec == 600)) {
                    state.autosave_interval_sec = 600;
                }
                ImGui::Separator();
                ImGui::TextDisabled("Режим записи:");
                if (ImGui::MenuItem(
                        "Изолированный снимок (безопасно)",
                        nullptr,
                        !state.autosave_write_directly_to_world)) {
                    state.autosave_write_directly_to_world = false;
                }
                if (ImGui::MenuItem(
                        "Прямо в файлы мира (.mmep.bak)",
                        nullptr,
                        state.autosave_write_directly_to_world)) {
                    state.autosave_write_directly_to_world = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Сделать авто-снимок сейчас", nullptr, false, can_save)) {
                    state.run_manual_autosave_now();
                }
                if (state.pending_autosave_recovery.has_value()) {
                    if (ImGui::MenuItem("Восстановить найденный снимок...")) {
                        state.show_autosave_restore_modal = true;
                    }
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Закрыть мир", nullptr, false, state.session != nullptr && !busy)) {
                state.close_world();
            }
            ImGui::Separator();

            if (ImGui::MenuItem("Сохранить профиль ассетов (JSON)...")) {
                open_native_dialog(window, state, DialogAction::SaveProfileJson);
            }
            if (ImGui::MenuItem("Загрузить профиль ассетов (JSON)...", nullptr, false, !busy)) {
                open_native_dialog(window, state, DialogAction::LoadProfileJson);
            }
            if (ImGui::MenuItem("Установить модпак Modrinth (.mrpack)...", nullptr, false,
                                !busy && !state.is_modrinth_job_running())) {
                open_native_dialog(window, state, DialogAction::ImportMrpackFile);
            }
            ImGui::Separator();

            const bool can_hd_png = (state.session != nullptr && !busy);
            if (ImGui::MenuItem("Сохранить HD-скриншот (.png)...", nullptr, false, can_hd_png)) {
                open_native_dialog(window, state, DialogAction::ExportIndevPng);
            }
            ImGui::Separator();

            if (ImGui::MenuItem("Выход", "Alt+F4")) {
                keep_running = false;
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Правка")) {
            const bool can_undo = (state.session != nullptr && !busy && state.session->can_undo());
            const bool can_redo = (state.session != nullptr && !busy && state.session->can_redo());
            if (ImGui::MenuItem("Отменить", "Ctrl+Z", false, can_undo)) {
                state.perform_undo();
            }
            if (ImGui::MenuItem("Повторить", "Ctrl+Y", false, can_redo)) {
                state.perform_redo();
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Вид")) {
            ImGui::MenuItem("Панель «Проект и Ресурсы»", nullptr, &state.show_left_panel);
            ImGui::MenuItem("Панель «Инструменты и Экспорт»", nullptr, &state.show_right_panel);
            ImGui::MenuItem("Журнал событий", nullptr, &state.show_log_panel);
            ImGui::MenuItem("Шпаргалка управления", nullptr, &state.show_controls_help);
            ImGui::Separator();
            if (ImGui::BeginMenu("Цветовой акцент")) {
                constexpr AccentPreset kPresets[] = {
                    AccentPreset::AmberCopper,
                    AccentPreset::EmeraldTeal,
                    AccentPreset::SteelBlue,
                };
                for (const auto p : kPresets) {
                    const bool selected = (state.accent == p);
                    if (ImGui::MenuItem(accent_preset_name(p).data(), nullptr, selected)) {
                        state.accent = p;
                        apply_desktop_colors(p);
                    }
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Сбросить раскладку панелей")) {
                state.show_left_panel = true;
                state.show_right_panel = true;
                state.request_layout_reset = true;
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Навигация")) {
            if (ImGui::MenuItem("2D Карта", "1", state.viewport_mode == ViewportMode::Map2D)) {
                state.set_viewport_mode(ViewportMode::Map2D);
            }
            if (ImGui::MenuItem("3D Перспектива", "2", state.viewport_mode == ViewportMode::Perspective3D)) {
                state.set_viewport_mode(ViewportMode::Perspective3D);
            }
            if (ImGui::MenuItem("Орто Сверху", "3", state.viewport_mode == ViewportMode::TopDownOrtho3D)) {
                state.set_viewport_mode(ViewportMode::TopDownOrtho3D);
            }
            if (ImGui::MenuItem("2.5D Изометрия", "4", state.viewport_mode == ViewportMode::IsometricIndev)) {
                state.set_viewport_mode(ViewportMode::IsometricIndev);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Загрузить 3D вокруг камеры", nullptr, false, state.session != nullptr)) {
                state.start_viewport_mesh_around_camera(false);
            }
            if (ImGui::MenuItem("Остановить 3D-прогрузку", "Esc", false, state.is_streaming_3d_running())) {
                state.cancel_background_job();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Обновить локальные инстансы")) {
                state.refresh_local_instances();
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Справка")) {
            if (ImGui::MenuItem("Открыть папку логов", nullptr, false, !state.active_log_path.empty())) {
                open_log_folder_in_os(state);
            }
            ImGui::MenuItem("Шпаргалка управления", nullptr, &state.show_controls_help);
            ImGui::Separator();
            if (ImGui::MenuItem("О программе MMEP")) {
                state.show_about_modal = true;
            }
            ImGui::EndMenu();
        }

        ImGui::EndMainMenuBar();
    }

    // 2. Расчёт геометрии главного рабочего поля (Header + DockSpace + StatusBar)
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float header_h = ImGui::GetFrameHeight() + 12.0f;
    const float status_h = ImGui::GetTextLineHeight() + 9.0f;
    const float dock_h = std::max(100.0f, viewport->WorkSize.y - header_h - status_h);

    draw_top_header_strip(
        window,
        state,
        colors,
        viewport->WorkPos,
        viewport->WorkSize.x,
        header_h);

    // 3. Основной DockSpace-хост с программным ImGuiDockBuilder
    const ImVec2 dock_pos(viewport->WorkPos.x, viewport->WorkPos.y + header_h);
    const ImVec2 dock_size(viewport->WorkSize.x, dock_h);

    ImGui::SetNextWindowPos(dock_pos);
    ImGui::SetNextWindowSize(dock_size);
    ImGui::SetNextWindowViewport(viewport->ID);

    const ImGuiWindowFlags host_flags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("##MMEP_DockHost", nullptr, host_flags);
    ImGui::PopStyleVar(3);

    const ImGuiID dockspace_id = ImGui::GetID("MMEP_MainDockSpace");
    ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_PassthruCentralNode);

    if (state.request_layout_reset) {
        state.request_layout_reset = false;
        ImGui::DockBuilderRemoveNode(dockspace_id);
        ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(dockspace_id, dock_size);

        ImGuiID dock_main = dockspace_id;
        ImGuiID dock_left = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Left, 0.22f, nullptr, &dock_main);
        ImGuiID dock_right = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Right, 0.27f, nullptr, &dock_main);

        ImGui::DockBuilderDockWindow("Проект и Ресурсы###LeftDock", dock_left);
        ImGui::DockBuilderDockWindow("Вьюпорт###CenterViewport", dock_main);
        ImGui::DockBuilderDockWindow("Инструменты###RightDock", dock_right);
        ImGui::DockBuilderFinish(dockspace_id);
    }

    ImGui::End();

    // 4. Содержимое трёх рабочих панелей + опциональный журнал
    if (state.show_left_panel) {
        draw_left_world_and_assets_panel(window, state);
    }
    draw_center_viewport(window, state, renderer, colors, dt_seconds);
    if (state.show_right_panel) {
        draw_right_inspector_panel(window, state);
    }
    draw_log_panel_if_open(state, colors);

    // 5. Нижняя строка состояния
    draw_bottom_status_bar(
        state,
        renderer,
        colors,
        ImVec2(viewport->WorkPos.x, viewport->WorkPos.y + viewport->WorkSize.y - status_h),
        viewport->WorkSize.x,
        status_h);

    // 6. Модальное окно подтверждения сохранения мира (.mmep.bak)
    if (state.show_save_confirm_modal) {
        ImGui::OpenPopup("Подтверждение сохранения мира");
        state.show_save_confirm_modal = false;
    }
    if (ImGui::BeginPopupModal(
            "Подтверждение сохранения мира",
            nullptr,
            ImGuiWindowFlags_AlwaysAutoResize)) {
        const std::size_t dirty = (state.session != nullptr) ? state.session->dirty_chunk_count() : 0;
        ImGui::Text("Будут перезаписаны измененные чанки: %zu", dirty);
        ImGui::TextDisabled("Для каждого затронутого .mca региона автоматически создается резервная копия .mmep.bak.");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::Button("Сохранить изменения", ImVec2(175.0f, 0.0f))) {
            state.save_world_changes();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Отмена", ImVec2(100.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // 6b. Модальное окно восстановления несохранённых правок из автосохранения
    if (state.show_autosave_restore_modal && state.pending_autosave_recovery.has_value()) {
        ImGui::OpenPopup("Восстановление автосохранения");
        state.show_autosave_restore_modal = false;
    }
    if (ImGui::BeginPopupModal(
            "Восстановление автосохранения",
            nullptr,
            ImGuiWindowFlags_AlwaysAutoResize)) {
        if (state.pending_autosave_recovery.has_value()) {
            const auto& info = *state.pending_autosave_recovery;
            const std::string ts = format_recovery_timestamp(info.saved_at_unix);
            ImGui::TextColored(colors.status_warn, "Обнаружены несохранённые правки после предыдущего сеанса!");
            ImGui::Spacing();
            ImGui::Text("Измерение : %s", info.dimension_id.c_str());
            ImGui::Text("Время     : %s", ts.c_str());
            ImGui::Text("Чанков    : %zu", info.chunks.size());
            ImGui::Spacing();
            ImGui::TextDisabled("Восстановление загрузит правки в память редактора (оригинальные .mca");
            ImGui::TextDisabled("не будут изменены, пока вы сами не нажмёте «Сохранить» / Ctrl+S).");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_hover);
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.06f, 0.07f, 0.08f, 1.0f));
            if (ImGui::Button("Восстановить правки", ImVec2(175.0f, 0.0f))) {
                state.restore_pending_autosave();
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopStyleColor(3);
            ImGui::SameLine();
            if (ImGui::Button("Удалить снимок", ImVec2(130.0f, 0.0f))) {
                state.discard_pending_autosave();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Позже", ImVec2(80.0f, 0.0f))) {
                ImGui::CloseCurrentPopup();
            }
        } else {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // 7. Модальное окно "О программе"
    if (state.show_about_modal) {
        ImGui::OpenPopup("О программе MMEP");
        state.show_about_modal = false;
    }
    if (ImGui::BeginPopupModal("О программе MMEP", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("MMEP - 3D World Editor & Exporter (v0.0.1)");
        ImGui::TextDisabled("Лицензия: MPL-2.0 (Clean-Room C++20)");
        ImGui::TextDisabled("Графический бэкенд: SDL3 + SDL_GPU (%s)", state.active_gpu_driver.c_str());
        ImGui::Separator();
        ImGui::TextWrapped(
            "NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.");
        ImGui::Spacing();
        if (ImGui::Button("Закрыть", ImVec2(110.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    return keep_running;
}

} // namespace mmep::desktop
