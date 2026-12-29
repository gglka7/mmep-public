// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_layout_internal.hpp"

#include "ui_icons.hpp"
#include "ui_mods_manager.hpp"
#include "ui_panels.hpp"

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

#include <imgui.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <thread>

namespace mmep::desktop {

// =============================================================================
// Окно настроек (Правка → Настройки... / Ctrl+,) — адаптивная 2-колоночная таблица без обрезки текста
// =============================================================================
void draw_preferences_modal(SDL_Window* window, AppState& state, const UiColors& colors) {
    if (state.show_preferences_modal) {
        ImGui::OpenPopup("Настройки MMEP");
        state.show_preferences_modal = false;
        state.rebinding_key_action = -1;
    }

    ImGui::SetNextWindowSize(ImVec2(940.0f, 640.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(760.0f, 480.0f), ImVec2(1480.0f, 980.0f));
    bool modal_open = true;
    if (!ImGui::BeginPopupModal("Настройки MMEP", &modal_open, ImGuiWindowFlags_NoCollapse)) {
        return;
    }
    if (!modal_open) {
        state.rebinding_key_action = -1;
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }

    const float footer_h = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 3.0f + 18.0f;
    const float body_h = std::max(220.0f, ImGui::GetContentRegionAvail().y - footer_h);

    // Левая колонка категорий с векторными иконками
    ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
    if (ImGui::BeginChild("##PrefNav", ImVec2(220.0f, body_h), ImGuiChildFlags_Borders)) {
        struct PrefTabInfo {
            UiIcon icon;
            const char* label;
        };
        static constexpr PrefTabInfo kTabs[] = {
            {UiIcon::Layers,       "Интерфейс"},
            {UiIcon::Camera,       "Камера и Навигация"},
            {UiIcon::Cube3D,       "3D, Потоки и Память"},
            {UiIcon::ShieldCopy,   "Файлы и Безопасность"},
            {UiIcon::Help,         "Горячие клавиши"},
        };
        for (int i = 0; i < 5; ++i) {
            if (draw_icon_nav_item(kTabs[i].icon, kTabs[i].label, state.preferences_tab == i, 30.0f, colors)) {
                state.preferences_tab = i;
                state.rebinding_key_action = -1;
            }
        }
        ImGui::Separator();
        char pref_ad_lbl[64];
        char pref_lua_lbl[64];
        const std::size_t ad_cnt = state.mod_adapters ? state.mod_adapters->total_rule_count() : 0;
        const std::size_t lua_cnt = state.lua_plugins ? state.lua_plugins->total_plugin_count() : 0;
        std::snprintf(pref_ad_lbl, sizeof(pref_ad_lbl), "Адаптеры API v2 (%zu)", ad_cnt);
        std::snprintf(pref_lua_lbl, sizeof(pref_lua_lbl), "Плагины MMEP (%zu)", lua_cnt);
        if (draw_icon_nav_item(UiIcon::Layers, pref_ad_lbl, state.preferences_tab == 5, 30.0f, colors)) {
            state.preferences_tab = 5;
            state.rebinding_key_action = -1;
        }
        if (draw_icon_nav_item(UiIcon::ModPuzzle, pref_lua_lbl, state.preferences_tab == 6, 30.0f, colors,
                               ImGui::ColorConvertFloat4ToU32(colors.accent_hover))) {
            state.preferences_tab = 6;
            state.rebinding_key_action = -1;
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::SameLine(0.0f, 10.0f);

    // Правая область параметров: адаптивная 2-колоночная таблица без обрезки текста
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
    if (ImGui::BeginChild("##PrefContent", ImVec2(0.0f, body_h), ImGuiChildFlags_Borders)) {
        auto begin_pref_table = [&](const char* id) -> bool {
            if (!ImGui::BeginTable(
                    id,
                    2,
                    ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
                return false;
            }
            ImGui::TableSetupColumn("Описание", ImGuiTableColumnFlags_WidthStretch, 1.35f);
            ImGui::TableSetupColumn("Значение", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            return true;
        };

        auto pref_row = [&](const char* title, const char* hint, auto&& draw_widget) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextWrapped("%s", title);
            if (hint != nullptr && hint[0] != '\0') {
                ImGui::PushStyleColor(ImGuiCol_Text, colors.text_muted);
                ImGui::TextWrapped("%s", hint);
                ImGui::PopStyleColor();
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth(-1.0f);
            draw_widget();
        };

        if (state.preferences_tab == 0) {
            ImGui::SeparatorText("Тема и внешний вид");
            if (begin_pref_table("##PrefUiTbl")) {
                pref_row("Цветовая тема", "Палитра панелей, вьюпорта и границ элементов (включая светлую и пиксельную).", [&]() {
                    int theme_i = static_cast<int>(state.theme);
                    static constexpr ThemePreset kThemes[] = {
                        ThemePreset::BlenderDark,
                        ThemePreset::DarkSlate,
                        ThemePreset::WarmCharcoal,
                        ThemePreset::Obsidian,
                        ThemePreset::NordFrost,
                        ThemePreset::DeepForest,
                        ThemePreset::LightStudio,
                        ThemePreset::MinecraftPixel,
                    };
                    if (ImGui::BeginCombo("##PrefTheme", theme_preset_name(state.theme).data())) {
                        for (int i = 0; i < static_cast<int>(std::size(kThemes)); ++i) {
                            const bool sel = (theme_i == i);
                            if (ImGui::Selectable(theme_preset_name(kThemes[i]).data(), sel)) {
                                state.theme = kThemes[i];
                                state.settings.theme = state.theme;
                                apply_desktop_theme(state.theme, state.accent, state.ui_rounding);
                            }
                            if (sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                });
                pref_row("Акцентный цвет", "Цвет активных кнопок, вкладок и рамок выделения.", [&]() {
                    static constexpr AccentPreset kAccents[] = {
                        AccentPreset::BlenderBlue,
                        AccentPreset::AmberCopper,
                        AccentPreset::EmeraldTeal,
                        AccentPreset::Amethyst,
                        AccentPreset::CrimsonRed,
                        AccentPreset::GoldBlock,
                    };
                    if (ImGui::BeginCombo("##PrefAccent", accent_preset_name(state.accent).data())) {
                        for (int i = 0; i < static_cast<int>(std::size(kAccents)); ++i) {
                            const bool sel = (state.accent == kAccents[i]);
                            if (ImGui::Selectable(accent_preset_name(kAccents[i]).data(), sel)) {
                                state.accent = kAccents[i];
                                state.settings.accent = state.accent;
                                apply_desktop_theme(state.theme, state.accent, state.ui_rounding);
                            }
                            if (sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                });
                pref_row("Скругление кнопок и полей",
                         state.theme == ThemePreset::MinecraftPixel
                             ? "В пиксельной теме автоматически зафиксировано 0 px."
                             : "Радиус углов всех элементов интерфейса (0–8 px).", [&]() {
                    ImGui::BeginDisabled(state.theme == ThemePreset::MinecraftPixel);
                    if (ImGui::SliderFloat("##PrefRounding", &state.ui_rounding, 0.0f, 8.0f, "%.0f px")) {
                        state.settings.ui_rounding = state.ui_rounding;
                        apply_desktop_theme(state.theme, state.accent, state.ui_rounding);
                    }
                    ImGui::EndDisabled();
                });
                pref_row("HUD телеметрии во вьюпорте",
                         "Панель координат, чанков, треугольников и VRAM поверх 3D (быстро скрыть/показать — F3).", [&]() {
                    if (ImGui::Checkbox("Показывать HUD (F3)##PrefShowHud", &state.viewport_show_hud)) {
                        state.settings.show_viewport_hud = state.viewport_show_hud;
                    }
                });
                ImGui::EndTable();
            }
        } else if (state.preferences_tab == 1) {
            ImGui::SeparatorText("Управление камерой 3D и лимиты скорости");
            if (begin_pref_table("##PrefNavTbl")) {
                pref_row("Скорость полёта по умолчанию", "Также регулируется «ПКМ + Колесо» или «Shift + Колесо» прямо во вьюпорте.", [&]() {
                    const float lo = std::clamp(state.settings.camera_speed_min, 0.5f, 50.0f);
                    const float hi = std::clamp(state.settings.camera_speed_max, std::max(lo + 1.0f, 50.0f), 50000.0f);
                    if (ImGui::SliderFloat("##PrefCamSpeed", &state.settings.default_camera_speed,
                                           lo, hi, "%.0f бл/с", ImGuiSliderFlags_Logarithmic)) {
                        state.camera_speed = state.settings.default_camera_speed;
                    }
                });
                pref_row("Минимум скорости камеры", "Нижний порог при уменьшении скорости колесом мыши.", [&]() {
                    if (ImGui::SliderFloat("##PrefCamMin", &state.settings.camera_speed_min, 0.5f, 50.0f, "%.1f бл/с")) {
                        if (state.settings.camera_speed_max < state.settings.camera_speed_min + 10.0f) {
                            state.settings.camera_speed_max = state.settings.camera_speed_min + 10.0f;
                        }
                    }
                });
                pref_row("Максимум скорости камеры", "Верхний предел скорости полёта для огромных карт (до 50 000 бл/с; двойной клик для ручного ввода).", [&]() {
                    ImGui::SliderFloat("##PrefCamMax", &state.settings.camera_speed_max,
                                       50.0f, 50000.0f, "%.0f бл/с", ImGuiSliderFlags_Logarithmic);
                });
                pref_row("Ускорение камеры (Shift)", "Во сколько раз быстрее летит камера при удержании Shift (до 20×).", [&]() {
                    ImGui::SliderFloat("##PrefSprintMul", &state.settings.camera_sprint_multiplier, 1.5f, 20.0f, "x%.1f");
                });
                pref_row("Замедление камеры (Alt)", "Точное позиционирование при удержании Alt.", [&]() {
                    ImGui::SliderFloat("##PrefSlowMul", &state.settings.camera_slow_multiplier, 0.05f, 0.80f, "x%.2f");
                });
                pref_row("Чувствительность мыши", "Скорость вращения камеры при зажатой ПКМ.", [&]() {
                    ImGui::SliderFloat("##PrefMouseSens", &state.settings.mouse_sensitivity, 0.05f, 0.80f, "%.2f");
                });
                pref_row("Инверсия оси Y мыши", "Отразить вертикальное движение обзора.", [&]() {
                    ImGui::Checkbox("Включена##PrefInvY", &state.settings.invert_mouse_y);
                });
                pref_row("Бесконечный курсор при вращении камеры",
                         "Скрывает курсор и позволяет бесконечно вращать/двигать камеру в 3D, 2.5D и 2D без упора в край монитора.", [&]() {
                    ImGui::Checkbox("Убирать курсор в бесконечное пространство##PrefInfMouse",
                                    &state.settings.infinite_mouse_drag);
                });
                pref_row("Поменять E и Q местами",
                         "По умолчанию E вверх, Q вниз. Можно также назначить любые клавиши в разделе «Горячие клавиши».", [&]() {
                    ImGui::Checkbox("Q вверх / E вниз##PrefSwapQE", &state.settings.swap_qe_vertical);
                });
                pref_row("Базовая скорость ходьбы", "Скорость перемещения при включённой физике с коллизией.", [&]() {
                    ImGui::SliderFloat("##PrefWalkSpd", &state.settings.walk_speed, 2.0f, 30.0f, "%.1f бл/с");
                });
                pref_row("Проход сквозь двери в режиме ходьбы",
                         "Позволяет проходить сквозь закрытые двери, калитки и люки (нижние люки сохраняют опору под ногами). Также доступно по ПКМ на кнопке «Ходьба».", [&]() {
                    ImGui::Checkbox("Проходить сквозь двери и калитки##PrefWalkDoors", &state.settings.walk_through_doors);
                });
                ImGui::EndTable();
            }
        } else if (state.preferences_tab == 2) {
            const std::uint64_t sys_ram_mb = query_total_system_ram_bytes() / (1024ULL * 1024ULL);
            const auto& gpu_hw = query_gpu_hardware_info();
            const std::uint64_t gpu_vram_mb = gpu_hw.detected
                ? (gpu_hw.dedicated_vram_bytes / (1024ULL * 1024ULL))
                : 0ULL;
            const unsigned int hw_threads = std::max(1U, std::thread::hardware_concurrency());

            // Шапка обнаруженного железа (как в системной сводке Prism Launcher)
            ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.bg_panel_alt);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
            if (ImGui::BeginChild("##PrefHwCard", ImVec2(-1.0f, 0.0f),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
                ImGui::Text("Обнаруженное оборудование:");
                if (gpu_hw.detected) {
                    ImGui::TextDisabled("GPU: %s (%llu МиБ VRAM)  •  ОЗУ: %llu МиБ  •  CPU: %u потоков",
                                        gpu_hw.device_name.c_str(),
                                        static_cast<unsigned long long>(gpu_vram_mb),
                                        static_cast<unsigned long long>(sys_ram_mb),
                                        hw_threads);
                } else {
                    ImGui::TextDisabled("GPU VRAM: не определена (используется ручной лимит)  •  ОЗУ: %llu МиБ  •  CPU: %u потоков",
                                        static_cast<unsigned long long>(sys_ram_mb),
                                        hw_threads);
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            ImGui::Spacing();

            // Раздел 1: Видеопамять (VRAM)
            ImGui::SeparatorText("Видеопамять (VRAM)");
            if (begin_pref_table("##PrefVramTbl")) {
                pref_row("Адаптивный лимит VRAM",
                         "Автоматически выделяет ~60% от реальной видеопамяти вашей видеокарты.", [&]() {
                    if (ImGui::Checkbox("Авто (по видеокарте)##PrefAutoVram", &state.settings.auto_gpu_vram)) {
                        state.apply_settings_to_runtime();
                    }
                    if (state.settings.auto_gpu_vram) {
                        ImGui::SameLine();
                        ImGui::TextDisabled("-> %d МиБ", compute_recommended_vram_budget_mb());
                    }
                });
                pref_row("Предел VRAM под 3D-чанки (МиБ)",
                         "Свободный ручной ввод в МиБ (без искусственного запрета, с предупреждением при превышении физической VRAM).", [&]() {
                    ImGui::BeginDisabled(state.settings.auto_gpu_vram);
                    int vram_val = state.settings.max_gpu_vram_mb;
                    if (ImGui::InputInt("##PrefVramInput", &vram_val, 256, 1024)) {
                        state.settings.max_gpu_vram_mb = std::clamp(vram_val, 128, 131072);
                        state.stream_max_gpu_mb = static_cast<std::size_t>(state.settings.max_gpu_vram_mb);
                    }
                    if (gpu_vram_mb > 0) {
                        if (ImGui::SmallButton("50%##V50")) {
                            state.settings.max_gpu_vram_mb = std::max(256, static_cast<int>(gpu_vram_mb / 2ULL));
                            state.stream_max_gpu_mb = static_cast<std::size_t>(state.settings.max_gpu_vram_mb);
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::SmallButton("75%##V75")) {
                            state.settings.max_gpu_vram_mb = std::max(256, static_cast<int>((gpu_vram_mb * 3ULL) / 4ULL));
                            state.stream_max_gpu_mb = static_cast<std::size_t>(state.settings.max_gpu_vram_mb);
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::SmallButton("100%##V100")) {
                            state.settings.max_gpu_vram_mb = std::max(256, static_cast<int>(gpu_vram_mb));
                            state.stream_max_gpu_mb = static_cast<std::size_t>(state.settings.max_gpu_vram_mb);
                        }
                    }
                    ImGui::EndDisabled();

                    const int eff_v = state.settings.auto_gpu_vram
                        ? compute_recommended_vram_budget_mb()
                        : state.settings.max_gpu_vram_mb;
                    if (gpu_vram_mb > 0) {
                        const float ratio = static_cast<float>(eff_v) / static_cast<float>(gpu_vram_mb);
                        if (static_cast<std::uint64_t>(eff_v) > gpu_vram_mb) {
                            ImGui::PushStyleColor(ImGuiCol_Text, colors.status_err);
                            ImGui::TextWrapped(
                                "Внимание: %d МиБ превышает физическую VRAM (%llu МиБ)! Возможны фризы (своп в RAM) или сбой драйвера.",
                                eff_v,
                                static_cast<unsigned long long>(gpu_vram_mb));
                            ImGui::PopStyleColor();
                        } else if (ratio > 0.80f) {
                            ImGui::PushStyleColor(ImGuiCol_Text, colors.status_warn);
                            ImGui::TextWrapped(
                                "Высоко: %d / %llu МиБ (%.0f%%) — оставьте запас системе и композитору.",
                                eff_v,
                                static_cast<unsigned long long>(gpu_vram_mb),
                                ratio * 100.0f);
                            ImGui::PopStyleColor();
                        } else {
                            ImGui::PushStyleColor(ImGuiCol_Text, colors.status_ok);
                            ImGui::TextWrapped(
                                "Оптимально: %d / %llu МиБ (%.0f%% физической VRAM)",
                                eff_v,
                                static_cast<unsigned long long>(gpu_vram_mb),
                                ratio * 100.0f);
                            ImGui::PopStyleColor();
                        }
                    } else {
                        ImGui::TextDisabled("%.2f ГиБ (физический объём GPU не определён ОС)",
                                            static_cast<double>(eff_v) / 1024.0);
                    }
                });
                pref_row("Кэширование 3D-мешей в ОЗУ (VRAM + RAM)",
                         "По умолчанию выключено (только VRAM). При включении готовые 3D-меши чанков кэшируются в RAM и мгновенно возвращаются на GPU без повторного мешинга.", [&]() {
                    if (ImGui::Checkbox("Использовать RAM-кэш мешей (опционально)##PrefRamMeshCache", &state.settings.enable_ram_mesh_cache)) {
                        if (!state.settings.enable_ram_mesh_cache) {
                            state.clear_ram_mesh_cache();
                        }
                    }
                    if (state.settings.enable_ram_mesh_cache) {
                        int rc_mb = state.settings.ram_mesh_cache_mb;
                        if (ImGui::InputInt("МиБ##PrefRamMeshMb", &rc_mb, 256, 1024)) {
                            state.settings.ram_mesh_cache_mb = std::clamp(rc_mb, 256, 32768);
                        }
                        const auto [c_cnt, c_bytes] = state.ram_mesh_cache_stats();
                        ImGui::TextDisabled("В кэше: %zu ч. (%.1f МиБ)",
                                            c_cnt,
                                            static_cast<double>(c_bytes) / (1024.0 * 1024.0));
                        if (c_cnt > 0) {
                            ImGui::SameLine(0.0f, 8.0f);
                            if (ImGui::SmallButton("Очистить##ClrRamMesh")) {
                                state.clear_ram_mesh_cache();
                            }
                        }
                    }
                });
                ImGui::EndTable();
            }

            // Раздел 2: Оперативная память (RAM) и кэши
            ImGui::Spacing();
            ImGui::SeparatorText("Оперативная память (RAM), кэш и Undo");
            if (begin_pref_table("##PrefRamTbl")) {
                pref_row("Адаптивный потолок ОЗУ",
                         "Автоматически задаёт мягкий предел ~65% от системного ОЗУ (при превышении 3D-стриминг паузится).", [&]() {
                    if (ImGui::Checkbox("Авто (по ОЗУ системы)##PrefAutoRam", &state.settings.auto_ram_budget)) {
                        state.apply_settings_to_runtime();
                    }
                    if (state.settings.auto_ram_budget) {
                        ImGui::SameLine();
                        ImGui::TextDisabled("-> %d МиБ", compute_recommended_ram_budget_mb());
                    }
                });
                pref_row("Мягкий предел ОЗУ (МиБ)",
                         "Свободный ввод (можно выставить вплоть до 100% ОЗУ и выше — с предупреждением вместо жёсткого запрета).", [&]() {
                    ImGui::BeginDisabled(state.settings.auto_ram_budget);
                    if (state.settings.ram_budget_mb <= 0) {
                        state.settings.ram_budget_mb = compute_recommended_ram_budget_mb();
                    }
                    int ram_val = state.settings.ram_budget_mb;
                    if (ImGui::InputInt("##PrefRamInput", &ram_val, 512, 1024)) {
                        state.settings.ram_budget_mb = std::clamp(ram_val, 512, 524288);
                        state.apply_settings_to_runtime();
                    }
                    if (sys_ram_mb > 0) {
                        if (ImGui::SmallButton("50%##R50")) {
                            state.settings.ram_budget_mb = std::max(1024, static_cast<int>(sys_ram_mb / 2ULL));
                            state.apply_settings_to_runtime();
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::SmallButton("75%##R75")) {
                            state.settings.ram_budget_mb = std::max(1024, static_cast<int>((sys_ram_mb * 3ULL) / 4ULL));
                            state.apply_settings_to_runtime();
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::SmallButton("100%##R100")) {
                            state.settings.ram_budget_mb = std::max(1024, static_cast<int>(sys_ram_mb));
                            state.apply_settings_to_runtime();
                        }
                    }
                    ImGui::EndDisabled();

                    const int eff_r = state.settings.auto_ram_budget
                        ? compute_recommended_ram_budget_mb()
                        : state.settings.ram_budget_mb;
                    const float r_ratio = (sys_ram_mb > 0) ? (static_cast<float>(eff_r) / static_cast<float>(sys_ram_mb)) : 0.5f;
                    if (sys_ram_mb > 0 && r_ratio >= 0.88f) {
                        ImGui::PushStyleColor(ImGuiCol_Text, colors.status_err);
                        ImGui::TextWrapped(
                            "Внимание: %d / %llu МиБ (%.0f%%) — высокий риск срабатывания OOM-killer ОС!",
                            eff_r, static_cast<unsigned long long>(sys_ram_mb), r_ratio * 100.0f);
                        ImGui::PopStyleColor();
                    } else if (sys_ram_mb > 0 && r_ratio >= 0.72f) {
                        ImGui::PushStyleColor(ImGuiCol_Text, colors.status_warn);
                        ImGui::TextWrapped(
                            "Повышено: %d / %llu МиБ (%.0f%%) — возможен своп при открытом браузере.",
                            eff_r, static_cast<unsigned long long>(sys_ram_mb), r_ratio * 100.0f);
                        ImGui::PopStyleColor();
                    } else {
                        ImGui::PushStyleColor(ImGuiCol_Text, colors.status_ok);
                        ImGui::TextWrapped(
                            "Безопасно: %d / %llu МиБ (%.0f%% ОЗУ системы)",
                            eff_r, static_cast<unsigned long long>(sys_ram_mb), r_ratio * 100.0f);
                        ImGui::PopStyleColor();
                    }
                });
                pref_row("Кэш загруженных чанков (МиБ)",
                         "Объём оперативной памяти под открытые чанки мира (ручной ввод в МиБ).", [&]() {
                    int cache_val = state.settings.world_cache_mb;
                    if (ImGui::InputInt("##PrefCacheInput", &cache_val, 256, 1024)) {
                        state.settings.world_cache_mb = std::clamp(cache_val, 128, 262144);
                        state.apply_settings_to_runtime();
                    }
                    const float ratio = (sys_ram_mb > 0)
                        ? (static_cast<float>(state.settings.world_cache_mb) / static_cast<float>(sys_ram_mb))
                        : 0.2f;
                    const ImVec4 c_col = (ratio > 0.65f) ? colors.status_err
                                       : (ratio > 0.45f) ? colors.status_warn : colors.status_ok;
                    ImGui::TextColored(c_col, "%.2f ГиБ (%.0f%% от ОЗУ системы)",
                                       static_cast<double>(state.settings.world_cache_mb) / 1024.0,
                                       ratio * 100.0f);
                });
                pref_row("Бюджет истории Undo/Redo (МиБ)",
                         "0 = автоматически (20% от бюджета ОЗУ). Последний шаг Undo сохраняется всегда.", [&]() {
                    int undo_val = state.settings.undo_budget_mb;
                    if (ImGui::InputInt("##PrefUndoInput", &undo_val, 128, 512)) {
                        state.settings.undo_budget_mb = std::clamp(undo_val, 0, 131072);
                        state.apply_settings_to_runtime();
                    }
                    if (state.settings.undo_budget_mb == 0) {
                        ImGui::TextDisabled("Авто (~%llu МиБ)",
                                            static_cast<unsigned long long>(
                                                std::clamp<std::uint64_t>(state.safe_rss_budget_bytes / 5ULL,
                                                                          128ULL * 1024ULL * 1024ULL,
                                                                          2048ULL * 1024ULL * 1024ULL) /
                                                (1024ULL * 1024ULL)));
                    } else {
                        ImGui::TextDisabled("Ручной лимит: %d МиБ", state.settings.undo_budget_mb);
                    }
                });
                ImGui::EndTable();
            }

            // Раздел 3: Процессор и 3D-стриминг
            ImGui::Spacing();
            ImGui::SeparatorText("Процессор (CPU) и параметры 3D-прогрузки");
            if (begin_pref_table("##Pref3dTbl")) {
                pref_row("Потоки обработки (CPU)",
                         "0 = автоматически по ядрам CPU. Можно ввести любое число потоков вручную.", [&]() {
                    int thr = state.settings.worker_threads;
                    if (ImGui::InputInt("##PrefThreadsInput", &thr, 1, 4)) {
                        state.settings.worker_threads = std::clamp(thr, 0, 128);
                    }
                    if (state.settings.worker_threads > static_cast<int>(hw_threads)) {
                        ImGui::PushStyleColor(ImGuiCol_Text, colors.status_warn);
                        ImGui::TextWrapped(
                            "Больше логических ядер (%u) — может вызывать лишние переключения контекста.",
                            hw_threads);
                        ImGui::PopStyleColor();
                    } else {
                        ImGui::TextDisabled("Логических ядер CPU: %u (активно: %u)",
                                            hw_threads, state.resolved_worker_thread_count());
                    }
                });
                pref_row("Радиус 3D-прогрузки вокруг камеры",
                         "Сколько чанков загружать в каждую сторону от камеры (4..128 чанков).", [&]() {
                    if (ImGui::InputInt("##PrefRadiusInput", &state.settings.default_stream_radius, 2, 8)) {
                        state.settings.default_stream_radius = std::clamp(state.settings.default_stream_radius, 4, 128);
                        state.stream_radius_chunks = state.settings.default_stream_radius;
                    }
                });
                pref_row("Авто-переход в режим «Только поверхность»",
                         "Если в 3D грузится больше N чанков, пропускать глубокие подземелья ради скорости (0 = выключен).", [&]() {
                    if (ImGui::InputInt("##PrefSurfThrInput", &state.settings.auto_surface_threshold_chunks, 100, 500)) {
                        state.settings.auto_surface_threshold_chunks =
                            std::clamp(state.settings.auto_surface_threshold_chunks, 0, 16384);
                    }
                });
                pref_row("Скрывать закрытые пещеры (> 64 чанков)",
                         "Отсекает замкнутые подземные полости, невидимые снаружи (ускоряет 3D в 3-5 раз).", [&]() {
                    if (ImGui::Checkbox("Включено##PrefCaves", &state.settings.auto_cull_caves)) {
                        state.stream_cull_caves_auto = state.settings.auto_cull_caves;
                    }
                });
                pref_row("Цветные блоки без client.jar",
                         "Если не выбран client.jar, показывать естественные цвета блоков вместо фиолетовых заглушек.", [&]() {
                    if (ImGui::Checkbox("Включено##PrefColorize", &state.settings.colorize_without_client_jar)) {
                        state.mesh_options.colorize_missing_blocks = state.settings.colorize_without_client_jar;
                    }
                });
                pref_row("Мипмапы текстур (сглаживание вдали)",
                         "5-уровневая пирамида текстур (выровненные 32×32 ячейки, 0% bleed): чёткие пиксели вблизи, ноль муара и ряби вдали.", [&]() {
                    ImGui::Checkbox("Включены (рекомендуется)##PrefMipmaps", &state.settings.use_atlas_mipmaps);
                });
                pref_row("Авто-LOD дальних чанков",
                         "Включён по желанию пользователя: объединяет дальние чанки в лёгкие 4×4 LOD-блоки для плавного обзора больших карт. Отключите для полной детализации на всём радиусе.", [&]() {
                    ImGui::Checkbox("Включить авто-LOD##PrefDistantLod", &state.settings.enable_distant_lod);
                });
                pref_row("Дистанция детальной прорисовки (до LOD)",
                         "Ближе N чанков от камеры строятся все блоки 1:1, дальше автоматически включается быстрый LOD (8..64 чанков).", [&]() {
                    ImGui::BeginDisabled(!state.settings.enable_distant_lod);
                    if (ImGui::InputInt("##PrefLodDist", &state.settings.lod_distance_chunks, 2, 8)) {
                        state.settings.lod_distance_chunks = std::clamp(state.settings.lod_distance_chunks, 8, 64);
                    }
                    ImGui::EndDisabled();
                });
                pref_row("Сглаживание 3D (MSAA 4× + Alpha-to-Coverage)",
                         "Устраняет рябь и лесенки на листве, пшенице и дальних гранях (автоматически отключается, если GPU не поддерживает 4× MSAA).", [&]() {
                    ImGui::Checkbox("Включить MSAA 4× / A2C##PrefMsaa4x", &state.settings.enable_msaa_4x);
                });
                pref_row("Атмосферный туман в 3D",
                         "Выключен по умолчанию (редакторский режим без дымки). При включении автоматически подстраивается под высоту камеры.", [&]() {
                    if (ImGui::Checkbox("Включить туман##PrefFog", &state.settings.enable_fog)) {
                        state.viewport_enable_fog = state.settings.enable_fog;
                    }
                });
                pref_row("Отображать блоки барьеров",
                         "Показывает minecraft:barrier в 3D в виде красного перечёркнутого знака (как в Minecraft).", [&]() {
                    if (ImGui::Checkbox("Показывать барьеры##PrefBarriers", &state.settings.show_barrier_blocks)) {
                        state.mesh_options.show_barrier_blocks = state.settings.show_barrier_blocks;
                    }
                });
                pref_row("Выделять жидкости лучом (вода/лава)",
                         "Выключено по умолчанию: клик и выделение в 3D проходят сквозь воду прямо к блокам на дне (гравий/песок).", [&]() {
                    ImGui::Checkbox("Выбирать воду/лаву лучом##PrefRayFluid", &state.settings.raycast_select_fluids);
                });
                ImGui::EndTable();
            }

            // Раздел 4: Дисплей, VSync и загрузка мира
            ImGui::Spacing();
            ImGui::SeparatorText("Дисплей (VSync / FPS) и открытие миров");
            if (begin_pref_table("##PrefDisplayTbl")) {
                pref_row("Вертикальная синхронизация (VSync)",
                         "Устраняет горизонтальные полосы и разрывы кадров (screen tearing) при движении камеры.", [&]() {
                    static constexpr const char* kVsyncLabels[] = {
                        "Выкл (Immediate — возможны разрывы)",
                        "VSync / FIFO (без разрывов — рекомендуется)",
                        "Mailbox (тройная буферизация, низкая задержка)",
                    };
                    const int cur = std::clamp(state.settings.vsync_mode, 0, 2);
                    if (ImGui::BeginCombo("##PrefVsyncCombo", kVsyncLabels[cur])) {
                        for (int i = 0; i < 3; ++i) {
                            const bool sel = (cur == i);
                            if (ImGui::Selectable(kVsyncLabels[i], sel)) {
                                state.settings.vsync_mode = i;
                                state.request_swapchain_sync = true;
                            }
                            if (sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::TextDisabled("Активный режим Swapchain: %s", state.active_present_mode_label.c_str());
                });
                pref_row("Ограничение FPS",
                         "0 = автоматически по частоте монитора (при VSync). Можно задать ручной лимит (30..360 FPS).", [&]() {
                    int fps = state.settings.max_fps;
                    if (ImGui::InputInt("##PrefMaxFps", &fps, 15, 60)) {
                        state.settings.max_fps = std::clamp(fps, 0, 360);
                    }
                    if (ImGui::SmallButton("Авто##Fps0")) state.settings.max_fps = 0;
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("60##Fps60")) state.settings.max_fps = 60;
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("120##Fps120")) state.settings.max_fps = 120;
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::SmallButton("144##Fps144")) state.settings.max_fps = 144;
                });
                pref_row("Автозагрузка 2D/3D при открытии мира",
                         "Выключено по умолчанию: не запускает холостой рендер сразу при открытии, чтобы огромные карты открывались мгновенно.", [&]() {
                    ImGui::Checkbox("Сразу запускать рендер 2D/3D при открытии##PrefAutoLoadView",
                                    &state.settings.auto_load_view_on_open);
                });
                ImGui::EndTable();
            }
        } else if (state.preferences_tab == 3) {
            ImGui::SeparatorText("Защита миров и ресурса SSD");
            if (begin_pref_table("##PrefSsdTbl")) {
                pref_row("Режим безопасной копии мира",
                         "Не ставит session.lock на исходный мир и по умолчанию предлагает сохранять правки в отдельную копию.", [&]() {
                    if (ImGui::Checkbox("Защищать исходный мир##PrefSafeCopy", &state.settings.safe_world_copy_mode)) {
                        state.apply_settings_to_runtime();
                    }
                });
                pref_row("Копирование мира без износа SSD",
                         "На ФС с поддержкой CoW (Btrfs/XFS) использует Reflink для нетронутых .mca (0 Б записи на SSD и полная изоляция). На ext4/NTFS безопасно создаёт независимую копию (hardlink отключён, т.к. Minecraft пишет в .mca поверх файла).", [&]() {
                    if (ImGui::Checkbox("CoW Reflink для нетронутых файлов (Btrfs/XFS)##PrefZeroCopy",
                                        &state.settings.world_copy_zero_write)) {
                        state.apply_settings_to_runtime();
                    }
                });
                pref_row("Инкрементальный автосейв",
                         "Переиспользует уже сохранённые неизменённые чанки между версиями автосохранения (экономит SSD).", [&]() {
                    if (ImGui::Checkbox("Писать только изменившиеся чанки##PrefIncAuto",
                                        &state.settings.incremental_autosave)) {
                        state.apply_settings_to_runtime();
                    }
                });
                pref_row("Однократный бэкап регионов (.mmep.bak)",
                         "Создаёт .mmep.bak один раз до первой правки и не перезаписывает его повторно при каждом Ctrl+S.", [&]() {
                    if (ImGui::Checkbox("Не перезаписывать существующий .mmep.bak##PrefOneBak",
                                        &state.settings.reuse_existing_region_backup)) {
                        state.apply_settings_to_runtime();
                    }
                });
                pref_row("Записано на диск за сессию",
                         "Суммарный объём данных, записанных ядром MMEP на накопитель с момента запуска.", [&]() {
                    const double mb = static_cast<double>(mmep::io::session_bytes_written()) / (1024.0 * 1024.0);
                    ImGui::Text("%.2f МиБ", mb);
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Сбросить счётчик##ResetSsd")) {
                        mmep::io::reset_session_bytes_written();
                    }
                    ImGui::Checkbox("Показывать индикатор SSD в нижней строке статуса##PrefShowSsd",
                                    &state.settings.show_ssd_write_indicator);
                });
                pref_row("Окно параметров при открытии мира",
                         "Открывать окно выбора режима, JAR и модов перед загрузкой мира при клике по карточке на стартовом экране.", [&]() {
                    ImGui::Checkbox("Спрашивать параметры перед открытием##PrefPromptOpts",
                                    &state.settings.prompt_open_options_on_world_click);
                });
                ImGui::EndTable();
            }

            ImGui::Spacing();
            ImGui::SeparatorText("Автосохранение, пути и журнал");
            if (begin_pref_table("##PrefFilesTbl")) {
                pref_row("Фоновое автосохранение",
                         "Пишет изолированный снимок только если в мире появились новые несохранённые правки.", [&]() {
                    if (ImGui::Checkbox("Включено##PrefAutoEn", &state.autosave_enabled)) {
                        state.settings.autosave_enabled = state.autosave_enabled;
                    }
                });
                pref_row("Интервал автосохранения", "Периодичность записи снимка при наличии правок (1..60 мин).", [&]() {
                    int mins = std::max(1, state.autosave_interval_sec / 60);
                    if (ImGui::InputInt("##PrefAutoMin", &mins, 1, 5)) {
                        mins = std::clamp(mins, 1, 60);
                        state.autosave_interval_sec = mins * 60;
                        state.settings.autosave_interval_min = mins;
                    }
                });
                pref_row("Хранить версий на мир", "Кольцевой буфер снимков для восстановления.", [&]() {
                    if (ImGui::InputInt("##PrefAutoVer", &state.autosave_max_versions, 1, 2)) {
                        state.autosave_max_versions = std::clamp(state.autosave_max_versions, 1, 20);
                        state.settings.autosave_max_versions = state.autosave_max_versions;
                    }
                });
                pref_row("Подробные отладочные логи",
                         "Выключено по умолчанию (логи буферизуются раз в 3 сек для экономии SSD).", [&]() {
                    if (ImGui::Checkbox("Расширенное логирование##PrefVerbose", &state.settings.verbose_debug_logs)) {
                        state.apply_settings_to_runtime();
                    }
                });
                pref_row("client.jar по умолчанию", "Автоматически подключается при запуске программы. Можно выбрать на диске или скачать с серверов Mojang.", [&]() {
                    const float browse_w = 84.0f;
                    const float dl_w = 104.0f;
                    ImGui::SetNextItemWidth(std::max(72.0f, ImGui::GetContentRegionAvail().x - browse_w - dl_w - 12.0f));
                    input_text_std("##PrefClientJar", state.settings.default_vanilla_client_jar);
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::Button("Обзор...##PrefJarBtn", ImVec2(browse_w, 0.0f))) {
                        open_native_dialog(window, state, DialogAction::SelectVanillaJar);
                    }
                    ImGui::SameLine(0.0f, 4.0f);
                    if (draw_icon_button(UiIcon::DownloadCloud, "Скачать...##PrefMojangBtn", colors, false, ImVec2(dl_w, 0.0f))) {
                        ImGui::CloseCurrentPopup();
                        state.open_mojang_downloader();
                    }
                });
                pref_row("Папка автосохранений", "Оставьте пустым для стандартной системной папки.", [&]() {
                    input_text_std("##PrefAutosaveDir", state.settings.autosave_custom_dir);
                });
                pref_row("Запоминать общие моды при запуске",
                         "Восстанавливать глобальный стек модов и ресурспаков при следующем запуске.", [&]() {
                    ImGui::Checkbox("Включено##PrefRemMods", &state.settings.remember_mods_on_startup);
                });
                pref_row("Авто-подхват инстанса лаунчера",
                         "Автоматически подключать client.jar и моды сборки лаунчера строго для открытой вкладки мира.", [&]() {
                    ImGui::Checkbox("Авто-подключать моды и JAR сборки##PrefAutoMountInst", &state.settings.auto_mount_instance_mods);
                    ImGui::Checkbox("Автопоиск ников лицензионных игроков (Mojang API + запаска PlayerDB, кэш 14 дн.)##PrefAutoPlayerDb", &state.settings.auto_lookup_online_player_names);
                    ImGui::Checkbox("Предпочитать старый JAR для миров < 1.13##PrefLegacyJar", &state.settings.prefer_legacy_jar_for_old_worlds);
                });
                pref_row("Свои папки лаунчеров",
                         "Дополнительные каталоги со сборками, инстансами или versions/ (помимо стандартных).", [&]() {
                    const float add_w = 96.0f;
                    ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - add_w - 6.0f));
                    input_text_std("##PrefCustomLauncherInput", state.pref_new_launcher_dir_draft);
                    ImGui::SameLine(0.0f, 4.0f);
                    if (ImGui::Button("Добавить##PrefAddLDir", ImVec2(add_w, 0.0f)) && !state.pref_new_launcher_dir_draft.empty()) {
                        state.settings.custom_launcher_dirs.push_back(state.pref_new_launcher_dir_draft);
                        state.pref_new_launcher_dir_draft.clear();
                        state.save_settings();
                    }
                    int rm_idx = -1;
                    for (std::size_t i = 0; i < state.settings.custom_launcher_dirs.size(); ++i) {
                        ImGui::PushID(static_cast<int>(i + 700));
                        if (ImGui::SmallButton("×")) {
                            rm_idx = static_cast<int>(i);
                        }
                        ImGui::SameLine(0.0f, 5.0f);
                        ImGui::TextUnformatted(state.settings.custom_launcher_dirs[i].c_str());
                        ImGui::PopID();
                    }
                    if (rm_idx >= 0) {
                        state.settings.custom_launcher_dirs.erase(
                            state.settings.custom_launcher_dirs.begin() + rm_idx);
                        state.save_settings();
                    }
                    if (draw_icon_small_button(UiIcon::Refresh, "Пересканировать лаунчеры##PrefRescanLaunchers", colors)) {
                        state.refresh_local_instances();
                        state.discovered_client_jars = discover_local_client_jars(state.settings.custom_launcher_dirs);
                    }
                });
                ImGui::EndTable();
            }
            ImGui::Spacing();
            ImGui::SeparatorText("Резервное копирование настроек (JSON)");
            if (draw_icon_button(UiIcon::ExportOut, "Экспорт настроек (.json)...", colors, false, ImVec2(235.0f, 0.0f))) {
                open_native_dialog(window, state, DialogAction::ExportSettingsJson);
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (draw_icon_button(UiIcon::Folder, "Импорт настроек (.json)...", colors, false, ImVec2(235.0f, 0.0f))) {
                open_native_dialog(window, state, DialogAction::ImportSettingsJson);
            }
            ImGui::Spacing();
            ImGui::TextDisabled("Файл настроек: %s",
                                mmep::io::path_to_utf8(resolve_settings_file_path()).c_str());
        } else if (state.preferences_tab == 5) {
            const float inner_h = std::max(180.0f, ImGui::GetContentRegionAvail().y);
            draw_mod_adapters_tab_content(window, state, colors, inner_h);
        } else if (state.preferences_tab == 6) {
            const float inner_h = std::max(180.0f, ImGui::GetContentRegionAvail().y);
            draw_lua_plugins_tab_content(window, state, colors, inner_h);
        } else {
            ImGui::SeparatorText("Назначаемые горячие клавиши");
            ImGui::TextDisabled("Нажмите на кнопку клавиши, чтобы назначить новую (Esc — отмена).");
            ImGui::Spacing();

            struct KeyActionRow {
                const char* label;
                int* target;
            };
            KeyActionRow rows[] = {
                {"Подъём камеры вверх (+Y)", &state.settings.keys.fly_up},
                {"Спуск камеры вниз (-Y)", &state.settings.keys.fly_down},
                {"Переключить режим ходьбы / полёта", &state.settings.keys.toggle_walk_physics},
                {"Фокус камеры (блок под курсором / Shift — выделение)", &state.settings.keys.focus_selection},
                {"Переключить режим вьюпорта (2D / 3D / 2.5D)", &state.settings.keys.cycle_viewport_mode},
                {"Инструмент «Выделение»", &state.settings.keys.tool_select},
                {"Пипетка (взять блок и биом под курсором)", &state.settings.keys.tool_eyedropper},
                {"Уменьшить радиус кисти", &state.settings.keys.brush_smaller},
                {"Увеличить радиус кисти", &state.settings.keys.brush_larger},
                {"Открыть командную строку (/tp, /gm)", &state.settings.keys.open_command_bar},
                {"Показать/скрыть рамку кадра HD PNG", &state.settings.keys.toggle_hd_frame},
                {"Удалить блок под курсором", &state.settings.keys.delete_selection},
            };
            constexpr int kRowCount = static_cast<int>(sizeof(rows) / sizeof(rows[0]));

            // Захват нажатой клавиши при активном переназначении
            if (state.rebinding_key_action >= 0 && state.rebinding_key_action < kRowCount) {
                if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                    state.rebinding_key_action = -1;
                } else {
                    for (int k = static_cast<int>(ImGuiKey_NamedKey_BEGIN);
                         k < static_cast<int>(ImGuiKey_NamedKey_END);
                         ++k) {
                        const ImGuiKey key = static_cast<ImGuiKey>(k);
                        if (key == ImGuiKey_Escape ||
                            key == ImGuiKey_LeftCtrl || key == ImGuiKey_RightCtrl ||
                            key == ImGuiKey_LeftShift || key == ImGuiKey_RightShift ||
                            key == ImGuiKey_LeftAlt || key == ImGuiKey_RightAlt ||
                            key == ImGuiKey_LeftSuper || key == ImGuiKey_RightSuper ||
                            key >= ImGuiKey_MouseLeft) {
                            continue;
                        }
                        if (ImGui::IsKeyPressed(key, false)) {
                            *rows[state.rebinding_key_action].target = k;
                            state.rebinding_key_action = -1;
                            state.save_settings();
                            break;
                        }
                    }
                }
            }

            if (ImGui::BeginTable(
                    "##RebindKeymapTable",
                    2,
                    ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Действие", ImGuiTableColumnFlags_WidthStretch, 1.8f);
                ImGui::TableSetupColumn("Клавиша", ImGuiTableColumnFlags_WidthFixed, 170.0f);
                ImGui::TableHeadersRow();

                for (int i = 0; i < kRowCount; ++i) {
                    ImGui::TableNextRow();
                    ImGui::PushID(i + 200);
                    ImGui::TableSetColumnIndex(0);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextWrapped("%s", rows[i].label);

                    ImGui::TableSetColumnIndex(1);
                    const bool listening = (state.rebinding_key_action == i);
                    if (listening) {
                        ImGui::PushStyleColor(ImGuiCol_Button, colors.accent);
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.98f, 0.99f, 1.0f, 1.0f));
                        if (ImGui::Button("Нажмите клавишу...", ImVec2(-1.0f, 0.0f))) {
                            state.rebinding_key_action = -1;
                        }
                        ImGui::PopStyleColor(2);
                    } else {
                        char btn_lbl[64];
                        std::snprintf(btn_lbl, sizeof(btn_lbl), "%s##KeyBtn", key_display_name(*rows[i].target));
                        const float clear_w = 26.0f;
                        if (ImGui::Button(btn_lbl, ImVec2(std::max(60.0f, ImGui::GetContentRegionAvail().x - clear_w - 4.0f), 0.0f))) {
                            state.rebinding_key_action = i;
                        }
                        ImGui::SameLine(0.0f, 4.0f);
                        if (ImGui::Button("×##ClearKey", ImVec2(clear_w, 0.0f))) {
                            *rows[i].target = static_cast<int>(ImGuiKey_None);
                            state.save_settings();
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Отключить эту горячую клавишу");
                        }
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }

            ImGui::Spacing();
            if (draw_icon_small_button(UiIcon::Refresh, "Сбросить все клавиши по умолчанию", colors)) {
                state.settings.keys = KeyBindings{};
                state.rebinding_key_action = -1;
                state.save_settings();
            }

            ImGui::Spacing();
            ImGui::SeparatorText("Системные комбинации");
            ImGui::TextDisabled("Ctrl+O — открыть мир  •  Ctrl+S — сохранить  •  Ctrl+Z/Y — отмена/повтор");
            ImGui::TextDisabled("Ctrl+C/X/V — буфер обмена  •  Ctrl+M — моды  •  Ctrl+, — настройки  •  Esc — стоп");
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (draw_icon_button(UiIcon::Save, "Сохранить и закрыть", colors, true, ImVec2(195.0f, 0.0f))) {
        state.rebinding_key_action = -1;
        state.apply_settings_to_runtime();
        state.save_settings();
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (draw_icon_button(UiIcon::Refresh, "Сбросить по умолчанию", colors, false, ImVec2(205.0f, 0.0f))) {
        const auto kept_recents = state.settings.recent_worlds;
        const auto kept_jar = state.settings.default_vanilla_client_jar;
        const auto kept_mods = state.settings.saved_mods;
        const auto kept_rps = state.settings.saved_resource_packs;
        const auto kept_bindings = state.settings.world_asset_bindings;
        const auto kept_launchers = state.settings.custom_launcher_dirs;
        state.settings = UserSettings{};
        state.settings.recent_worlds = kept_recents;
        state.settings.default_vanilla_client_jar = kept_jar;
        state.settings.saved_mods = kept_mods;
        state.settings.saved_resource_packs = kept_rps;
        state.settings.world_asset_bindings = kept_bindings;
        state.settings.custom_launcher_dirs = kept_launchers;
        state.rebinding_key_action = -1;
        state.apply_settings_to_runtime();
        apply_desktop_theme(state.theme, state.accent, state.ui_rounding);
        state.save_settings();
    }
    ImGui::SameLine();
    if (ImGui::Button("Закрыть", ImVec2(95.0f, 0.0f))) {
        state.rebinding_key_action = -1;
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

} // namespace mmep::desktop
