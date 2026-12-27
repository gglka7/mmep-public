// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_layout_internal.hpp"

#include "ui_icons.hpp"
#include "ui_panels.hpp"

#include "mmep/io/path_utf8.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>

namespace mmep::desktop {
namespace {

void open_dir_in_os(const std::filesystem::path& dir, AppState& state) {
    if (dir.empty()) return;
    const std::string url = "file://" + mmep::io::path_to_utf8(dir);
    if (!SDL_OpenURL(url.c_str())) {
        state.log_status(StatusSeverity::Info, "Папка: " + mmep::io::path_to_utf8(dir));
    }
}

ImVec4 mc_version_badge_color(std::string_view ver_label, std::int32_t dv) noexcept {
    if (ver_label.find("April") != std::string_view::npos || ver_label.find("potato") != std::string_view::npos) {
        return ImVec4(0.76f, 0.34f, 0.62f, 1.0f); // Пурпурный для April Fools
    }
    if (dv >= 4650 || ver_label.starts_with("26.")) {
        return ImVec4(0.24f, 0.56f, 0.86f, 1.0f); // Яркий синий для 26.x
    }
    if (dv >= 3953 || ver_label.starts_with("1.21")) {
        return ImVec4(0.22f, 0.62f, 0.44f, 1.0f); // Изумрудный для 1.21+
    }
    if (dv >= 2860 || ver_label.starts_with("1.20") || ver_label.starts_with("1.19") || ver_label.starts_with("1.18")) {
        return ImVec4(0.26f, 0.52f, 0.72f, 1.0f); // Спокойный бирюзовый для 1.18-1.20
    }
    if (dv >= 1519 || ver_label.starts_with("1.16") || ver_label.starts_with("1.17") || ver_label.starts_with("1.15") || ver_label.starts_with("1.14") || ver_label.starts_with("1.13")) {
        return ImVec4(0.76f, 0.52f, 0.20f, 1.0f); // Янтарный для 1.13-1.17
    }
    return ImVec4(0.56f, 0.42f, 0.74f, 1.0f);     // Фиолетовый для Legacy <=1.12
}

void draw_version_pill(std::string_view label, const ImVec4& tint) {
    if (label.empty()) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 tsz = ImGui::CalcTextSize(label.data(), label.data() + label.size());
    constexpr float kPadX = 6.0f;
    constexpr float kPadY = 2.0f;
    const ImVec2 box_max(pos.x + tsz.x + kPadX * 2.0f, pos.y + tsz.y + kPadY * 2.0f);
    const ImU32 bg = ImGui::ColorConvertFloat4ToU32(ImVec4(tint.x, tint.y, tint.z, 0.24f));
    const ImU32 brd = ImGui::ColorConvertFloat4ToU32(ImVec4(tint.x, tint.y, tint.z, 0.85f));
    const ImU32 txt = ImGui::ColorConvertFloat4ToU32(ImVec4(
        std::min(1.0f, tint.x + 0.32f),
        std::min(1.0f, tint.y + 0.32f),
        std::min(1.0f, tint.z + 0.32f),
        1.0f));
    dl->AddRectFilled(pos, box_max, bg, 4.0f);
    dl->AddRect(pos, box_max, brd, 4.0f, 0, 1.0f);
    dl->AddText(ImVec2(pos.x + kPadX, pos.y + kPadY), txt, label.data(), label.data() + label.size());
    ImGui::Dummy(ImVec2(box_max.x - pos.x, box_max.y - pos.y));
}

std::string format_world_size(std::uint64_t bytes) {
    char buf[32];
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.2f ГиБ", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f МиБ", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.0f КиБ", static_cast<double>(bytes) / 1024.0);
    } else {
        return "<1 КиБ";
    }
    return buf;
}

// Унифицированная карточка мира (icon.png 44x44 + название + бейдж версии MC + размер + кнопка папки)
bool draw_world_card(
    AppState& state,
    const UiColors& colors,
    const std::string& display_title,
    const std::filesystem::path& world_dir,
    const std::string& subtitle_extra,
    float card_w,
    int unique_id) {
    bool open_clicked = false;
    ImGui::PushID(unique_id);

    const CachedWorldCardMeta& meta = state.thumbnails.get_world_card_meta(world_dir);
    const ImTextureID icon_tex = state.thumbnails.get_world_icon(world_dir);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 9.0f));
    if (ImGui::BeginChild("##WorldCard", ImVec2(card_w, 76.0f),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const ImVec2 icon_p0 = ImGui::GetCursorScreenPos();
        constexpr float kIconSz = 50.0f;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (icon_tex != 0) {
            dl->AddImageRounded(
                icon_tex,
                icon_p0,
                ImVec2(icon_p0.x + kIconSz, icon_p0.y + kIconSz),
                ImVec2(0.0f, 0.0f),
                ImVec2(1.0f, 1.0f),
                IM_COL32_WHITE,
                5.0f);
            dl->AddRect(icon_p0, ImVec2(icon_p0.x + kIconSz, icon_p0.y + kIconSz),
                        ImGui::ColorConvertFloat4ToU32(colors.border), 5.0f, 0, 1.0f);
        } else {
            dl->AddRectFilled(icon_p0, ImVec2(icon_p0.x + kIconSz, icon_p0.y + kIconSz),
                              IM_COL32(28, 34, 46, 255), 5.0f);
            dl->AddRect(icon_p0, ImVec2(icon_p0.x + kIconSz, icon_p0.y + kIconSz),
                        ImGui::ColorConvertFloat4ToU32(colors.border), 5.0f, 0, 1.0f);
            draw_ui_icon(dl, ImVec2(icon_p0.x + 12.0f, icon_p0.y + 12.0f), 26.0f,
                         UiIcon::World, ImGui::ColorConvertFloat4ToU32(colors.accent));
        }
        ImGui::InvisibleButton("##WorldIconBtn", ImVec2(kIconSz, kIconSz));
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            open_clicked = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("Открыть мир: %s\n%s",
                              display_title.c_str(),
                              mmep::io::path_to_utf8(world_dir).c_str());
        }

        ImGui::SameLine(0.0f, 10.0f);
        ImGui::BeginGroup();

        // Верхняя строка: выровненное название мира + кнопки настроек и папки справа
        const float row_top_y = ImGui::GetCursorPosY();
        const float text_col_w = std::max(60.0f, ImGui::GetContentRegionAvail().x - 58.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colors.accent_subtle);
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 2.0f));
        if (ImGui::Button((display_title + "##OpenWorldName").c_str(), ImVec2(text_col_w, 24.0f))) {
            open_clicked = true;
        }
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("Нажмите, чтобы открыть мир\n%s", mmep::io::path_to_utf8(world_dir).c_str());
        }

        ImGui::SameLine(0.0f, 4.0f);
        ImGui::SetCursorPosY(row_top_y + 1.0f);
        {
            const auto* wbind = state.find_world_asset_binding(world_dir);
            std::error_code rec;
            const bool has_bundled_rp = std::filesystem::is_regular_file(world_dir / "resources.zip", rec) && !rec;
            bool missing_jar = false;
            if (wbind != nullptr && !wbind->client_jar.empty()) {
                std::error_code jec;
                missing_jar = !std::filesystem::is_regular_file(mmep::io::path_from_utf8(wbind->client_jar), jec) || jec;
            } else if (!state.has_vanilla_client_loaded()) {
                missing_jar = true;
            }
            const bool has_custom_cfg =
                (wbind != nullptr &&
                 (!wbind->client_jar.empty() || wbind->has_programmer_art_override ||
                  wbind->isolate_global_assets || wbind->open_mode_override != 0 ||
                  !wbind->mods.empty() || !wbind->resource_packs.empty())) ||
                has_bundled_rp;
            const ImU32 gear_tint = missing_jar
                ? ImGui::ColorConvertFloat4ToU32(colors.status_warn)
                : (has_custom_cfg
                       ? ImGui::ColorConvertFloat4ToU32(colors.accent)
                       : ImGui::ColorConvertFloat4ToU32(colors.text_muted));
            const char* gear_tip = missing_jar
                ? "Параметры открытия мира (не выбран или не найден client.jar!)"
                : (has_custom_cfg
                       ? "Параметры открытия мира (индивидуальные настройки / resources.zip)"
                       : "Параметры открытия мира (режим, client.jar, моды, ресурспаки)");
            if (draw_icon_tool_button(UiIcon::SettingsGear, "wopts_gear", gear_tip, 22.0f, false, colors, gear_tint)) {
                state.world_opts_target_dir = world_dir;
                state.world_opts_open_req = true;
            }
        }
        ImGui::SameLine(0.0f, 3.0f);
        ImGui::SetCursorPosY(row_top_y + 1.0f);
        if (draw_icon_tool_button(UiIcon::Folder, "open_wdir", "Открыть папку мира в проводнике", 22.0f, false, colors)) {
            open_dir_in_os(world_dir, state);
        }

        // Нижняя строка: яркий бейдж версии MC + размер + дата/измерения (строго по центру бейджа)
        ImGui::SetCursorPosY(row_top_y + 29.0f);
        const float pill_row_y = ImGui::GetCursorPosY();
        const std::string ver_txt = meta.mc_version_label.empty() ? "MC" : meta.mc_version_label;
        draw_version_pill(ver_txt, mc_version_badge_color(ver_txt, meta.data_version));
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetCursorPosY(pill_row_y + 2.0f);
        const std::string sz_str = format_world_size(meta.disk_size_bytes);
        if (!subtitle_extra.empty()) {
            ImGui::TextDisabled("%s • %s", sz_str.c_str(), subtitle_extra.c_str());
        } else if (meta.dimension_count > 1) {
            ImGui::TextDisabled("%s • %zu изм.", sz_str.c_str(), meta.dimension_count);
        } else {
            ImGui::TextDisabled("%s", sz_str.c_str());
        }

        ImGui::EndGroup();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::PopID();
    return open_clicked;
}

} // namespace

// =============================================================================
// Полноширинный студийный Стартовый экран MMEP Studio (карточки, сворачиваемые сборки, иконки и бейджи версий)
// =============================================================================
void draw_start_home_workspace(
    SDL_Window* window,
    AppState& state,
    const UiColors& colors,
    const ImVec2& pos,
    const ImVec2& size) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, colors.bg_canvas);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 14.0f));

    if (ImGui::Begin("##MMEP_StartHomeScreen", nullptr, flags)) {
        // 1. Полноширинная шапка: бренд + главные кнопки + защита миров
        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 12.0f));
        if (ImGui::BeginChild(
                "##StartHeroCard",
                ImVec2(-1.0f, 0.0f),
                ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
            const ImVec2 logo_pos = ImGui::GetCursorScreenPos();
            draw_ui_icon(
                ImGui::GetWindowDrawList(),
                ImVec2(logo_pos.x, logo_pos.y + 2.0f),
                28.0f,
                UiIcon::Cube3D,
                ImGui::ColorConvertFloat4ToU32(colors.accent));
            ImGui::Dummy(ImVec2(32.0f, 28.0f));
            ImGui::SameLine(0.0f, 8.0f);
            if (state.fonts.heading != nullptr) {
                ImGui::PushFont(state.fonts.heading);
            }
            ImGui::TextUnformatted("MMEP Studio");
            if (state.fonts.heading != nullptr) {
                ImGui::PopFont();
            }
            ImGui::SameLine(0.0f, 14.0f);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Редактор и экспортёр миров Minecraft Java 1.8–26.4+  •  MPL-2.0");

            ImGui::Spacing();

            if (draw_icon_button(UiIcon::Folder, "Открыть мир...", colors, true, ImVec2(158.0f, 32.0f))) {
                open_native_dialog(window, state, DialogAction::OpenWorldFolder);
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (draw_icon_button(UiIcon::Cube3D, "Структура...", colors, false, ImVec2(138.0f, 32.0f))) {
                open_native_dialog(window, state, DialogAction::OpenStructureAsWorld);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Открыть файл .litematic / .schem / .nbt в отдельной вкладке (3D просмотр, правка и экспорт в Blender)");
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (draw_icon_button(UiIcon::History, "Проект .mmep...", colors, false, ImVec2(148.0f, 32.0f))) {
                open_native_dialog(window, state, DialogAction::LoadMmepProjectFile);
            }
            ImGui::SameLine(0.0f, 6.0f);
            char home_mods_btn[64];
            std::snprintf(home_mods_btn, sizeof(home_mods_btn), "Моды и Ресурсы (%zu)", state.asset_profile.mods.size());
            if (draw_icon_button(UiIcon::ModPuzzle, home_mods_btn, colors, false, ImVec2(188.0f, 32.0f),
                                 ImGui::ColorConvertFloat4ToU32(colors.accent))) {
                state.mods_manager_tab = 0;
                state.show_mods_manager_modal = true;
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (draw_icon_button(UiIcon::JavaJar, "client.jar...", colors, false, ImVec2(124.0f, 32.0f))) {
                open_native_dialog(window, state, DialogAction::SelectVanillaJar);
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (draw_icon_button(
                    UiIcon::DownloadCloud,
                    "Скачать client.jar",
                    colors,
                    !state.has_vanilla_client_loaded(),
                    ImVec2(172.0f, 32.0f))) {
                state.open_mojang_downloader();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Скачать официальный client.jar (1.12.2–26.4+)");
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (draw_icon_button(UiIcon::SettingsGear, "Настройки", colors, false, ImVec2(120.0f, 32.0f))) {
                state.show_preferences_modal = true;
            }

            ImGui::SameLine(0.0f, 14.0f);
            if (ImGui::Checkbox("Безопасная копия", &state.settings.safe_world_copy_mode)) {
                state.apply_settings_to_runtime();
                state.save_settings();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Защищает оригинальную папку мира от случайной перезаписи (рекомендуется)");
            }
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::Checkbox("Read-Only", &state.open_read_only);
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        // 1b. Неблокирующее уведомление о сбое предыдущей сессии (crash.log / crash.dmp)
        if (state.previous_crash_detected && !state.dismiss_crash_banner) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.32f, 0.14f, 0.14f, 0.94f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 9.0f));
            if (ImGui::BeginChild(
                    "##StartCrashBanner",
                    ImVec2(-1.0f, 0.0f),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                ImGui::TextColored(colors.status_err, "Обнаружен отчёт о сбое предыдущего запуска");
                ImGui::SameLine(0.0f, 12.0f);
                ImGui::TextDisabled("Можно собрать готовый ZIP-архив для отправки разработчику.");
                ImGui::Spacing();
                if (draw_icon_small_button(UiIcon::ExportOut, "Собрать баг-репорт (.zip)", colors, true)) {
                    state.generate_bug_report_zip();
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (draw_icon_small_button(UiIcon::Folder, "Открыть папку логов", colors)) {
                    if (!state.active_log_path.empty()) {
                        open_dir_in_os(state.active_log_path.parent_path(), state);
                    }
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::SmallButton("Скрыть##HideCrashBanner")) {
                    state.dismiss_crash_banner = true;
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        // 2. Уведомление, если client.jar ещё не подключён
        if (!state.has_vanilla_client_loaded()) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.28f, 0.21f, 0.11f, 0.94f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 9.0f));
            if (ImGui::BeginChild(
                    "##StartMissingClientJar",
                    ImVec2(-1.0f, 0.0f),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                ImGui::TextColored(colors.status_warn, "Файл текстур Minecraft (client.jar) не подключён");
                ImGui::SameLine(0.0f, 12.0f);
                ImGui::TextDisabled("Без него блоки в 3D отображаются упрощёнными цветами.");
                ImGui::Spacing();
                if (!state.discovered_client_jars.empty()) {
                    const std::string jar_name =
                        format_client_jar_label(state.discovered_client_jars.front());
                    const std::string btn = "Подключить найденный: " + jar_name;
                    if (draw_icon_small_button(UiIcon::Check, btn.c_str(), colors, true)) {
                        state.set_vanilla_jar(state.discovered_client_jars.front());
                    }
                    ImGui::SameLine();
                }
                if (draw_icon_small_button(UiIcon::JavaJar, "Выбрать вручную...", colors)) {
                    open_native_dialog(window, state, DialogAction::SelectVanillaJar);
                }
                ImGui::SameLine();
                if (draw_icon_small_button(UiIcon::DownloadCloud, "Скачать с Mojang...", colors, true)) {
                    state.open_mojang_downloader();
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        // 3. Неблокирующий блок восстановления автосохранений (с расширенной колонкой действий — без обрезки «Уда...»!)
        if (!state.global_autosaves.empty()) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.15f, 0.20f, 0.28f, 0.94f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 10.0f));
            if (ImGui::BeginChild(
                    "##StartGlobalAutosaves",
                    ImVec2(-1.0f, 0.0f),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                ImGui::TextColored(
                    colors.accent_hover,
                    "Несохранённые автосохранения (%zu карт) — выберите нужное:",
                    state.global_autosaves.size());
                ImGui::SameLine();
                if (draw_icon_small_button(UiIcon::Refresh, "Обновить##RefGlobAs", colors)) {
                    state.refresh_global_autosaves();
                }
                ImGui::Spacing();

                int restore_idx = -1;
                int discard_idx = -1;
                if (ImGui::BeginTable(
                        "##GlobalAutosavesTable",
                        5,
                        ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("Мир", ImGuiTableColumnFlags_WidthStretch, 1.4f);
                    ImGui::TableSetupColumn("Тип", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                    ImGui::TableSetupColumn("Чанки", ImGuiTableColumnFlags_WidthFixed, 92.0f);
                    ImGui::TableSetupColumn("Время", ImGuiTableColumnFlags_WidthFixed, 138.0f);
                    ImGui::TableSetupColumn("Действие", ImGuiTableColumnFlags_WidthFixed, 224.0f);
                    ImGui::TableHeadersRow();

                    for (std::size_t i = 0; i < state.global_autosaves.size(); ++i) {
                        const auto& as = state.global_autosaves[i];
                        ImGui::TableNextRow();
                        ImGui::PushID(static_cast<int>(i + 5000));

                        ImGui::TableSetColumnIndex(0);
                        ImGui::TextUnformatted(as.world_name.c_str());
                        if (!as.world_dir.empty() && ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("%s\nИзмерение: %s",
                                              mmep::io::path_to_utf8(as.world_dir).c_str(),
                                              as.dimension_id.c_str());
                        }

                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextDisabled("%s (%zu верс.)", as.kind_label.c_str(), as.version_count);

                        ImGui::TableSetColumnIndex(2);
                        ImGui::Text("%zu ч.", as.chunk_count);

                        ImGui::TableSetColumnIndex(3);
                        ImGui::TextDisabled("%s", format_unix_datetime_local(as.saved_at_unix).c_str());

                        ImGui::TableSetColumnIndex(4);
                        ImGui::BeginDisabled(as.world_dir.empty());
                        if (draw_icon_small_button(UiIcon::History, "Восстановить", colors, true)) {
                            restore_idx = static_cast<int>(i);
                        }
                        ImGui::EndDisabled();
                        ImGui::SameLine(0.0f, 6.0f);
                        if (draw_icon_small_button(UiIcon::Trash, "Удалить", colors)) {
                            discard_idx = static_cast<int>(i);
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                if (restore_idx >= 0) {
                    state.open_and_restore_global_autosave(static_cast<std::size_t>(restore_idx));
                } else if (discard_idx >= 0) {
                    state.discard_global_autosave(static_cast<std::size_t>(discard_idx));
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        ImGui::Spacing();

        // 4. Полноширинная двухколоночная студийная область (68% слева / 32% справа, 0 пустых полей!)
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float right_w = std::clamp(avail_w * 0.31f, 300.0f, 440.0f);
        const float left_w = std::max(400.0f, avail_w - right_w - 12.0f);

        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
        if (ImGui::BeginChild("##StartLeftWorlds", ImVec2(left_w, 0.0f), ImGuiChildFlags_Borders)) {
            const float inner_w = ImGui::GetContentRegionAvail().x;
            const int card_cols = std::clamp(static_cast<int>(inner_w / 320.0f), 1, 3);
            const float card_gap = 8.0f;
            const float card_w = std::max(220.0f, (inner_w - card_gap * static_cast<float>(card_cols - 1)) / static_cast<float>(card_cols));

            // 4.1 Недавние миры — сворачиваемая секция с карточками!
            char rec_hdr[64];
            std::snprintf(rec_hdr, sizeof(rec_hdr), "Недавние миры (%zu)###StartRecentSec",
                          state.settings.recent_worlds.size());
            if (ImGui::CollapsingHeader(rec_hdr, state.start_recent_expanded ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
                state.start_recent_expanded = true;
                if (state.settings.recent_worlds.empty()) {
                    ImGui::TextDisabled("История открытых миров пока пуста. Нажмите «Открыть мир...» выше.");
                } else {
                    std::filesystem::path pending_open;
                    for (std::size_t i = 0; i < state.settings.recent_worlds.size(); ++i) {
                        const auto& r = state.settings.recent_worlds[i];
                        if ((i % static_cast<std::size_t>(card_cols)) != 0) {
                            ImGui::SameLine(0.0f, card_gap);
                        }
                        const auto wpath = mmep::io::path_from_utf8(r.path);
                        const std::string when = format_unix_datetime_local(r.last_opened_unix);
                        if (draw_world_card(state, colors, r.name, wpath, when, card_w, static_cast<int>(i + 100))) {
                            pending_open = wpath;
                        }
                    }
                    if (!pending_open.empty()) {
                        if (state.settings.prompt_open_options_on_world_click) {
                            state.world_opts_target_dir = pending_open;
                            state.world_opts_open_req = true;
                        } else {
                            state.open_world(pending_open);
                        }
                    }
                }
            } else {
                state.start_recent_expanded = false;
            }

            ImGui::Spacing();
            ImGui::SeparatorText("Сборки и миры из лаунчеров");
            if (draw_icon_small_button(UiIcon::Refresh, "Обновить сборки", colors)) {
                state.thumbnails.clear_metadata();
                state.refresh_local_instances();
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (draw_icon_small_button(UiIcon::Folder, "Добавить папку сборки...", colors)) {
                open_native_dialog(window, state, DialogAction::ScanInstanceFolder);
            }

            ImGui::SameLine(0.0f, 10.0f);
            if (ImGui::SmallButton("Развернуть все")) {
                for (const auto& inst : state.local_instances) {
                    state.start_instances_expanded[mmep::io::path_to_utf8(inst.root_dir)] = true;
                }
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton("Свернуть все")) {
                for (const auto& inst : state.local_instances) {
                    state.start_instances_expanded[mmep::io::path_to_utf8(inst.root_dir)] = false;
                }
            }

            ImGui::Spacing();
            if (state.local_instances.empty()) {
                ImGui::TextDisabled("Сборки лаунчеров (.minecraft / Prism / Modrinth / MultiMC) не найдены.");
            } else {
                const float inst_inner_w = std::max(240.0f, ImGui::GetContentRegionAvail().x - 22.0f);
                const int w_cols = std::clamp(static_cast<int>(inst_inner_w / 300.0f), 1, 3);
                const float w_card_w = std::max(210.0f, (inst_inner_w - card_gap * static_cast<float>(w_cols - 1)) / static_cast<float>(w_cols));

                for (std::size_t i = 0; i < state.local_instances.size(); ++i) {
                    const auto& inst = state.local_instances[i];
                    const std::string key = mmep::io::path_to_utf8(inst.root_dir);
                    auto [eit, inserted] = state.start_instances_expanded.emplace(key, !inst.worlds.empty() && i < 4);
                    bool& expanded = eit->second;

                    ImGui::PushID(static_cast<int>(i + 1000));
                    const std::string_view launcher_sv = mmep::assets::launcher_kind_name(inst.launcher);
                    const UiIcon l_icon = launcher_icon_for_name(launcher_sv);
                    const ImU32 l_tint = launcher_tint_for_name(launcher_sv);

                    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_header);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
                    if (ImGui::BeginChild(
                            "##InstCard",
                            ImVec2(-1.0f, 0.0f),
                            ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                        // Заголовок сворачиваемой карточки сборки
                        if (ImGui::SmallButton(expanded ? "v##ExpInst" : ">##ExpInst")) {
                            expanded = !expanded;
                        }
                        ImGui::SameLine(0.0f, 6.0f);
                        const ImVec2 ipos = ImGui::GetCursorScreenPos();
                        draw_ui_icon(ImGui::GetWindowDrawList(), ImVec2(ipos.x, ipos.y + 1.0f), 18.0f, l_icon, l_tint);
                        ImGui::Dummy(ImVec2(20.0f, 18.0f));
                        ImGui::SameLine(0.0f, 5.0f);
                        if (ImGui::Selectable((inst.name + "##InstTitleSel").c_str(), false,
                                              ImGuiSelectableFlags_None, ImVec2(std::min(240.0f, ImGui::CalcTextSize(inst.name.c_str()).x + 8.0f), 0.0f))) {
                            expanded = !expanded;
                        }
                        if (inst.minecraft_version.has_value() && !inst.minecraft_version->empty()) {
                            ImGui::SameLine(0.0f, 6.0f);
                            draw_version_pill(*inst.minecraft_version, mc_version_badge_color(*inst.minecraft_version, 0));
                        }
                        ImGui::SameLine(0.0f, 8.0f);
                        ImGui::TextDisabled("%.*s • миров: %zu • модов: %zu • паков: %zu",
                                            static_cast<int>(launcher_sv.size()),
                                            launcher_sv.data(),
                                            inst.worlds.size(),
                                            inst.mods.size(),
                                            inst.resource_packs.size());

                        // Кнопки справа: Подключить ассеты + Папка сборки
                        const float right_btns_w = 186.0f;
                        const float avail_x = ImGui::GetWindowContentRegionMax().x - right_btns_w;
                        if (avail_x > ImGui::GetCursorPosX() + 8.0f) {
                            ImGui::SameLine();
                            ImGui::SetCursorPosX(avail_x);
                        }
                        if (draw_icon_small_button(UiIcon::ModPuzzle, "Ассеты", colors)) {
                            state.apply_instance_assets(inst);
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Подключить client.jar, моды и ресурспаки этой сборки");
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (draw_icon_small_button(UiIcon::Folder, "Папка", colors)) {
                            open_dir_in_os(inst.game_dir.empty() ? inst.root_dir : inst.game_dir, state);
                        }

                        if (expanded) {
                            if (inst.worlds.empty()) {
                                ImGui::Spacing();
                                ImGui::TextDisabled("  В этой сборке пока нет сохранённых миров (saves/).");
                            } else {
                                ImGui::Spacing();
                                std::filesystem::path pending_w;
                                for (std::size_t w = 0; w < inst.worlds.size(); ++w) {
                                    if ((w % static_cast<std::size_t>(w_cols)) != 0) {
                                        ImGui::SameLine(0.0f, card_gap);
                                    }
                                    if (draw_world_card(
                                            state,
                                            colors,
                                            inst.worlds[w].name,
                                            inst.worlds[w].path,
                                            "",
                                            w_card_w,
                                            static_cast<int>(i * 512 + w + 20000))) {
                                        pending_w = inst.worlds[w].path;
                                    }
                                }
                                if (!pending_w.empty()) {
                                    if (state.settings.prompt_open_options_on_world_click) {
                                        state.world_opts_target_dir = pending_w;
                                        state.world_opts_open_req = true;
                                    } else {
                                        if (state.vfs_indexed_files == 0) {
                                            state.apply_instance_assets(inst);
                                        }
                                        state.open_world(pending_w);
                                    }
                                }
                            }
                        }
                    }
                    ImGui::EndChild();
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor();
                    ImGui::Spacing();
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        ImGui::SameLine(0.0f, 12.0f);

        // Правая колонка: Стек ресурсов + Тестовые миры + Вкладки
        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
        if (ImGui::BeginChild("##StartRightEnv", ImVec2(right_w, 0.0f), ImGuiChildFlags_Borders)) {
            ImGui::SeparatorText("Общий стек ресурсов");
            if (state.has_vanilla_client_loaded()) {
                ImGui::TextColored(
                    colors.status_ok,
                    "client.jar: %s",
                    format_client_jar_label(state.asset_profile.vanilla_client_jar).c_str());
                ImGui::SameLine();
                if (draw_icon_tool_button(UiIcon::Folder, "open_cjar_home", "Открыть папку client.jar", 20.0f, false, colors)) {
                    open_dir_in_os(state.asset_profile.vanilla_client_jar.parent_path(), state);
                }
            } else {
                ImGui::TextColored(colors.status_warn, "client.jar: не выбран");
            }
            ImGui::TextDisabled("Общих модов: %zu  |  Паков: %zu  |  VFS: %zu",
                                state.asset_profile.mods.size(),
                                state.asset_profile.resource_packs.size(),
                                state.vfs_indexed_files);

            ImGui::Spacing();
            if (draw_icon_button(UiIcon::ModPuzzle, "Менеджер модов и ресурсов...", colors, true, ImVec2(-1.0f, 28.0f))) {
                state.mods_manager_tab = 0;
                state.show_mods_manager_modal = true;
            }
            if (draw_icon_button(
                    UiIcon::DownloadCloud,
                    "Скачать client.jar (Mojang)...",
                    colors,
                    !state.has_vanilla_client_loaded(),
                    ImVec2(-1.0f, 26.0f))) {
                state.open_mojang_downloader();
            }
            if (draw_icon_button(UiIcon::ResourcePack, "Ресурспаки с Modrinth...", colors, false, ImVec2(-1.0f, 26.0f))) {
                state.modrinth.project_type = mmep::net::ModrinthProjectType::ResourcePack;
                state.mods_manager_tab = 4;
                state.show_mods_manager_modal = true;
            }
            if (draw_icon_button(UiIcon::Folder, "Добавить папку модов...", colors, false, ImVec2(-1.0f, 26.0f))) {
                open_native_dialog(window, state, DialogAction::AddModsFolder);
            }
            if (draw_icon_button(UiIcon::InstanceBox, "Установить модпак (.mrpack)...", colors, false, ImVec2(-1.0f, 26.0f))) {
                open_native_dialog(window, state, DialogAction::ImportMrpackFile);
            }

            ImGui::Spacing();
            ImGui::SeparatorText("Открытые вкладки карт");
            if (state.open_docs.empty()) {
                ImGui::TextDisabled("Можно открывать сразу несколько миров во вкладках сверху.");
            } else {
                for (int di = 0; di < static_cast<int>(state.open_docs.size()); ++di) {
                    const auto& d = *state.open_docs[static_cast<std::size_t>(di)];
                    if (draw_icon_button(
                            UiIcon::World,
                            (d.display_name + "##home_open_" + std::to_string(d.id)).c_str(),
                            colors,
                            false,
                            ImVec2(-1.0f, 26.0f))) {
                        state.activate_doc_tab(di);
                    }
                }
            }

            ImGui::Spacing();
            ImGui::SeparatorText("Быстрая памятка");
            ImGui::TextDisabled("1 / 2 / 3  — 2D Карта / 3D / 2.5D");
            ImGui::TextDisabled("WASD + ПКМ — полёт (%s вверх / %s вниз)",
                                key_display_name(state.settings.keys.fly_up),
                                key_display_name(state.settings.keys.fly_down));
            ImGui::TextDisabled("%s          — консоль (/tp, /gm, /border)",
                                key_display_name(state.settings.keys.open_command_bar));
            ImGui::TextDisabled("Ctrl+,     — Настройки и клавиши");
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }

    // Модальное окно индивидуальных параметров открытия мира (строго per-world, кнопка ⚙ на карточке)
    if (state.world_opts_open_req) {
        ImGui::OpenPopup("Параметры открытия мира##WorldOpenOptsModal");
        state.world_opts_open_req = false;
    }
    ImGui::SetNextWindowSize(ImVec2(580.0f, 0.0f), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("Параметры открытия мира##WorldOpenOptsModal", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const auto& target_dir = state.world_opts_target_dir;
        ImGui::TextColored(colors.accent_hover, "%s", mmep::io::path_to_utf8(target_dir.filename()).c_str());
        ImGui::TextDisabled("%s", mmep::io::path_to_utf8(target_dir).c_str());

        std::error_code rp_ec;
        const bool has_bundled_rp =
            std::filesystem::is_regular_file(target_dir / "resources.zip", rp_ec) && !rp_ec;
        if (has_bundled_rp) {
            ImGui::TextColored(colors.status_ok, "Встроенный resources.zip: найден (подключится автоматически)");
        } else {
            ImGui::TextDisabled("Встроенный resources.zip: отсутствует");
        }
        ImGui::Separator();

        WorldAssetBinding cur{};
        const bool had_binding = (state.find_world_asset_binding(target_dir) != nullptr);
        if (const auto* existing = state.find_world_asset_binding(target_dir)) {
            cur = *existing;
        } else {
            cur.world_path = mmep::io::path_to_utf8(target_dir);
        }

        const char* mode_items[] = {
            "По умолчанию (как на стартовом экране)",
            "Только чтение (Read-Only)",
            "Безопасная копия (Safe Copy Mode)",
            "Прямая запись в оригинальный мир",
        };
        int mode_idx = std::clamp(cur.open_mode_override, 0, 3);
        ImGui::TextUnformatted("Режим открытия этого мира:");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo("##WOModeCombo", &mode_idx, mode_items, 4)) {
            cur.open_mode_override = mode_idx;
            state.upsert_world_asset_binding(target_dir, cur);
            state.save_settings();
        }
        if (mode_idx == 3) {
            ImGui::TextColored(colors.status_warn, "Внимание: правки будут сохраняться напрямую в исходную папку мира.");
        }

        ImGui::Spacing();
        ImGui::TextUnformatted("client.jar для этого мира:");
        ImGui::SetNextItemWidth(-1.0f);
        const std::string cur_jar_lbl = cur.client_jar.empty()
            ? "Авто / по умолчанию"
            : format_client_jar_label(mmep::io::path_from_utf8(cur.client_jar));
        if (ImGui::BeginCombo("##WOJarCombo", cur_jar_lbl.c_str())) {
            if (ImGui::Selectable("Авто / по умолчанию", cur.client_jar.empty())) {
                cur.client_jar.clear();
                state.upsert_world_asset_binding(target_dir, cur);
                state.save_settings();
            }
            for (std::size_t ji = 0; ji < state.discovered_client_jars.size(); ++ji) {
                const auto& j = state.discovered_client_jars[ji];
                ImGui::PushID(static_cast<int>(ji));
                const std::string jp = mmep::io::path_to_utf8(j);
                const std::string jl = std::string(is_mmep_cached_client_jar(j) ? "[Кэш] " : "[Лаунчер] ") + format_client_jar_label(j);
                if (ImGui::Selectable(jl.c_str(), cur.client_jar == jp)) {
                    cur.client_jar = jp;
                    state.upsert_world_asset_binding(target_dir, cur);
                    state.save_settings();
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }

        ImGui::Spacing();
        const char* pa_items[] = {"Авто (по версии мира)", "Выкл (современная ванилла)", "Вкл (Programmer Art)"};
        int pa_idx = !cur.has_programmer_art_override ? 0 : (cur.use_programmer_art ? 2 : 1);
        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::Combo("Текстуры##WOPaCombo", &pa_idx, pa_items, 3)) {
            cur.has_programmer_art_override = (pa_idx != 0);
            cur.use_programmer_art = (pa_idx == 2);
            state.upsert_world_asset_binding(target_dir, cur);
            state.save_settings();
        }

        if (ImGui::Checkbox("Изолировать от общего стека модов и ресурспаков##WOIsolate",
                            &cur.isolate_global_assets)) {
            state.upsert_world_asset_binding(target_dir, cur);
            state.save_settings();
        }

        ImGui::Spacing();
        ImGui::TextDisabled("Локальные моды мира: %zu  |  Локальные ресурспаки: %zu",
                            cur.mods.size(), cur.resource_packs.size());
        if (!cur.mods.empty() || !cur.resource_packs.empty()) {
            if (ImGui::BeginChild("##WOLocalList", ImVec2(-1.0f, 110.0f), ImGuiChildFlags_Borders)) {
                int rm_mod = -1;
                for (std::size_t mi = 0; mi < cur.mods.size(); ++mi) {
                    ImGui::PushID(static_cast<int>(mi + 100));
                    if (ImGui::Checkbox("##en", &cur.mods[mi].enabled)) {
                        state.upsert_world_asset_binding(target_dir, cur);
                        state.save_settings();
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("×")) rm_mod = static_cast<int>(mi);
                    ImGui::SameLine(0.0f, 6.0f);
                    const auto mp = mmep::io::path_from_utf8(cur.mods[mi].path);
                    ImGui::Text("[Мод] %s", mmep::io::path_to_utf8(mp.filename()).c_str());
                    ImGui::PopID();
                }
                if (rm_mod >= 0) {
                    cur.mods.erase(cur.mods.begin() + rm_mod);
                    state.upsert_world_asset_binding(target_dir, cur);
                    state.save_settings();
                }
                int rm_rp = -1;
                for (std::size_t ri = 0; ri < cur.resource_packs.size(); ++ri) {
                    ImGui::PushID(static_cast<int>(ri + 1000));
                    if (ImGui::Checkbox("##en", &cur.resource_packs[ri].enabled)) {
                        state.upsert_world_asset_binding(target_dir, cur);
                        state.save_settings();
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("×")) rm_rp = static_cast<int>(ri);
                    ImGui::SameLine(0.0f, 6.0f);
                    const auto rpp = mmep::io::path_from_utf8(cur.resource_packs[ri].path);
                    ImGui::Text("[Пак] %s", mmep::io::path_to_utf8(rpp.filename()).c_str());
                    ImGui::PopID();
                }
                if (rm_rp >= 0) {
                    cur.resource_packs.erase(cur.resource_packs.begin() + rm_rp);
                    state.upsert_world_asset_binding(target_dir, cur);
                    state.save_settings();
                }
            }
            ImGui::EndChild();
        }

        ImGui::Spacing();
        ImGui::Separator();
        if (draw_icon_button(UiIcon::Folder, "Открыть мир", colors, true, ImVec2(150.0f, 28.0f))) {
            const auto target = target_dir;
            ImGui::CloseCurrentPopup();
            state.open_world(target);
        }
        if (had_binding) {
            ImGui::SameLine(0.0f, 8.0f);
            if (draw_icon_button(UiIcon::Trash, "Сбросить привязку", colors, false, ImVec2(160.0f, 28.0f))) {
                state.remove_world_asset_binding(target_dir);
                state.save_settings();
            }
        }
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::Button("Закрыть", ImVec2(100.0f, 28.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    ImGui::End();

    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

} // namespace mmep::desktop
