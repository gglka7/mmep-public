// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_state.hpp"
#include "ui_layout.hpp"
#include "ui_theme.hpp"

#include "mmep/io/path_utf8.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_gpu.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlgpu3.h>
#include <spdlog/spdlog.h>

#include <filesystem>
#include <string>
#include <string_view>

namespace {

struct LaunchOptions {
    const char* requested_driver = nullptr;
    mmep::desktop::GpuBackendPreference gpu_pref = mmep::desktop::GpuBackendPreference::Auto;
    std::filesystem::path world_dir;
    std::filesystem::path vanilla_jar;
    std::filesystem::path mods_dir;
    bool read_only = false;
};

LaunchOptions parse_launch_options(int argc, char** argv) {
    LaunchOptions opts{};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--backend=vulkan") {
            opts.requested_driver = "vulkan";
            opts.gpu_pref = mmep::desktop::GpuBackendPreference::Vulkan;
        } else if (arg == "--backend=d3d12" || arg == "--backend=direct3d12") {
            opts.requested_driver = "direct3d12";
            opts.gpu_pref = mmep::desktop::GpuBackendPreference::Direct3D12;
        } else if (arg == "--backend=auto") {
            opts.requested_driver = nullptr;
            opts.gpu_pref = mmep::desktop::GpuBackendPreference::Auto;
        } else if (arg == "--read-only") {
            opts.read_only = true;
        } else if (arg.starts_with("--world=")) {
            opts.world_dir = mmep::io::path_from_utf8(arg.substr(8));
        } else if (arg.starts_with("--vanilla-jar=")) {
            opts.vanilla_jar = mmep::io::path_from_utf8(arg.substr(14));
        } else if (arg.starts_with("--mods-dir=")) {
            opts.mods_dir = mmep::io::path_from_utf8(arg.substr(11));
        }
    }
    return opts;
}

} // namespace

int main(int argc, char** argv) {
    const LaunchOptions launch = parse_launch_options(argc, argv);

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        spdlog::error("SDL_Init failed: {}", SDL_GetError());
        return 1;
    }

    const float display_scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    const float ui_scale = (display_scale > 0.5f) ? display_scale : 1.0f;

    // Строго ASCII-дефис в заголовке, чтобы исключить X11 UTF-8 артефакты
    SDL_Window* window = SDL_CreateWindow(
        "MMEP - 3D World Editor & Exporter",
        static_cast<int>(1480.0f * ui_scale),
        static_cast<int>(920.0f * ui_scale),
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (window == nullptr) {
        spdlog::error("SDL_CreateWindow failed: {}", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_GPUDevice* gpu_device = SDL_CreateGPUDevice(
        SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL | SDL_GPU_SHADERFORMAT_MSL,
        false,
        launch.requested_driver);
    if (gpu_device == nullptr) {
        spdlog::error("SDL_CreateGPUDevice failed: {}", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    if (!SDL_ClaimWindowForGPUDevice(gpu_device, window)) {
        spdlog::error("SDL_ClaimWindowForGPUDevice failed: {}", SDL_GetError());
        SDL_DestroyGPUDevice(gpu_device);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    SDL_SetGPUSwapchainParameters(
        gpu_device,
        window,
        SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
        SDL_GPU_PRESENTMODE_VSYNC);

    const char* active_driver = SDL_GetGPUDeviceDriver(gpu_device);
    spdlog::info("SDL_GPU initialized using backend: {}", active_driver ? active_driver : "unknown");

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.IniFilename = nullptr; // Всегда чистая программная раскладка без мусорного imgui.ini в репо

    mmep::desktop::AppState state;
    state.active_gpu_driver = (active_driver != nullptr) ? active_driver : "unknown";
    state.gpu_pref = launch.gpu_pref;
    state.open_read_only = launch.read_only;

    mmep::desktop::init_desktop_style(ui_scale, state.accent);
    state.fonts = mmep::desktop::load_desktop_fonts(io, 15.0f);

    if (!launch.vanilla_jar.empty()) {
        state.set_vanilla_jar(launch.vanilla_jar);
    }
    if (!launch.mods_dir.empty()) {
        state.add_mods_from_directory(launch.mods_dir);
    }
    if (!launch.world_dir.empty()) {
        state.open_world(launch.world_dir);
    }

    ImGui_ImplSDL3_InitForSDLGPU(window);
    ImGui_ImplSDLGPU3_InitInfo gpu_init{};
    gpu_init.Device = gpu_device;
    gpu_init.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(gpu_device, window);
    gpu_init.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
    gpu_init.SwapchainComposition = SDL_GPU_SWAPCHAINCOMPOSITION_SDR;
    gpu_init.PresentMode = SDL_GPU_PRESENTMODE_VSYNC;
    ImGui_ImplSDLGPU3_Init(&gpu_init);

    bool running = true;
    int active_frames_remaining = 6; // Несколько кадров после каждого события, затем idle-сон

    while (running) {
        SDL_Event event;
        if (active_frames_remaining <= 0 && !state.is_job_running()) {
            if (SDL_WaitEventTimeout(&event, 100)) {
                ImGui_ImplSDL3_ProcessEvent(&event);
                if (event.type == SDL_EVENT_QUIT ||
                    (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                     event.window.windowID == SDL_GetWindowID(window))) {
                    running = false;
                }
                active_frames_remaining = 4;
            }
        }
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL3_ProcessEvent(&event);
            if (event.type == SDL_EVENT_QUIT ||
                (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                 event.window.windowID == SDL_GetWindowID(window))) {
                running = false;
            }
            active_frames_remaining = 4;
        }
        if (!running) {
            break;
        }

        mmep::desktop::process_pending_dialogs(state);
        state.poll_background_job();

        if ((SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) != 0) {
            SDL_Delay(20);
            continue;
        }

        ImGui_ImplSDLGPU3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();

        if (!mmep::desktop::draw_desktop_ui(window, state)) {
            running = false;
        }

        ImGui::Render();
        ImDrawData* draw_data = ImGui::GetDrawData();
        const bool is_minimized =
            (draw_data->DisplaySize.x <= 0.0f || draw_data->DisplaySize.y <= 0.0f);

        SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(gpu_device);
        SDL_GPUTexture* swapchain_tex = nullptr;
        if (SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, &swapchain_tex, nullptr, nullptr) &&
            swapchain_tex != nullptr && !is_minimized) {
            ImGui_ImplSDLGPU3_PrepareDrawData(draw_data, cmd);

            SDL_GPUColorTargetInfo target_info{};
            target_info.texture = swapchain_tex;
            target_info.clear_color = SDL_FColor{0.086f, 0.094f, 0.110f, 1.0f}; // #16181C
            target_info.load_op = SDL_GPU_LOADOP_CLEAR;
            target_info.store_op = SDL_GPU_STOREOP_STORE;

            SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &target_info, 1, nullptr);
            ImGui_ImplSDLGPU3_RenderDrawData(draw_data, cmd, pass);
            SDL_EndGPURenderPass(pass);
        }
        SDL_SubmitGPUCommandBuffer(cmd);

        if (active_frames_remaining > 0) {
            --active_frames_remaining;
        }
    }

    SDL_WaitForGPUIdle(gpu_device);
    ImGui_ImplSDL3_Shutdown();
    ImGui_ImplSDLGPU3_Shutdown();
    ImGui::DestroyContext();
    SDL_ReleaseWindowFromGPUDevice(gpu_device, window);
    SDL_DestroyGPUDevice(gpu_device);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
