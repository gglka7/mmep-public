// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_bug_report.hpp"
#include "app_crash_handler.hpp"
#include "app_logging.hpp"
#include "app_state.hpp"
#include "ui_layout.hpp"
#include "ui_theme.hpp"

#include "mmep/export/png_encode.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/render/voxel_renderer.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_gpu.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlgpu3.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct LaunchOptions {
    const char* requested_driver = nullptr;
    mmep::desktop::GpuBackendPreference gpu_pref = mmep::desktop::GpuBackendPreference::Auto;
    std::optional<mmep::desktop::ViewportMode> initial_view;
    std::filesystem::path world_dir;
    std::string dimension_id;
    std::filesystem::path vanilla_jar;
    std::filesystem::path mods_dir;
    std::filesystem::path export_indev_png;
    std::filesystem::path log_file;
    std::uint32_t png_width = 3840;
    std::uint32_t png_height = 2160;
    bool png_opaque = false;
    bool read_only = false;
    bool whole_world = false;
    bool safe_mode = false;
    bool gpu_debug = false;
};

static bool g_sdl_gpu_verbose_log = false;

void SDLCALL sdl_log_to_spdlog(
    void* userdata,
    int category,
    SDL_LogPriority priority,
    const char* message) {
    (void)userdata;
    if (message == nullptr || message[0] == '\0') {
        return;
    }
    const bool verbose_gpu = g_sdl_gpu_verbose_log;
    const char* cat_name = "SDL";
    switch (category) {
        case SDL_LOG_CATEGORY_GPU:         cat_name = "SDL_GPU"; break;
        case SDL_LOG_CATEGORY_VIDEO:       cat_name = "SDL_VIDEO"; break;
        case SDL_LOG_CATEGORY_RENDER:      cat_name = "SDL_RENDER"; break;
        case SDL_LOG_CATEGORY_APPLICATION: cat_name = "SDL_APP"; break;
        case SDL_LOG_CATEGORY_ERROR:       cat_name = "SDL_ERR"; break;
        case SDL_LOG_CATEGORY_SYSTEM:      cat_name = "SDL_SYS"; break;
        default: break;
    }
    if (priority >= SDL_LOG_PRIORITY_ERROR) {
        spdlog::error("[{}] {}", cat_name, message);
    } else if (priority >= SDL_LOG_PRIORITY_WARN) {
        spdlog::warn("[{}] {}", cat_name, message);
    } else if (verbose_gpu && category == SDL_LOG_CATEGORY_GPU) {
        spdlog::info("[{}] {}", cat_name, message);
    }
}

std::string format_shader_formats_mask(SDL_GPUShaderFormat fmt) {
    std::string out;
    auto add = [&](SDL_GPUShaderFormat bit, const char* name) {
        if ((fmt & bit) != 0) {
            if (!out.empty()) out += "|";
            out += name;
        }
    };
    add(SDL_GPU_SHADERFORMAT_SPIRV, "SPIRV");
    add(SDL_GPU_SHADERFORMAT_DXBC, "DXBC");
    add(SDL_GPU_SHADERFORMAT_DXIL, "DXIL");
    add(SDL_GPU_SHADERFORMAT_MSL, "MSL");
    add(SDL_GPU_SHADERFORMAT_METALLIB, "METALLIB");
    add(SDL_GPU_SHADERFORMAT_PRIVATE, "PRIVATE");
    return out.empty() ? std::string("NONE") : out;
}

std::string build_gpu_init_guidance(const char* video_driver) {
    std::ostringstream msg;
    const int num_gpu = SDL_GetNumGPUDrivers();
    msg << "SDL_CreateGPUDeviceWithProperties failed: " << SDL_GetError()
        << "\nVideo driver: " << (video_driver ? video_driver : "none")
        << " | Available SDL_GPU drivers (" << num_gpu << "): ";
    for (int i = 0; i < num_gpu; ++i) {
        if (i > 0) msg << ", ";
        const char* drv = SDL_GetGPUDriver(i);
        msg << (drv ? drv : "?");
    }
#if defined(__linux__)
    std::string os_id;
    std::string os_like;
    {
        std::ifstream in("/etc/os-release");
        std::string line;
        while (std::getline(in, line)) {
            if (line.starts_with("ID=")) {
                os_id = line.substr(3);
            } else if (line.starts_with("ID_LIKE=")) {
                os_like = line.substr(8);
            }
        }
    }
    auto lower = [](std::string s) {
        for (char& c : s) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return s;
    };
    const std::string distro = lower(os_id + " " + os_like);
    msg << "\n\nLinux Vulkan troubleshooting:";
    if (distro.find("arch") != std::string::npos ||
        distro.find("manjaro") != std::string::npos ||
        distro.find("cachyos") != std::string::npos ||
        distro.find("nyarch") != std::string::npos ||
        distro.find("endeavour") != std::string::npos) {
        msg << "\n  Arch / Nyarch / Manjaro:\n"
            << "    Intel:  sudo pacman -S vulkan-icd-loader vulkan-intel\n"
            << "    AMD:    sudo pacman -S vulkan-icd-loader vulkan-radeon\n"
            << "    NVIDIA: sudo pacman -S vulkan-icd-loader nvidia-utils";
    } else if (distro.find("fedora") != std::string::npos || distro.find("rhel") != std::string::npos) {
        msg << "\n  Fedora:\n"
            << "    Intel/AMD: sudo dnf install vulkan-loader mesa-vulkan-drivers";
    } else if (distro.find("suse") != std::string::npos) {
        msg << "\n  openSUSE:\n"
            << "    Intel/AMD: sudo zypper install libvulkan1 libvulkan_intel libvulkan_radeon";
    } else {
        msg << "\n  Ubuntu / Debian / Mint:\n"
            << "    Intel/AMD: sudo apt install libvulkan1 mesa-vulkan-drivers";
    }
    const std::string desktop = lower(mmep::io::get_env_utf8("XDG_CURRENT_DESKTOP"));
    if (desktop.find("hyprland") != std::string::npos) {
        msg << "\n  Hyprland Wayland hint:\n"
            << "    SDL_VIDEO_DRIVER=wayland ./mmep-desktop";
    }
    msg << "\n  Note: Very old non-conformant Vulkan GPUs (e.g. Intel Haswell / AMD GCN 1.0) are rejected by SDL3 3.4+.";
#elif defined(_WIN32)
    msg << "\n\nWindows troubleshooting:\n"
        << "  1. Try Vulkan backend: mmep-desktop.exe --backend=vulkan\n"
        << "  2. Update GPU drivers (NVIDIA / AMD / Intel) and Windows 10/11.\n"
        << "  3. For detailed logs, run: mmep-desktop.exe --gpu-debug";
#elif defined(__APPLE__)
    msg << "\n\nmacOS Metal troubleshooting:\n"
        << "  1. Ensure macOS 13+ on Apple Silicon (Metal 3) or Metal-capable GPU.\n"
        << "  2. Try explicit backend: ./mmep-desktop --backend=metal --gpu-debug\n"
        << "  3. If running over SSH/headless, attach a display session or GUI login.";
#endif
    return msg.str();
}

LaunchOptions parse_launch_options(std::span<const std::string> args) {
    LaunchOptions opts{};
    auto take_val = [&](std::size_t& i, std::string_view flag) -> std::optional<std::string_view> {
        const std::string_view arg = args[i];
        if (arg.starts_with(flag) && arg.size() > flag.size() && arg[flag.size()] == '=') {
            return arg.substr(flag.size() + 1);
        }
        if (arg == flag && i + 1 < args.size()) {
            return std::string_view(args[++i]);
        }
        return std::nullopt;
    };

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        if (auto v = take_val(i, "--backend")) {
            if (*v == "vulkan") {
                opts.requested_driver = "vulkan";
                opts.gpu_pref = mmep::desktop::GpuBackendPreference::Vulkan;
            } else if (*v == "d3d12" || *v == "direct3d12") {
                opts.requested_driver = "direct3d12";
                opts.gpu_pref = mmep::desktop::GpuBackendPreference::Direct3D12;
            } else if (*v == "metal") {
                opts.requested_driver = "metal";
                opts.gpu_pref = mmep::desktop::GpuBackendPreference::Auto;
            } else if (*v == "auto") {
                opts.requested_driver = nullptr;
                opts.gpu_pref = mmep::desktop::GpuBackendPreference::Auto;
            }
        } else if (auto v = take_val(i, "--view")) {
            if (*v == "2d") opts.initial_view = mmep::desktop::ViewportMode::Map2D;
            else if (*v == "3d") opts.initial_view = mmep::desktop::ViewportMode::Perspective3D;
            else if (*v == "ortho") opts.initial_view = mmep::desktop::ViewportMode::TopDownOrtho3D;
            else if (*v == "indev") opts.initial_view = mmep::desktop::ViewportMode::IsometricIndev;
        } else if (arg == "--read-only") {
            opts.read_only = true;
        } else if (arg == "--whole-world") {
            opts.whole_world = true;
        } else if (arg == "--safe-mode") {
            opts.safe_mode = true;
        } else if (arg == "--gpu-debug") {
            opts.gpu_debug = true;
        } else if (arg == "--png-opaque") {
            opts.png_opaque = true;
        } else if (auto v = take_val(i, "--world")) {
            opts.world_dir = mmep::io::path_from_utf8(*v);
        } else if (auto v = take_val(i, "--dimension")) {
            opts.dimension_id = std::string(*v);
        } else if (auto v = take_val(i, "--vanilla-jar")) {
            opts.vanilla_jar = mmep::io::path_from_utf8(*v);
        } else if (auto v = take_val(i, "--mods-dir")) {
            opts.mods_dir = mmep::io::path_from_utf8(*v);
        } else if (auto v = take_val(i, "--export-indev-png")) {
            opts.export_indev_png = mmep::io::path_from_utf8(*v);
        } else if (auto v = take_val(i, "--log-file")) {
            opts.log_file = mmep::io::path_from_utf8(*v);
        } else if (auto v = take_val(i, "--png-width")) {
            try {
                opts.png_width = static_cast<std::uint32_t>(
                    std::clamp(std::stoi(std::string(*v)), 64, 8192));
            } catch (...) {}
        } else if (auto v = take_val(i, "--png-height")) {
            try {
                opts.png_height = static_cast<std::uint32_t>(
                    std::clamp(std::stoi(std::string(*v)), 64, 8192));
            } catch (...) {}
        }
    }
    return opts;
}

} // namespace

int main(int argc, char** argv) {
    mmep::desktop::configure_allocator_for_streaming();
    const std::vector<std::string> utf8_args = mmep::io::get_cli_args_utf8(argc, argv);
    const LaunchOptions launch = parse_launch_options(utf8_args);

    // КРИТИЧНО для Linux X11 (KDE Plasma / KWin + NVIDIA): не отключаем композитор рабочего стола
    // (SDL3 по умолчанию ставит _NET_WM_BYPASS_COMPOSITOR=1, что вызывает полосу сдвига / screen tearing даже при VSync/FIFO!).
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        spdlog::error("SDL_Init failed: {}", SDL_GetError());
        return 1;
    }

    const std::filesystem::path active_log_path =
        mmep::desktop::init_desktop_logging(launch.log_file);
    g_sdl_gpu_verbose_log = launch.gpu_debug;
    SDL_SetLogOutputFunction(sdl_log_to_spdlog, nullptr);
    SDL_SetLogPriority(
        SDL_LOG_CATEGORY_GPU,
        launch.gpu_debug ? SDL_LOG_PRIORITY_DEBUG : SDL_LOG_PRIORITY_WARN);
    SDL_SetLogPriority(SDL_LOG_CATEGORY_VIDEO, SDL_LOG_PRIORITY_WARN);
    std::filesystem::path active_log_dir =
        active_log_path.empty() ? std::filesystem::path{} : active_log_path.parent_path();
    if (!active_log_path.empty() && active_log_dir.empty()) {
        std::error_code cwd_ec;
        active_log_dir = std::filesystem::current_path(cwd_ec);
    }
    const bool prev_crash_found = mmep::desktop::has_previous_crash_artifact(active_log_dir);
    mmep::desktop::install_crash_handlers(active_log_dir);
    if (launch.safe_mode) {
        spdlog::warn("[SAFE MODE] Запущен безопасный режим: мипмапы и RAM-кэш выключены, снижены потоки и VRAM-лимит.");
    }
    if (launch.gpu_debug) {
        spdlog::warn("[GPU DEBUG] Включён режим отладки/валидации SDL_GPU.");
    }
    const bool is_headless_export = !launch.export_indev_png.empty();

    auto report_fatal_error = [&](SDL_Window* parent_win, const char* title, const std::string& detail) {
        spdlog::error("{}: {}", title, detail);
        if (auto lg = spdlog::default_logger(); lg != nullptr) {
            lg->flush();
        }
        if (!is_headless_export) {
            std::string body = detail;
            if (!active_log_path.empty()) {
                body += "\n\nLog file:\n" + mmep::io::path_to_utf8(active_log_path);
            }
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, body.c_str(), parent_win);
        }
    };

    auto shutdown_logging_and_sdl = []() noexcept {
        // Reset SDL log callback BEFORE SDL_Quit() and stop spdlog::flush_every background thread cleanly!
        SDL_SetLogOutputFunction(SDL_GetDefaultLogOutputFunction(), nullptr);
        if (auto lg = spdlog::default_logger(); lg != nullptr) {
            lg->flush();
        }
        spdlog::shutdown();
        SDL_Quit();
    };

    try {
    const SDL_DisplayID primary_display = SDL_GetPrimaryDisplay();
    const float display_scale = SDL_GetDisplayContentScale(primary_display);
    const float ui_scale = (display_scale > 0.5f) ? display_scale : 1.0f;

    int win_w = static_cast<int>(1480.0f * ui_scale);
    int win_h = static_cast<int>(920.0f * ui_scale);
    SDL_Rect usable_bounds{};
    if (primary_display != 0 && SDL_GetDisplayUsableBounds(primary_display, &usable_bounds) &&
        usable_bounds.w > 0 && usable_bounds.h > 0) {
        const int max_w = std::max(960, static_cast<int>(static_cast<float>(usable_bounds.w) * 0.92f));
        const int max_h = std::max(600, static_cast<int>(static_cast<float>(usable_bounds.h) * 0.92f));
        win_w = std::clamp(win_w, 960, max_w);
        win_h = std::clamp(win_h, 600, max_h);
    }

    // Строго ASCII-дефис в заголовке, чтобы исключить X11 UTF-8 артефакты.
    // Создаём скрытым и показываем только когда GPU и стартовое состояние готовы к кадру #1
    // (устраняет полусекундную вспышку прозрачного окна на Linux и пустой экран при скане инстансов).
    SDL_Window* window = SDL_CreateWindow(
        "MMEP - 3D World Editor & Exporter",
        win_w,
        win_h,
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (window == nullptr) {
        report_fatal_error(nullptr, "MMEP Startup Error", std::string("SDL_CreateWindow failed: ") + SDL_GetError());
        shutdown_logging_and_sdl();
        return 1;
    }
    SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
#ifdef _WIN32
    // На Windows показываем окно до SDL_ClaimWindowForGPUDevice (требование части DXGI/D3D12 драйверов),
    // кроме headless-экспорта HD PNG.
    if (!is_headless_export) {
        SDL_ShowWindow(window);
    }
#endif

    const char* video_driver = SDL_GetCurrentVideoDriver();
    {
        int log_w = 0, log_h = 0, px_w = 0, px_h = 0;
        SDL_GetWindowSize(window, &log_w, &log_h);
        SDL_GetWindowSizeInPixels(window, &px_w, &px_h);
        std::string avail_drivers;
        const int num_gpu = SDL_GetNumGPUDrivers();
        for (int i = 0; i < num_gpu; ++i) {
            if (i > 0) avail_drivers += ", ";
            const char* d = SDL_GetGPUDriver(i);
            avail_drivers += d ? d : "?";
        }
        spdlog::info(
            "Startup display/SDL3: video={}, window_logical={}x{}, window_px={}x{}, display_scale={:.2f}, gpu_drivers=[{}]",
            video_driver ? video_driver : "none",
            log_w,
            log_h,
            px_w,
            px_h,
            ui_scale,
            avail_drivers);
    }

    const SDL_GPUShaderFormat shader_formats =
        mmep::render::VoxelRenderer::embedded_shader_formats();

    auto create_gpu_device = [&](const char* forced_driver, bool require_hw_vulkan) -> SDL_GPUDevice* {
        const SDL_PropertiesID gpu_props = SDL_CreateProperties();
        SDL_SetBooleanProperty(gpu_props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, launch.gpu_debug);
#ifdef SDL_PROP_GPU_DEVICE_CREATE_VERBOSE_BOOLEAN
        // Explicitly disable verbose SDL3 GPU logging in release (SDL3 defaults to true, which costs D3D12 RAM #12717)
        SDL_SetBooleanProperty(gpu_props, SDL_PROP_GPU_DEVICE_CREATE_VERBOSE_BOOLEAN, launch.gpu_debug);
#endif
        if (forced_driver != nullptr && forced_driver[0] != '\0') {
            SDL_SetStringProperty(gpu_props, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, forced_driver);
        }
        SDL_SetBooleanProperty(gpu_props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN,
                               (shader_formats & SDL_GPU_SHADERFORMAT_SPIRV) != 0);
        SDL_SetBooleanProperty(gpu_props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN,
                               (shader_formats & SDL_GPU_SHADERFORMAT_DXIL) != 0);
        SDL_SetBooleanProperty(gpu_props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXBC_BOOLEAN,
                               (shader_formats & SDL_GPU_SHADERFORMAT_DXBC) != 0);
        SDL_SetBooleanProperty(gpu_props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN,
                               (shader_formats & SDL_GPU_SHADERFORMAT_MSL) != 0);
#ifdef SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN
        // Disable unused Vulkan optional features so older/mobile GPUs are not rejected needlessly.
        // Note: keep FEATURE_DEPTH_CLAMPING at SDL3's default (true) because Dear ImGui's
        // imgui_impl_sdlgpu3 backend sets rasterizer_state.enable_depth_clip = false.
        SDL_SetBooleanProperty(gpu_props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, false);
#endif
#ifdef SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN
        SDL_SetBooleanProperty(gpu_props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN, false);
#endif
#ifdef SDL_PROP_GPU_DEVICE_CREATE_VULKAN_REQUIRE_HARDWARE_ACCELERATION_BOOLEAN
        if (require_hw_vulkan) {
            SDL_SetBooleanProperty(
                gpu_props, SDL_PROP_GPU_DEVICE_CREATE_VULKAN_REQUIRE_HARDWARE_ACCELERATION_BOOLEAN, true);
        }
#else
        (void)require_hw_vulkan;
#endif
#ifdef SDL_PROP_GPU_DEVICE_CREATE_D3D12_ALLOW_FEWER_RESOURCE_SLOTS_BOOLEAN
        // Разрешаем D3D12 Resource Binding Tier 1 (Haswell/Broadwell), т.к. MMEP использует <= 1 сэмплера + 1 UBO.
        SDL_SetBooleanProperty(gpu_props, SDL_PROP_GPU_DEVICE_CREATE_D3D12_ALLOW_FEWER_RESOURCE_SLOTS_BOOLEAN, true);
#endif
        SDL_GPUDevice* dev = SDL_CreateGPUDeviceWithProperties(gpu_props);
        SDL_DestroyProperties(gpu_props);
        return dev;
    };

    auto probe_gpu_command_health = [&](SDL_GPUDevice* dev, const char* stage, std::string& out_err) -> bool {
        SDL_ClearError();
        SDL_GPUCommandBuffer* probe = SDL_AcquireGPUCommandBuffer(dev);
        if (probe == nullptr) {
            out_err = std::string(stage) + ": SDL_AcquireGPUCommandBuffer failed: " + SDL_GetError();
            return false;
        }
        if (!SDL_SubmitGPUCommandBuffer(probe)) {
            out_err = std::string(stage) + ": SDL_SubmitGPUCommandBuffer failed: " + SDL_GetError();
            return false;
        }
        if (!SDL_WaitForGPUIdle(dev)) {
            out_err = std::string(stage) + ": SDL_WaitForGPUIdle failed: " + SDL_GetError();
            return false;
        }
        return true;
    };

    mmep::render::VoxelRenderer voxel_renderer;
    bool used_software_gpu_fallback = false;
    bool fell_back_d3d12_to_vulkan = false;
    std::string d3d12_fallback_reason;
    SDL_GPUDevice* gpu_device = nullptr;

    auto try_init_full_gpu_stack = [&](const char* forced_driver,
                                       bool require_hw_vulkan,
                                       std::string& out_err) -> bool {
        SDL_GPUDevice* dev = create_gpu_device(forced_driver, require_hw_vulkan);
        if (dev == nullptr) {
            out_err = std::string("SDL_CreateGPUDevice failed: ") + SDL_GetError();
            return false;
        }
        if (!SDL_ClaimWindowForGPUDevice(dev, window)) {
            out_err = std::string("SDL_ClaimWindowForGPUDevice failed: ") + SDL_GetError();
            SDL_DestroyGPUDevice(dev);
            return false;
        }
        if (!probe_gpu_command_health(dev, "post-claim", out_err)) {
            SDL_ReleaseWindowFromGPUDevice(dev, window);
            SDL_DestroyGPUDevice(dev);
            return false;
        }
        if (auto init_res = voxel_renderer.init(dev); !init_res) {
            out_err = "VoxelRenderer init failed: " + init_res.error().message;
            SDL_ReleaseWindowFromGPUDevice(dev, window);
            SDL_DestroyGPUDevice(dev);
            return false;
        }
        if (!probe_gpu_command_health(dev, "post-renderer-init", out_err)) {
            voxel_renderer.shutdown();
            SDL_ReleaseWindowFromGPUDevice(dev, window);
            SDL_DestroyGPUDevice(dev);
            return false;
        }
        gpu_device = dev;
        return true;
    };

    auto recreate_window_for_fallback = [&]() -> bool {
        if (window != nullptr) {
            SDL_DestroyWindow(window);
            window = nullptr;
        }
        window = SDL_CreateWindow(
            "MMEP - 3D World Editor & Exporter",
            win_w,
            win_h,
            SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (window == nullptr) {
            return false;
        }
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
#ifdef _WIN32
        if (!is_headless_export) {
            SDL_ShowWindow(window);
        }
#endif
        return true;
    };

    std::string primary_err;
    if (!try_init_full_gpu_stack(launch.requested_driver, true, primary_err)) {
        bool recovered = false;
#ifdef _WIN32
        // Автоматический fallback с Direct3D 12 на Vulkan на Windows (пересоздаём HWND, чтобы не тянуть
        // flip-model состояние DXGI на Vulkan surface).
        const bool can_try_vulkan_fallback =
            (launch.requested_driver == nullptr) &&
            ((shader_formats & SDL_GPU_SHADERFORMAT_SPIRV) != 0);
        if (can_try_vulkan_fallback && recreate_window_for_fallback()) {
            spdlog::warn(
                "Primary GPU backend failed ({}); automatically retrying with Vulkan backend...",
                primary_err);
            std::string vk_err;
            if (try_init_full_gpu_stack("vulkan", true, vk_err)) {
                fell_back_d3d12_to_vulkan = true;
                d3d12_fallback_reason = primary_err;
                recovered = true;
            } else {
                spdlog::warn("Hardware Vulkan fallback also failed ({}); trying software fallback...", vk_err);
            }
        }
#endif
        if (!recovered) {
            std::string sw_err;
            (void)recreate_window_for_fallback();
            if (window != nullptr && try_init_full_gpu_stack(launch.requested_driver, false, sw_err)) {
                used_software_gpu_fallback = true;
                spdlog::warn(
                    "Hardware GPU unavailable ({}); fell back to software/non-HW GPU device!",
                    primary_err);
            } else if (window != nullptr && launch.requested_driver == nullptr &&
                       ((shader_formats & SDL_GPU_SHADERFORMAT_SPIRV) != 0) &&
                       recreate_window_for_fallback() &&
                       try_init_full_gpu_stack("vulkan", false, sw_err)) {
                used_software_gpu_fallback = true;
                spdlog::warn(
                    "Hardware GPU unavailable ({}); fell back to software Vulkan device!",
                    primary_err);
            } else {
                report_fatal_error(
                    window,
                    "MMEP GPU Error",
                    build_gpu_init_guidance(video_driver) + "\n\nPrimary error: " + primary_err +
                        "\nFallback error: " + sw_err);
                if (window != nullptr) {
                    SDL_DestroyWindow(window);
                }
                shutdown_logging_and_sdl();
                return 1;
            }
        }
    }

    const char* active_driver = SDL_GetGPUDeviceDriver(gpu_device);
    const SDL_GPUShaderFormat supported_shader_formats = SDL_GetGPUShaderFormats(gpu_device);
    const bool is_d3d12 = (active_driver != nullptr && std::string_view(active_driver) == "direct3d12");
    const bool is_x11 = (video_driver != nullptr && std::string_view(video_driver) == "x11");
    SDL_GPUPresentMode current_present_mode = SDL_GPU_PRESENTMODE_VSYNC; // SDL_ClaimWindowForGPUDevice default
    std::uint32_t current_frames_in_flight = 2U;                         // SDL3 default

    auto apply_swapchain_present_mode = [&](int requested_mode,
                                            std::string& out_label,
                                            bool wait_idle = false,
                                            bool force_reapply = false) -> SDL_GPUPresentMode {
        SDL_GPUPresentMode desired = SDL_GPU_PRESENTMODE_VSYNC;
        if (requested_mode == 0) {
            desired = SDL_GPU_PRESENTMODE_IMMEDIATE;
        } else if (requested_mode == 2) {
            desired = SDL_GPU_PRESENTMODE_MAILBOX;
        }
        SDL_GPUPresentMode effective = desired;
        if (!SDL_WindowSupportsGPUPresentMode(gpu_device, window, effective)) {
            if (effective == SDL_GPU_PRESENTMODE_MAILBOX &&
                SDL_WindowSupportsGPUPresentMode(gpu_device, window, SDL_GPU_PRESENTMODE_VSYNC)) {
                effective = SDL_GPU_PRESENTMODE_VSYNC;
            } else if (effective == SDL_GPU_PRESENTMODE_IMMEDIATE &&
                       SDL_WindowSupportsGPUPresentMode(gpu_device, window, SDL_GPU_PRESENTMODE_VSYNC)) {
                effective = SDL_GPU_PRESENTMODE_VSYNC;
            } else {
                effective = SDL_GPU_PRESENTMODE_VSYNC;
            }
        }
        // На Direct3D 12 SDL3 3.4.x при каждом вызове SDL_SetGPUAllowedFramesInFlight
        // безусловно пересоздаёт swapchain (и зажимает swapchainTextureCount в 2..3),
        // что на Windows может привести к сбою CreateSwapChainForHwnd и dangling activeTexture.
        const std::uint32_t desired_frames = (effective == SDL_GPU_PRESENTMODE_VSYNC) ? 1U : 2U;
        const bool need_frames_change = !is_d3d12 && (desired_frames != current_frames_in_flight);
        const bool need_params_change = (effective != current_present_mode) || (force_reapply && is_x11);

        if (wait_idle && (need_frames_change || need_params_change)) {
            SDL_WaitForGPUIdle(gpu_device);
        }
        if (need_frames_change) {
            if (SDL_SetGPUAllowedFramesInFlight(gpu_device, desired_frames)) {
                current_frames_in_flight = desired_frames;
            } else {
                spdlog::warn("SDL_SetGPUAllowedFramesInFlight({}) failed: {}", desired_frames, SDL_GetError());
            }
        }
        if (need_params_change &&
            SDL_WindowSupportsGPUSwapchainComposition(gpu_device, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR)) {
            if (SDL_SetGPUSwapchainParameters(
                    gpu_device,
                    window,
                    SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
                    effective)) {
                current_present_mode = effective;
            } else {
                spdlog::warn("SDL_SetGPUSwapchainParameters failed: {}", SDL_GetError());
            }
        }
        switch (current_present_mode) {
            case SDL_GPU_PRESENTMODE_IMMEDIATE: out_label = "Без VSync (Immediate)"; break;
            case SDL_GPU_PRESENTMODE_MAILBOX:   out_label = "Mailbox (без разрывов)"; break;
            case SDL_GPU_PRESENTMODE_VSYNC:
            default:
                out_label = (current_frames_in_flight == 1U)
                    ? "VSync / FIFO (1 кадр, без разрывов)"
                    : "VSync / FIFO (без разрывов)";
                break;
        }
        return current_present_mode;
    };

    std::string gpu_driver_info;
    std::string sdl_adapter_name;
    std::string sdl_driver_name;
    std::string sdl_driver_version;
    if (const SDL_PropertiesID dev_props = SDL_GetGPUDeviceProperties(gpu_device); dev_props != 0) {
#ifdef SDL_PROP_GPU_DEVICE_NAME_STRING
        if (const char* n = SDL_GetStringProperty(dev_props, SDL_PROP_GPU_DEVICE_NAME_STRING, ""); n && n[0]) {
            sdl_adapter_name = n;
        }
#endif
#ifdef SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING
        if (const char* dn = SDL_GetStringProperty(dev_props, SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, ""); dn && dn[0]) {
            sdl_driver_name = dn;
        }
#endif
#ifdef SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING
        if (const char* dv = SDL_GetStringProperty(dev_props, SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING, ""); dv && dv[0]) {
            sdl_driver_version = dv;
        }
#endif
#ifdef SDL_PROP_GPU_DEVICE_DRIVER_INFO_STRING
        if (const char* info = SDL_GetStringProperty(dev_props, SDL_PROP_GPU_DEVICE_DRIVER_INFO_STRING, ""); info && info[0]) {
            gpu_driver_info = info;
        }
#endif
    }
    spdlog::info(
        "SDL_GPU Device Props: adapter=\"{}\", driver_name=\"{}\", driver_ver=\"{}\", shader_formats=[{}], embedded=[{}]",
        sdl_adapter_name.empty() ? "n/a" : sdl_adapter_name,
        sdl_driver_name.empty() ? "n/a" : sdl_driver_name,
        sdl_driver_version.empty() ? "n/a" : sdl_driver_version,
        format_shader_formats_mask(supported_shader_formats),
        format_shader_formats_mask(mmep::render::VoxelRenderer::embedded_shader_formats()));
    float refresh_hz = 0.0f;
    if (const SDL_DisplayMode* dm = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window)); dm != nullptr) {
        refresh_hz = dm->refresh_rate;
    }
    const auto& gpu_hw = mmep::desktop::query_gpu_hardware_info();
    if (gpu_hw.detected) {
        spdlog::info(
            "SDL_GPU initialized using backend: {} (video: {}, {:.1f} Hz) | GPU: {} ({} MiB VRAM){}{}",
            active_driver ? active_driver : "unknown",
            video_driver ? video_driver : "unknown",
            refresh_hz,
            gpu_hw.device_name,
            gpu_hw.dedicated_vram_bytes / (1024ULL * 1024ULL),
            gpu_driver_info.empty() ? "" : " | Driver: ",
            gpu_driver_info);
    } else {
        spdlog::info(
            "SDL_GPU initialized using backend: {} (video: {}, {:.1f} Hz){}{}",
            active_driver ? active_driver : "unknown",
            video_driver ? video_driver : "unknown",
            refresh_hz,
            gpu_driver_info.empty() ? "" : " | Driver: ",
            gpu_driver_info);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.IniFilename = nullptr; // Всегда чистая программная раскладка без мусорного imgui.ini в репо

    mmep::desktop::AppState state;
    state.thumbnails.init(gpu_device);
    state.active_log_path = active_log_path;
    state.active_gpu_driver_info = gpu_driver_info;
    state.active_video_driver = (video_driver != nullptr) ? video_driver : "unknown";
    state.active_display_scale = ui_scale;
    state.safe_mode_active = launch.safe_mode;
    state.previous_crash_detected = prev_crash_found;
    if (launch.safe_mode) {
        state.settings.use_atlas_mipmaps = false;
        state.settings.enable_ram_mesh_cache = false;
        state.settings.max_gpu_vram_mb = std::min(state.settings.max_gpu_vram_mb, 2048);
        state.settings.worker_threads = std::min(
            state.settings.worker_threads > 0 ? state.settings.worker_threads : 4, 4);
        state.apply_settings_to_runtime();
    }
    if (prev_crash_found) {
        state.log_status(
            mmep::desktop::StatusSeverity::Warning,
            "Обнаружен файл сбоя предыдущей сессии (crash.log/crash.dmp). Вы можете собрать баг-репорт (.zip) в меню «Справка» или панели логов.");
    }
    if (fell_back_d3d12_to_vulkan) {
        state.log_status(
            mmep::desktop::StatusSeverity::Warning,
            "Direct3D 12 вернул ошибку запуска (" + d3d12_fallback_reason +
                ") — выполнен автоматический переход на Vulkan.");
    }
    if (used_software_gpu_fallback) {
        state.log_status(
            mmep::desktop::StatusSeverity::Warning,
            "Внимание: аппаратный Vulkan GPU не найден — запущен программный рендер (низкий FPS). Установите драйвер Vulkan (vulkan-intel / vulkan-radeon / nvidia-utils).");
    }
    SDL_GPUPresentMode active_present_mode =
        apply_swapchain_present_mode(state.settings.vsync_mode, state.active_present_mode_label, false, false);
    state.request_swapchain_sync = false;
    spdlog::info("Swapchain PresentMode: {}", state.active_present_mode_label);
    if (state.safe_rss_budget_bytes == 0) {
        state.safe_rss_budget_bytes = mmep::desktop::compute_safe_rss_budget_bytes();
    }
    state.cached_rss_bytes = mmep::desktop::get_process_rss_bytes();
    state.active_gpu_driver = (active_driver != nullptr) ? active_driver : "unknown";
    state.gpu_pref = launch.gpu_pref;
    state.open_read_only = launch.read_only;
    if (launch.initial_view.has_value()) {
        state.set_viewport_mode(*launch.initial_view);
    }

    mmep::desktop::init_desktop_style(ui_scale, state.theme, state.accent, state.ui_rounding);
    state.fonts = mmep::desktop::load_desktop_fonts(io, 15.0f);

    if (!launch.vanilla_jar.empty()) {
        state.set_vanilla_jar(launch.vanilla_jar);
    }
    if (!launch.mods_dir.empty()) {
        state.add_mods_from_directory(launch.mods_dir);
    }
    if (!launch.world_dir.empty() && state.open_world(launch.world_dir, launch.dimension_id)) {
        state.request_clear_gpu_scene = false;
        if (launch.whole_world) {
            state.start_viewport_mesh_whole_world_surface();
        } else {
            state.start_viewport_mesh_job();
        }
        if (!launch.export_indev_png.empty()) {
            state.hd_screenshot.width = launch.png_width;
            state.hd_screenshot.height = launch.png_height;
            state.hd_screenshot.transparent_bg = !launch.png_opaque;
            state.hd_screenshot.camera_mode = mmep::desktop::HdScreenshotCameraMode::IndevAutoFit;
            state.hd_screenshot.target_bounds = mmep::desktop::HdScreenshotTargetBounds::LoadedScene;
            state.hd_screenshot.pending_output_path = launch.export_indev_png;
            state.hd_screenshot.exit_after_export = true;
        }
    }

    const bool imgui_sdl_ok = ImGui_ImplSDL3_InitForSDLGPU(window);
    ImGui_ImplSDLGPU3_InitInfo gpu_init{};
    gpu_init.Device = gpu_device;
    gpu_init.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(gpu_device, window);
    gpu_init.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
    gpu_init.SwapchainComposition = SDL_GPU_SWAPCHAINCOMPOSITION_SDR;
    gpu_init.PresentMode = active_present_mode;
    const bool imgui_gpu_ok = ImGui_ImplSDLGPU3_Init(&gpu_init);
    spdlog::info(
        "ImGui init: sdl3_ok={}, sdlgpu3_ok={}, swapchain_fmt={}, window={}x{}, display_scale={:.2f}",
        imgui_sdl_ok,
        imgui_gpu_ok,
        static_cast<int>(gpu_init.ColorTargetFormat),
        win_w,
        win_h,
        ui_scale);
    if (!imgui_sdl_ok || !imgui_gpu_ok) {
        const std::string err = SDL_GetError();
        spdlog::error("ImGui backend initialization failed! sdl3_ok={}, sdlgpu3_ok={}, SDL_GetError={}",
                      imgui_sdl_ok, imgui_gpu_ok, err);
        report_fatal_error(
            window,
            "MMEP UI Initialization Error",
            "Failed to initialize Dear ImGui SDL3/GPU backend (sdl3_ok=" +
                std::string(imgui_sdl_ok ? "true" : "false") + ", sdlgpu3_ok=" +
                std::string(imgui_gpu_ok ? "true" : "false") + "):\n" + err);
        if (imgui_gpu_ok) ImGui_ImplSDLGPU3_Shutdown();
        if (imgui_sdl_ok) ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        state.thumbnails.shutdown();
        voxel_renderer.shutdown();
        SDL_ReleaseWindowFromGPUDevice(gpu_device, window);
        SDL_DestroyGPUDevice(gpu_device);
        SDL_DestroyWindow(window);
        shutdown_logging_and_sdl();
        return 1;
    }

#ifndef _WIN32
    // Показываем окно строго после завершения всей инициализации (инстансы, шрифты, ImGui),
    // чтобы полностью исключить полусекундный прозрачный/пустой прямоугольник на Linux X11/Wayland!
    if (!is_headless_export) {
        SDL_ShowWindow(window);
    }
#endif

    bool running = true;
    bool first_frame_logged = false;
    bool first_imgui_device_check_done = false;
    int gpu_acquire_fail_logs = 0;
    int gpu_submit_fail_logs = 0;
    int zero_display_size_frames = 0;
    int active_frames_remaining = 6; // Несколько кадров после каждого события, затем idle-сон
    const std::uint64_t perf_freq = SDL_GetPerformanceFrequency();
    std::uint64_t last_counter = SDL_GetPerformanceCounter();
    auto last_rss_poll = std::chrono::steady_clock::now();
    auto last_window_resize_tp = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    bool resize_debounce_pending = false;

    while (running) {
        SDL_Event event;
        const bool keep_awake =
            active_frames_remaining > 0 ||
            resize_debounce_pending ||
            state.is_job_running() ||
            state.has_pending_stream_batches() ||
            state.is_map_job_running() ||
            state.is_modrinth_job_running() ||
            state.is_player_lookup_running() ||
            !state.hd_screenshot.pending_output_path.empty() ||
            state.camera_interaction_active ||
            state.viewport_dragging_rmb ||
            state.viewport_dragging_mmb ||
            state.viewport_brush_dragging ||
            state.dragging_selection_face >= 0 ||
            state.map_2d_view.dragging_pan ||
            state.map_2d_view.dragging_select;

        auto release_relative_mouse = [&]() {
            if (state.relative_mouse_active) {
                SDL_SetWindowRelativeMouseMode(window, false);
                // Телепортируем курсор в центр вьюпорта (а не в старую точку захвата),
                // чтобы повторные быстрые движения мышью всегда начинались с центра экрана.
                int ww = 0;
                int wh = 0;
                SDL_GetWindowSize(window, &ww, &wh);
                const float cx = (state.viewport_center_x > 8.0f && state.viewport_center_x < static_cast<float>(ww) - 8.0f)
                    ? state.viewport_center_x
                    : static_cast<float>(ww) * 0.5f;
                const float cy = (state.viewport_center_y > 8.0f && state.viewport_center_y < static_cast<float>(wh) - 8.0f)
                    ? state.viewport_center_y
                    : static_cast<float>(wh) * 0.5f;
                SDL_WarpMouseInWindow(window, cx, cy);
                io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
                state.relative_mouse_active = false;
            }
            state.relative_mouse_dx = 0.0;
            state.relative_mouse_dy = 0.0;
        };

        auto handle_close_event = [&]() {
            release_relative_mouse();
            if (state.has_any_unsaved_docs() &&
                !state.force_exit_confirmed &&
                !state.hd_screenshot.exit_after_export) {
                state.show_unsaved_exit_modal = true;
                active_frames_remaining = std::max(active_frames_remaining, 6);
            } else {
                running = false;
            }
        };

        state.relative_mouse_dx = 0.0;
        state.relative_mouse_dy = 0.0;
        const std::uint64_t frame_start_ns = SDL_GetTicksNS();

        auto dispatch_sdl_event = [&](const SDL_Event& ev) {
            if (ev.type == SDL_EVENT_MOUSE_MOTION && state.relative_mouse_active) {
                state.relative_mouse_dx += static_cast<double>(ev.motion.xrel);
                state.relative_mouse_dy += static_cast<double>(ev.motion.yrel);
                return;
            }
            ImGui_ImplSDL3_ProcessEvent(&ev);
            if (ev.type == SDL_EVENT_QUIT ||
                (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                 ev.window.windowID == SDL_GetWindowID(window))) {
                handle_close_event();
            } else if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST ||
                       ev.type == SDL_EVENT_WINDOW_MINIMIZED) {
                state.viewport_dragging_rmb = false;
                state.viewport_dragging_mmb = false;
                state.map_2d_view.dragging_pan = false;
                release_relative_mouse();
            } else if (ev.type == SDL_EVENT_WINDOW_RESIZED ||
                       ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
                       ev.type == SDL_EVENT_WINDOW_MAXIMIZED ||
                       ev.type == SDL_EVENT_WINDOW_RESTORED) {
                last_window_resize_tp = std::chrono::steady_clock::now();
                resize_debounce_pending = true;
                // Повторное подтверждение PresentMode после resize нужно только для X11/Vulkan (защита от tearing на X11/NVIDIA).
                // На Windows Direct3D 12 SDL3 сам безопасно обновляет буферы через IDXGISwapChain::ResizeBuffers.
                if (is_x11) {
                    state.request_swapchain_sync = true;
                }
            }
        };

        if (!keep_awake) {
            if (SDL_WaitEventTimeout(&event, 100)) {
                dispatch_sdl_event(event);
                active_frames_remaining = std::max(active_frames_remaining, 4);
            }
        }
        while (SDL_PollEvent(&event)) {
            dispatch_sdl_event(event);
            active_frames_remaining = std::max(active_frames_remaining, 4);
        }
        if (!running) {
            release_relative_mouse();
            break;
        }

        if (state.request_swapchain_sync) {
            active_present_mode = apply_swapchain_present_mode(
                state.settings.vsync_mode, state.active_present_mode_label, true, is_x11);
            state.request_swapchain_sync = false;
        }

        const std::uint64_t now_counter = SDL_GetPerformanceCounter();
        const float dt_seconds = (perf_freq > 0)
            ? static_cast<float>(
                  static_cast<double>(now_counter - last_counter) / static_cast<double>(perf_freq))
            : (1.0f / 60.0f);
        last_counter = now_counter;

        mmep::desktop::process_pending_dialogs(state);
        state.poll_background_job();

        const auto now_tp = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now_tp - last_rss_poll).count() >= 500) {
            state.cached_rss_bytes = mmep::desktop::get_process_rss_bytes();
            state.tick_autosave();
            last_rss_poll = now_tp;
        }

        if (state.request_clear_gpu_scene) {
            voxel_renderer.clear_scene();
            state.current_gpu_geometry_bytes.store(0, std::memory_order_relaxed);
            state.request_clear_gpu_scene = false;
            state.streaming_scene_initialized = false;
            state.active_scene_batched_4x4 = false;
            state.has_lod_upgrade_check = false;
            state.loaded_3d_chunks.clear();
            state.loaded_3d_detailed_chunks.clear();
            state.loaded_3d_lod_chunks.clear();
            state.detailed_super_members_.clear();
            state.lod_super_members_.clear();
            active_frames_remaining = std::max(active_frames_remaining, 2);
        }

        // Потоковая заливка готовых 3D-батчей (макс. 2 батча за кадр для плавных 60 FPS)
        const int max_batches_this_frame = state.hd_screenshot.exit_after_export ? 16 : 2;
        for (int b = 0; b < max_batches_this_frame; ++b) {
            auto batch_opt = state.take_next_stream_batch();
            if (!batch_opt.has_value()) {
                break;
            }
            const auto& batch = *batch_opt;
            if (batch.reset_scene) {
                auto init_res = voxel_renderer.init_streaming_scene(
                    batch.atlas_w,
                    batch.atlas_h,
                    batch.atlas_rgba_slice,
                    batch.origin);
                if (!init_res) {
                    state.log_status(
                        mmep::desktop::StatusSeverity::Error,
                        "Ошибка инициализации 3D-атласа GPU: " + init_res.error().message);
                    continue;
                }
                state.streaming_scene_initialized = true;
            }
            if (!batch.evict_chunks.empty()) {
                voxel_renderer.remove_chunks(batch.evict_chunks);
            }
            if (!batch.evict_lod_chunks.empty()) {
                voxel_renderer.remove_lod_chunks(batch.evict_lod_chunks);
            }
            if (!batch.reset_scene && batch.dirty_y_height > 0 && !batch.atlas_rgba_slice.empty()) {
                auto patch_res = voxel_renderer.update_atlas_rows(
                    batch.dirty_y_start,
                    batch.dirty_y_height,
                    batch.atlas_rgba_slice,
                    batch.atlas_texture_count);
                if (!patch_res) {
                    state.log_status(
                        mmep::desktop::StatusSeverity::Error,
                        "Ошибка обновления 3D-атласа GPU: " + patch_res.error().message);
                }
            }
            if (!batch.chunks.empty()) {
                auto up_res = voxel_renderer.update_chunks(batch.chunks);
                if (!up_res) {
                    state.log_status(
                        mmep::desktop::StatusSeverity::Error,
                        "Ошибка загрузки чанков на GPU: " + up_res.error().message);
                }
            }
            if (!batch.lod_chunks.empty()) {
                auto lod_res = voxel_renderer.update_lod_chunks(batch.lod_chunks);
                if (!lod_res) {
                    state.log_status(
                        mmep::desktop::StatusSeverity::Error,
                        "Ошибка загрузки LOD супер-чанков на GPU: " + lod_res.error().message);
                }
            }
            state.apply_stream_batch_metadata(batch);
            const auto gstats = voxel_renderer.scene_stats();
            state.current_gpu_geometry_bytes.store(gstats.gpu_geometry_bytes, std::memory_order_relaxed);
            if (gstats.has_geometry_bounds) {
                state.has_loaded_3d_bounds = true;
                state.loaded_3d_min = gstats.geometry_min;
                state.loaded_3d_max = gstats.geometry_max;
            }
            active_frames_remaining = std::max(active_frames_remaining, 2);
        }

        if (state.request_clear_map_2d) {
            voxel_renderer.clear_map_2d();
            state.request_clear_map_2d = false;
            active_frames_remaining = std::max(active_frames_remaining, 2);
        }
        if (auto ready_map = state.take_ready_map_2d(); ready_map.has_value()) {
            if (auto upload_res = voxel_renderer.upload_map_2d(*ready_map); !upload_res) {
                state.log_status(
                    mmep::desktop::StatusSeverity::Error,
                    "Ошибка загрузки 2D-карты на GPU: " + upload_res.error().message);
            } else {
                state.set_active_map_2d_metadata(*ready_map);
            }
            active_frames_remaining = std::max(active_frames_remaining, 2);
        }

        // Динамический апгрейд ближайших 4x4 LOD-чанков до 1:1 деталей при подлёте камеры
        state.maybe_upgrade_nearby_lod_chunks();
        // Авто-стриминг вокруг камеры при полёте (если включён пользователем)
        state.maybe_trigger_auto_camera_stream();

        // Оффскрин HD PNG экспорт (выполняется на главном GPU-потоке после полной готовности 3D-сцены)
        if (!state.hd_screenshot.pending_output_path.empty() &&
            !state.is_job_running() &&
            !state.has_pending_stream_batches()) {
            if (!state.has_loaded_3d_scene) {
                state.log_status(
                    mmep::desktop::StatusSeverity::Error,
                    "HD PNG отменён: 3D-сцена пуста или не удалось построить меш.");
                state.hd_screenshot.pending_output_path.clear();
                if (state.hd_screenshot.exit_after_export) {
                    running = false;
                    break;
                }
            } else {
            const auto t0 = std::chrono::steady_clock::now();
            const std::filesystem::path out_path = state.hd_screenshot.pending_output_path;
            state.hd_screenshot.pending_output_path.clear();

            const std::uint32_t w = std::clamp<std::uint32_t>(state.hd_screenshot.width, 64U, 8192U);
            const std::uint32_t h = std::clamp<std::uint32_t>(state.hd_screenshot.height, 64U, 8192U);
            const float aspect = static_cast<float>(w) / static_cast<float>(h);

            const auto [shot_lo, shot_hi] = state.resolve_hd_screenshot_bounds(voxel_renderer);
            mmep::render::Camera shot_cam = state.camera;
            const int shot_turn = ((state.hd_screenshot.ind_quarter_turn % 4) + 4) % 4;
            if (state.hd_screenshot.camera_mode == mmep::desktop::HdScreenshotCameraMode::IndevAutoFit) {
                shot_cam.set_mode(mmep::render::CameraMode::IsometricOrtho);
                // Детерминированный базовый ракурс (никогда не зависит от текущего yaw и не двоится после превью)
                shot_cam.set_yaw_pitch_deg(
                    -135.0 + static_cast<double>(shot_turn) * 90.0,
                    mmep::render::Camera::kTrueIsometricPitchDeg);
                shot_cam.fit_box_ortho(shot_lo, shot_hi, aspect, 1.04);
            } else if (state.hd_screenshot.camera_mode == mmep::desktop::HdScreenshotCameraMode::TopDownOrtho) {
                shot_cam.set_mode(mmep::render::CameraMode::TopDownOrtho);
                shot_cam.set_top_down_yaw_deg(static_cast<double>(shot_turn) * 90.0);
                shot_cam.fit_box_ortho(shot_lo, shot_hi, aspect, 1.03);
            }

            spdlog::info(
                "HD PNG кадрирование: {}x{}, режим={}, бокс=[({},{},{})..({},{},{})] ({}x{}x{} бл.), ortho_h={:.1f}",
                w,
                h,
                static_cast<int>(state.hd_screenshot.camera_mode),
                shot_lo.x,
                shot_lo.y,
                shot_lo.z,
                shot_hi.x,
                shot_hi.y,
                shot_hi.z,
                shot_hi.x - shot_lo.x + 1,
                shot_hi.y - shot_lo.y + 1,
                shot_hi.z - shot_lo.z + 1,
                shot_cam.ortho_height());

            const auto ui_colors = mmep::desktop::make_ui_colors(state.theme, state.accent);
            mmep::render::RenderFrameParams shot_params{};
            shot_params.camera = &shot_cam;
            shot_params.selection_min = shot_lo;
            shot_params.selection_max = shot_hi;
            shot_params.show_grid = state.hd_screenshot.include_grid;
            shot_params.show_selection_box = false;
            shot_params.show_cursor_box = false;
            shot_params.enable_fog =
                (state.hd_screenshot.camera_mode == mmep::desktop::HdScreenshotCameraMode::CurrentView) &&
                state.viewport_enable_fog;
            shot_params.use_mipmaps = state.settings.use_atlas_mipmaps;
            shot_params.enable_msaa = state.settings.enable_msaa_4x && !state.safe_mode_active;
            if (state.hd_screenshot.target_bounds == mmep::desktop::HdScreenshotTargetBounds::SelectionBox &&
                state.hd_screenshot.clip_to_selection) {
                shot_params.clip_to_box = true;
                shot_params.clip_min = shot_lo;
                shot_params.clip_max = shot_hi;
            }
            shot_params.clear_color = state.hd_screenshot.transparent_bg
                ? std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f}
                : std::array<float, 4>{
                      ui_colors.bg_canvas.x,
                      ui_colors.bg_canvas.y,
                      ui_colors.bg_canvas.z,
                      1.0f,
                  };

            auto rgba_res = voxel_renderer.render_offscreen_rgba(w, h, shot_params);
            if (!rgba_res) {
                state.log_status(
                    mmep::desktop::StatusSeverity::Error,
                    "Ошибка HD-рендера PNG: " + rgba_res.error().message);
            } else {
                auto png_res = mmep::exporter::write_rgba_png_file(
                    out_path,
                    static_cast<int>(w),
                    static_cast<int>(h),
                    rgba_res.value());
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - t0)
                                    .count();
                if (!png_res) {
                    state.log_status(
                        mmep::desktop::StatusSeverity::Error,
                        "Ошибка записи HD PNG: " + png_res.error().message);
                } else {
                    std::error_code ec;
                    const auto fsize_kb = std::filesystem::file_size(out_path, ec) / 1024ULL;
                    std::ostringstream oss;
                    oss << "HD PNG сохранен за " << ms << " мс: "
                        << mmep::io::path_to_utf8(out_path.filename())
                        << " (" << w << "x" << h << ", " << fsize_kb << " КиБ"
                        << (state.hd_screenshot.transparent_bg ? ", прозрачный фон)" : ")");
                    state.log_status(mmep::desktop::StatusSeverity::Success, oss.str());
                }
            }

            if (state.hd_screenshot.exit_after_export) {
                running = false;
                break;
            }
            active_frames_remaining = std::max(active_frames_remaining, 2);
            }
        }

        if (is_headless_export) {
            // В headless-режиме (CLI --export-indev-png) окно скрыто (SDL_WINDOW_HIDDEN),
            // поэтому не вызываем ImGui / SDL_WaitAndAcquireGPUSwapchainTexture (защита от Wayland/DXGI дедлока).
            SDL_Delay(4);
            continue;
        }

        if ((SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) != 0) {
            SDL_Delay(20);
            continue;
        }

        // Инвариант: ресайз оффскрин-таргета строго ДО ImGui::NewFrame(),
        // чтобы color_texture() не менялся во время построения DrawData.
        // На интерактивном изменении размера / переходе в полноэкранный режим делаем лёгкий дебаунс (~90 мс),
        // чтобы не пересоздавать 4K/MSAA текстуры GPU каждый кадр перетаскивания (убирает пролаг на Windows).
        const bool target_uninitialized =
            (voxel_renderer.target_width() == 0 || voxel_renderer.target_height() == 0);
        const bool target_size_changed =
            (voxel_renderer.target_width() != state.viewport_px_w ||
             voxel_renderer.target_height() != state.viewport_px_h);
        const auto since_resize_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - last_window_resize_tp).count();
        if (target_uninitialized || (target_size_changed && since_resize_ms >= 90)) {
            voxel_renderer.resize_if_needed(state.viewport_px_w, state.viewport_px_h);
            resize_debounce_pending = false;
        } else if (!target_size_changed && since_resize_ms >= 90) {
            resize_debounce_pending = false;
        } else if (target_size_changed) {
            resize_debounce_pending = true;
            active_frames_remaining = std::max(active_frames_remaining, 2);
        }

        if (!first_imgui_device_check_done) {
            SDL_ClearError();
        }
        ImGui_ImplSDLGPU3_NewFrame();
        if (!first_imgui_device_check_done) {
            first_imgui_device_check_done = true;
            const char* err = SDL_GetError();
            if (err != nullptr && err[0] != '\0') {
                spdlog::error("SDL error after first ImGui_ImplSDLGPU3_NewFrame (shaders/pipeline): {}", err);
            }
        }
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();

        if (!mmep::desktop::draw_desktop_ui(window, state, voxel_renderer, dt_seconds)) {
            running = false;
        }

        // Синхронизация бесконечного курсора (SDL Relative Mouse Mode) при вращении/перемещении камеры во всех режимах
        const bool want_relative_mouse =
            running &&
            state.settings.infinite_mouse_drag &&
            (state.viewport_dragging_rmb ||
             state.viewport_dragging_mmb ||
             state.map_2d_view.dragging_pan);
        if (want_relative_mouse && !state.relative_mouse_active) {
            if (SDL_SetWindowRelativeMouseMode(window, true)) {
                SDL_GetRelativeMouseState(nullptr, nullptr);
                io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
                state.relative_mouse_active = true;
            }
        } else if (!want_relative_mouse && state.relative_mouse_active) {
            release_relative_mouse();
        }

        if (state.camera_interaction_active ||
            voxel_renderer.target_width() != state.viewport_px_w ||
            voxel_renderer.target_height() != state.viewport_px_h) {
            active_frames_remaining = std::max(active_frames_remaining, 2);
        }

        ImGui::Render();
        ImDrawData* draw_data = ImGui::GetDrawData();
        const bool is_minimized =
            (draw_data->DisplaySize.x <= 0.0f || draw_data->DisplaySize.y <= 0.0f);
        if (is_minimized) {
            ++zero_display_size_frames;
            if (zero_display_size_frames == 1 || zero_display_size_frames == 10) {
                int cw = 0, ch = 0, pw = 0, ph = 0;
                SDL_GetWindowSize(window, &cw, &ch);
                SDL_GetWindowSizeInPixels(window, &pw, &ph);
                spdlog::warn(
                    "Frame skipped: ImGui DisplaySize={:.0f}x{:.0f} (win_logical={}x{}, win_px={}x{}, count={})",
                    draw_data->DisplaySize.x, draw_data->DisplaySize.y, cw, ch, pw, ph, zero_display_size_frames);
            }
            SDL_Delay(16);
            continue;
        }
        zero_display_size_frames = 0;

        SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu_device);
        if (cmd == nullptr) {
            if (gpu_acquire_fail_logs < 5) {
                ++gpu_acquire_fail_logs;
                const std::string err = SDL_GetError();
                spdlog::error("SDL_AcquireGPUCommandBuffer returned null: {}", err);
                if (gpu_acquire_fail_logs == 5 && !first_frame_logged) {
                    report_fatal_error(
                        window,
                        "MMEP GPU Frame Error",
                        "GPU backend (" + std::string(active_driver ? active_driver : "unknown") +
                            ") failed to acquire command buffers:\n" + err +
                            "\n\nTry launching mmep-desktop-vulkan.exe (or --backend=vulkan / --gpu-debug).");
                }
            }
            SDL_Delay(16);
            continue;
        }
        SDL_GPUTexture* swapchain_tex = nullptr;
        Uint32 swapchain_w = 0;
        Uint32 swapchain_h = 0;
        const bool acquired_swapchain =
            SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, &swapchain_tex, &swapchain_w, &swapchain_h);
        if (!acquired_swapchain || swapchain_tex == nullptr) {
            if (gpu_acquire_fail_logs < 5) {
                ++gpu_acquire_fail_logs;
                if (!acquired_swapchain) {
                    spdlog::error("SDL_WaitAndAcquireGPUSwapchainTexture failed: {}", SDL_GetError());
                } else {
                    spdlog::warn("SDL_WaitAndAcquireGPUSwapchainTexture returned null texture");
                }
            }
            SDL_CancelGPUCommandBuffer(cmd);
            SDL_Delay(16);
            continue;
        }
        bool rendered_main_pass = false;
        {
            // 0. Инкрементальная заливка измененных 3D-чанков на GPU в том же кадре (0-frame lag)
            if (auto chunk_updates = state.take_pending_chunk_updates(); !chunk_updates.empty()) {
                if (auto upd_res = voxel_renderer.update_chunks(chunk_updates); !upd_res) {
                    state.log_status(
                        mmep::desktop::StatusSeverity::Error,
                        "Ошибка обновления 3D-чанков на GPU: " + upd_res.error().message);
                } else {
                    const auto gstats = voxel_renderer.scene_stats();
                    state.current_gpu_geometry_bytes.store(gstats.gpu_geometry_bytes, std::memory_order_relaxed);
                    if (gstats.has_geometry_bounds) {
                        state.has_loaded_3d_bounds = true;
                        state.loaded_3d_min = gstats.geometry_min;
                        state.loaded_3d_max = gstats.geometry_max;
                    }
                }
                active_frames_remaining = std::max(active_frames_remaining, 2);
            }

            // 1. Оффскрин 3D-рендер мира и оверлеев в color_texture() ДО swapchain-пасса ImGui
            if (state.active_doc_idx >= 0 && state.viewport_mode != mmep::desktop::ViewportMode::Map2D) {
                const auto [sel_lo, sel_hi] = state.normalized_selection();
                const auto ui_colors = mmep::desktop::make_ui_colors(state.theme, state.accent);
                mmep::render::Camera viewport_cam = state.camera;
                if (state.hd_screenshot.show_frame_overlay &&
                    state.viewport_px_w > 0 && state.viewport_px_h > 0) {
                    const double vp_aspect =
                        static_cast<double>(state.viewport_px_w) / static_cast<double>(state.viewport_px_h);
                    const double hd_w =
                        static_cast<double>(std::clamp<std::uint32_t>(state.hd_screenshot.width, 64U, 8192U));
                    const double hd_h =
                        static_cast<double>(std::clamp<std::uint32_t>(state.hd_screenshot.height, 64U, 8192U));
                    const double target_aspect = hd_w / hd_h;
                    if (target_aspect > vp_aspect + 1e-4) {
                        const double k = target_aspect / vp_aspect;
                        if (viewport_cam.is_ortho()) {
                            viewport_cam.set_ortho_height(viewport_cam.ortho_height() * k);
                        } else {
                            constexpr double kPi = 3.14159265358979323846;
                            const double half_rad = static_cast<double>(viewport_cam.fov_y_deg()) * kPi / 360.0;
                            const double new_fov = 2.0 * std::atan(std::tan(half_rad) * k) * 180.0 / kPi;
                            viewport_cam.set_fov_y_deg(static_cast<float>(std::clamp(new_fov, 30.0, 148.0)));
                        }
                    }
                }
                mmep::render::RenderFrameParams frame_params{};
                frame_params.camera = &viewport_cam;
                frame_params.selection_min = sel_lo;
                frame_params.selection_max = sel_hi;
                frame_params.cursor_block = state.cursor_block;
                frame_params.show_grid = state.viewport_show_grid;
                frame_params.show_selection_box = state.viewport_show_selection_box;
                frame_params.show_selection_handles =
                    (state.active_workspace == mmep::desktop::StudioWorkspace::Editing &&
                     state.editor_tool == mmep::desktop::EditorTool::SelectBox);
                frame_params.highlighted_selection_face =
                    (state.dragging_selection_face >= 0)
                        ? state.dragging_selection_face
                        : state.hovered_selection_face;
                frame_params.show_cursor_box =
                    state.viewport_show_cursor_box &&
                    (state.active_workspace != mmep::desktop::StudioWorkspace::Overview);
                const float view_blocks = static_cast<float>(std::max(16, state.stream_radius_chunks * 16));
                const float alt_bonus = std::max(0.0f, static_cast<float>(viewport_cam.position().y) - 100.0f) * 1.8f;
                frame_params.fog_start = std::max(320.0f, view_blocks * 1.15f) + alt_bonus;
                frame_params.fog_end = std::max(1440.0f, view_blocks * 3.00f) + alt_bonus * 2.2f;
                frame_params.enable_fog = state.viewport_enable_fog;
                frame_params.use_mipmaps = state.settings.use_atlas_mipmaps;
                frame_params.enable_msaa = state.settings.enable_msaa_4x;
                frame_params.ghost_preview = state.ghost_preview;
                frame_params.world_border_overlay.show = state.show_world_border_overlay;
                frame_params.world_border_overlay.center_x = state.world_border.center_x;
                frame_params.world_border_overlay.center_z = state.world_border.center_z;
                frame_params.world_border_overlay.size = state.world_border.size;
                frame_params.world_border_overlay.min_y = static_cast<double>(state.world_bounds_min_y);
                frame_params.world_border_overlay.max_y = static_cast<double>(state.world_bounds_max_y);
                frame_params.show_player_markers = state.show_world_players;
                if (state.show_world_players && state.session != nullptr && !state.world_players.empty()) {
                    const std::string& active_dim = state.session->dimension().id;
                    frame_params.player_markers.reserve(state.world_players.size());
                    for (const auto& p : state.world_players) {
                        if (p.dimension == active_dim) {
                            frame_params.player_markers.push_back(
                                mmep::render::RenderFrameParams::PlayerMarkerOverlay{
                                    p.x, p.y, p.z, p.yaw_deg, p.pitch_deg, p.is_singleplayer});
                        }
                    }
                }
                frame_params.clear_color = {
                    ui_colors.bg_canvas.x,
                    ui_colors.bg_canvas.y,
                    ui_colors.bg_canvas.z,
                    1.0f,
                };
                frame_params.accent_color = {
                    ui_colors.accent.x,
                    ui_colors.accent.y,
                    ui_colors.accent.z,
                    1.0f,
                };
                voxel_renderer.render(cmd, frame_params);
            }

            // 2. Построение и отрисовка десктопного UI (включая ImDrawList::AddImage вьюпорта)
            ImGui_ImplSDLGPU3_PrepareDrawData(draw_data, cmd);

            SDL_GPUColorTargetInfo target_info{};
            target_info.texture = swapchain_tex;
            target_info.clear_color = SDL_FColor{0.086f, 0.094f, 0.110f, 1.0f}; // #16181C
            target_info.load_op = SDL_GPU_LOADOP_CLEAR;
            target_info.store_op = SDL_GPU_STOREOP_STORE;
            target_info.cycle = false;

            SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &target_info, 1, nullptr);
            if (pass == nullptr) {
                if (gpu_submit_fail_logs < 5) {
                    ++gpu_submit_fail_logs;
                    spdlog::error("SDL_BeginGPURenderPass returned null: {}", SDL_GetError());
                }
            } else {
                ImGui_ImplSDLGPU3_RenderDrawData(draw_data, cmd, pass);
                SDL_EndGPURenderPass(pass);
                rendered_main_pass = true;
            }
        }
        SDL_ClearError();
        const bool submitted = SDL_SubmitGPUCommandBuffer(cmd);
        if (!submitted) {
            if (gpu_submit_fail_logs < 5) {
                ++gpu_submit_fail_logs;
                const char* serr = SDL_GetError();
                spdlog::error(
                    "SDL_SubmitGPUCommandBuffer failed: {}",
                    (serr && serr[0]) ? serr : "(empty SDL_GetError — possible silent IDXGISwapChain::Present failure)");
                if (auto lg = spdlog::default_logger(); lg != nullptr) {
                    lg->flush();
                }
            }
        } else if (rendered_main_pass && !first_frame_logged) {
            first_frame_logged = true;
            int cur_w = 0, cur_h = 0, cur_px_w = 0, cur_px_h = 0;
            SDL_GetWindowSize(window, &cur_w, &cur_h);
            SDL_GetWindowSizeInPixels(window, &cur_px_w, &cur_px_h);
            const ImTextureID font_tex_id = io.Fonts ? io.Fonts->TexRef.GetTexID() : ImTextureID_Invalid;
            spdlog::info(
                "Frame #1 presented: driver={}, adapter=\"{}\", swapchain={}x{}, win_logical={}x{}, win_px={}x{}, display={:.0f}x{:.0f}, fb_scale={:.2f}x{:.2f}, cmd_lists={}, vtx={}, idx={}, font_tex={}",
                active_driver ? active_driver : "unknown",
                sdl_adapter_name.empty() ? "n/a" : sdl_adapter_name,
                swapchain_w,
                swapchain_h,
                cur_w,
                cur_h,
                cur_px_w,
                cur_px_h,
                draw_data->DisplaySize.x,
                draw_data->DisplaySize.y,
                draw_data->FramebufferScale.x,
                draw_data->FramebufferScale.y,
                draw_data->CmdListsCount,
                draw_data->TotalVtxCount,
                draw_data->TotalIdxCount,
                font_tex_id != ImTextureID_Invalid ? "ok" : "INVALID");
            if (auto lg = spdlog::default_logger(); lg != nullptr) {
                lg->flush();
            }
        }

        // Опциональный точный ограничитель FPS (не мешает VSync / FIFO)
        if (active_present_mode != SDL_GPU_PRESENTMODE_VSYNC &&
            state.settings.max_fps > 0 &&
            !state.hd_screenshot.exit_after_export) {
            const std::uint64_t target_ns =
                1'000'000'000ULL / static_cast<std::uint64_t>(std::clamp(state.settings.max_fps, 15, 360));
            const std::uint64_t elapsed_ns = SDL_GetTicksNS() - frame_start_ns;
            if (elapsed_ns < target_ns) {
                SDL_DelayPrecise(target_ns - elapsed_ns);
            }
        }

        if (active_frames_remaining > 0) {
            --active_frames_remaining;
        }
    }

    if (state.relative_mouse_active) {
        SDL_SetWindowRelativeMouseMode(window, false);
        state.relative_mouse_active = false;
    }

    state.flush_emergency_autosave_on_exit();
    if (auto lg = spdlog::default_logger(); lg != nullptr) {
        lg->flush();
    }

    SDL_WaitForGPUIdle(gpu_device);
    state.thumbnails.shutdown();
    voxel_renderer.shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui_ImplSDLGPU3_Shutdown();
    ImGui::DestroyContext();
    SDL_ReleaseWindowFromGPUDevice(gpu_device, window);
    SDL_DestroyGPUDevice(gpu_device);
    SDL_DestroyWindow(window);
    shutdown_logging_and_sdl();
    return 0;
    } catch (const std::exception& ex) {
        report_fatal_error(nullptr, "MMEP Unexpected Crash", std::string("Unhandled exception: ") + ex.what());
        shutdown_logging_and_sdl();
        return 1;
    } catch (...) {
        report_fatal_error(nullptr, "MMEP Unexpected Crash", "Unknown unhandled C++ exception.");
        shutdown_logging_and_sdl();
        return 1;
    }
}
