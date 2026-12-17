// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_layout_internal.hpp"

#include "ui_icons.hpp"
#include "ui_panels.hpp"

#include "mmep/io/path_utf8.hpp"
#include "mmep/world/world_generator.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

namespace mmep::desktop {

// =============================================================================
// Полноэкранный приветственный экран MMEP Studio (компактная компоновка, иконки и мульти-автосейвы)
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
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 18.0f));

    if (ImGui::Begin("##MMEP_StartHomeScreen", nullptr, flags)) {
        const float max_content_w = std::min(1300.0f, ImGui::GetContentRegionAvail().x);
        const float pad_x = std::max(0.0f, (ImGui::GetContentRegionAvail().x - max_content_w) * 0.5f);
        if (pad_x > 4.0f) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad_x);
        }

        if (ImGui::BeginChild("##StartHomeInner", ImVec2(max_content_w, 0.0f), ImGuiChildFlags_None)) {
            // 1. Шапка: бренд + бейдж режима защиты + главные кнопки действий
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
                ImGui::TextDisabled("Редактор и экспортёр миров Minecraft Java 1.18–26.4+  •  MPL-2.0");

                ImGui::Spacing();

                if (draw_icon_button(UiIcon::Folder, "Открыть мир...", colors, true, ImVec2(168.0f, 32.0f))) {
                    open_native_dialog(window, state, DialogAction::OpenWorldFolder);
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (draw_icon_button(UiIcon::History, "Проект .mmep...", colors, false, ImVec2(158.0f, 32.0f))) {
                    open_native_dialog(window, state, DialogAction::LoadMmepProjectFile);
                }
                ImGui::SameLine(0.0f, 6.0f);
                char home_mods_btn[64];
                std::snprintf(home_mods_btn, sizeof(home_mods_btn), "Моды и Ресурсы (%zu)", state.asset_profile.mods.size());
                if (draw_icon_button(UiIcon::ModPuzzle, home_mods_btn, colors, false, ImVec2(186.0f, 32.0f),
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
                        ImVec2(168.0f, 32.0f))) {
                    state.open_mojang_downloader();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Загрузить официальный client.jar напрямую с серверов Mojang (1.18–26.4+, SHA-1)");
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (draw_icon_button(UiIcon::SettingsGear, "Настройки", colors, false, ImVec2(118.0f, 32.0f))) {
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
                            mmep::io::path_to_utf8(state.discovered_client_jars.front().filename());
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

            // 3. Неблокирующий блок восстановления автосохранений для ВСЕХ карт (выбор пользователя!)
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
                        ImGui::TableSetupColumn("Чанки", ImGuiTableColumnFlags_WidthFixed, 95.0f);
                        ImGui::TableSetupColumn("Время", ImGuiTableColumnFlags_WidthFixed, 132.0f);
                        ImGui::TableSetupColumn("Действие", ImGuiTableColumnFlags_WidthFixed, 188.0f);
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
                            ImGui::SameLine(0.0f, 4.0f);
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

            // 4. Двухколоночная студийная область: Недавние и Сборки лаунчеров слева + Стек ресурсов и Вкладки справа
            const float avail_w = ImGui::GetContentRegionAvail().x;
            const float left_w = std::max(360.0f, avail_w * 0.65f - 8.0f);
            const float right_w = std::max(250.0f, avail_w - left_w - 12.0f);

            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
            if (ImGui::BeginChild("##StartLeftWorlds", ImVec2(left_w, 0.0f), ImGuiChildFlags_Borders)) {
                ImGui::SeparatorText("Недавние миры");
                if (state.settings.recent_worlds.empty()) {
                    ImGui::TextDisabled("История открытых миров пока пуста. Нажмите «Открыть мир...» выше.");
                } else {
                    if (ImGui::BeginTable(
                            "##RecentWorldsTable",
                            3,
                            ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                                ImGuiTableFlags_SizingStretchProp)) {
                        ImGui::TableSetupColumn("Мир", ImGuiTableColumnFlags_WidthStretch, 1.35f);
                        ImGui::TableSetupColumn("Папка", ImGuiTableColumnFlags_WidthStretch, 2.0f);
                        ImGui::TableSetupColumn("Открыт", ImGuiTableColumnFlags_WidthFixed, 126.0f);
                        ImGui::TableHeadersRow();

                        for (std::size_t i = 0; i < state.settings.recent_worlds.size(); ++i) {
                            const auto& r = state.settings.recent_worlds[i];
                            ImGui::TableNextRow();
                            ImGui::PushID(static_cast<int>(i));

                            ImGui::TableSetColumnIndex(0);
                            if (ImGui::Selectable(
                                    r.name.c_str(),
                                    false,
                                    ImGuiSelectableFlags_SpanAllColumns)) {
                                state.open_world(mmep::io::path_from_utf8(r.path));
                            }
                            ImGui::TableSetColumnIndex(1);
                            ImGui::TextDisabled("%s", r.path.c_str());

                            ImGui::TableSetColumnIndex(2);
                            ImGui::TextDisabled("%s", format_unix_datetime_local(r.last_opened_unix).c_str());
                            ImGui::PopID();
                        }
                        ImGui::EndTable();
                    }
                }

                ImGui::Spacing();
                ImGui::SeparatorText("Сборки и миры из лаунчеров");
                if (draw_icon_small_button(UiIcon::Refresh, "Обновить сборки", colors)) {
                    state.refresh_local_instances();
                }
                ImGui::SameLine();
                if (draw_icon_small_button(UiIcon::Folder, "Добавить папку сборки...", colors)) {
                    open_native_dialog(window, state, DialogAction::ScanInstanceFolder);
                }

                ImGui::Spacing();
                if (state.local_instances.empty()) {
                    ImGui::TextDisabled("Сборки лаунчеров (.minecraft / Prism / Modrinth / MultiMC) не найдены.");
                } else {
                    for (std::size_t i = 0; i < state.local_instances.size(); ++i) {
                        const auto& inst = state.local_instances[i];
                        ImGui::PushID(static_cast<int>(i + 1000));
                        const std::string_view launcher_sv = mmep::assets::launcher_kind_name(inst.launcher);
                        const UiIcon l_icon = launcher_icon_for_name(launcher_sv);
                        const ImU32 l_tint = launcher_tint_for_name(launcher_sv);

                        ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
                        if (ImGui::BeginChild(
                                "##InstCard",
                                ImVec2(-1.0f, 0.0f),
                                ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                            const ImVec2 ipos = ImGui::GetCursorScreenPos();
                            draw_ui_icon(ImGui::GetWindowDrawList(), ipos, 18.0f, l_icon, l_tint);
                            ImGui::Dummy(ImVec2(22.0f, 18.0f));
                            ImGui::SameLine(0.0f, 4.0f);
                            ImGui::Text("%s", inst.name.c_str());
                            ImGui::SameLine(0.0f, 8.0f);
                            ImGui::TextDisabled("[%.*s]  •  модов: %zu  •  паков: %zu",
                                                static_cast<int>(launcher_sv.size()),
                                                launcher_sv.data(),
                                                inst.mods.size(),
                                                inst.resource_packs.size());

                            if (draw_icon_small_button(UiIcon::ModPuzzle, "Подключить ассеты сборки", colors)) {
                                state.apply_instance_assets(inst);
                            }

                            if (!inst.worlds.empty()) {
                                ImGui::Spacing();
                                for (std::size_t w = 0; w < inst.worlds.size(); ++w) {
                                    ImGui::PushID(static_cast<int>(w));
                                    if (w > 0 && (w % 3) != 0) {
                                        ImGui::SameLine(0.0f, 6.0f);
                                    }
                                    if (draw_icon_small_button(UiIcon::World, inst.worlds[w].name.c_str(), colors)) {
                                        if (state.vfs_indexed_files == 0) {
                                            state.apply_instance_assets(inst);
                                        }
                                        state.open_world(inst.worlds[w].path);
                                    }
                                    ImGui::PopID();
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

            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
            if (ImGui::BeginChild("##StartRightEnv", ImVec2(right_w, 0.0f), ImGuiChildFlags_Borders)) {
                ImGui::SeparatorText("Общий стек ресурсов");
                if (state.has_vanilla_client_loaded()) {
                    ImGui::TextColored(
                        colors.status_ok,
                        "client.jar: %s",
                        mmep::io::path_to_utf8(state.asset_profile.vanilla_client_jar.filename()).c_str());
                } else {
                    ImGui::TextColored(colors.status_warn, "client.jar: не выбран");
                }
                ImGui::TextDisabled("Общих модов: %zu  |  Паков: %zu",
                                    state.asset_profile.mods.size(),
                                    state.asset_profile.resource_packs.size());
                ImGui::TextDisabled("Проиндексировано файлов: %zu", state.vfs_indexed_files);

                ImGui::Spacing();
                if (draw_icon_button(UiIcon::ModPuzzle, "Менеджер модов и паков...", colors, true, ImVec2(-1.0f, 28.0f))) {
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
                if (draw_icon_button(UiIcon::Folder, "Добавить папку модов...", colors, false, ImVec2(-1.0f, 26.0f))) {
                    open_native_dialog(window, state, DialogAction::AddModsFolder);
                }
                if (draw_icon_button(UiIcon::DownloadCloud, "Каталог Modrinth...", colors, false, ImVec2(-1.0f, 26.0f))) {
                    state.mods_manager_tab = 4;
                    state.show_mods_manager_modal = true;
                }
                if (draw_icon_button(UiIcon::InstanceBox, "Установить модпак (.mrpack)...", colors, false, ImVec2(-1.0f, 26.0f))) {
                    open_native_dialog(window, state, DialogAction::ImportMrpackFile);
                }

                ImGui::Spacing();
                ImGui::SeparatorText("Тестовые и бенчмарк-миры");
                static bool s_force_regen_bench = false;
                const auto& bench_presets = mmep::world::bench_world_presets();
                const std::filesystem::path bench_root = state.bench_worlds_dir();
                const float col_w = std::max(100.0f, (ImGui::GetContentRegionAvail().x - 6.0f) * 0.5f);
                std::error_code bec;
                for (std::size_t bi = 0; bi < bench_presets.size(); ++bi) {
                    const auto& p = bench_presets[bi];
                    if ((bi % 2) == 1) {
                        ImGui::SameLine(0.0f, 6.0f);
                    }
                    const std::filesystem::path pdir = bench_root / mmep::io::path_from_utf8(p.folder_name);
                    const bool exists = std::filesystem::is_regular_file(pdir / "level.dat", bec) && !bec;
                    std::string btn_lbl = std::string(p.display_name) + "##BenchPreset_" + std::string(p.id);
                    if (draw_icon_button(
                            exists ? UiIcon::World : UiIcon::Plus,
                            btn_lbl.c_str(),
                            colors,
                            false,
                            ImVec2((bi % 2) == 0 ? col_w : -1.0f, 25.0f),
                            exists ? ImGui::ColorConvertFloat4ToU32(colors.status_ok) : 0U)) {
                        state.generate_and_open_bench_world(p.id, s_force_regen_bench);
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip(
                            "%.*s\n%s\nПапка: %s",
                            static_cast<int>(p.description.size()),
                            p.description.data(),
                            exists ? "Уже создан (нажмите, чтобы открыть)" : "Будет создан и открыт автоматически",
                            mmep::io::path_to_utf8(pdir).c_str());
                    }
                }
                ImGui::Checkbox("Пересоздать заново##BenchForceRegen", &s_force_regen_bench);
                ImGui::SameLine();
                if (draw_icon_small_button(UiIcon::Folder, "Папка##OpenBenchDir", colors)) {
                    std::filesystem::create_directories(bench_root, bec);
                    const std::string url = "file://" + mmep::io::path_to_utf8(bench_root);
                    if (!SDL_OpenURL(url.c_str())) {
                        state.log_status(
                            StatusSeverity::Info,
                            "Папка тестовых миров: " + mmep::io::path_to_utf8(bench_root));
                    }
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
                ImGui::TextDisabled("%s          — консоль (/tp, /gm, /help)",
                                    key_display_name(state.settings.keys.open_command_bar));
                ImGui::TextDisabled("Ctrl+,     — Настройки и клавиши");
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }
        ImGui::EndChild();
    }
    ImGui::End();

    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

} // namespace mmep::desktop
