// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "app_settings.hpp"

#include "mmep/io/atomic_file.hpp"
#include "mmep/io/path_utf8.hpp"

#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#else
#include <dlfcn.h>
#if defined(__has_include) && __has_include(<vulkan/vulkan.h>)
#define MMEP_HAS_VULKAN_HEADER 1
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>
#endif
#endif

namespace mmep::desktop {
namespace {

std::string read_env_str(const char* name) {
    return mmep::io::get_env_utf8(name);
}

} // namespace

const char* key_display_name(int imgui_key_code) noexcept {
    if (imgui_key_code <= static_cast<int>(ImGuiKey_None) ||
        imgui_key_code >= static_cast<int>(ImGuiKey_NamedKey_END)) {
        return "—";
    }
    const char* name = ImGui::GetKeyName(static_cast<ImGuiKey>(imgui_key_code));
    return (name != nullptr && name[0] != '\0') ? name : "?";
}

std::uint64_t query_total_system_ram_bytes() noexcept {
#ifdef _WIN32
    MEMORYSTATUSEX st{};
    st.dwLength = sizeof(st);
    if (GlobalMemoryStatusEx(&st)) {
        return static_cast<std::uint64_t>(st.ullTotalPhys);
    }
    return 8ULL * 1024ULL * 1024ULL * 1024ULL;
#elif defined(__APPLE__)
    std::uint64_t mem_bytes = 0;
    std::size_t len = sizeof(mem_bytes);
    if (::sysctlbyname("hw.memsize", &mem_bytes, &len, nullptr, 0) == 0 && mem_bytes > 0) {
        return mem_bytes;
    }
    return 8ULL * 1024ULL * 1024ULL * 1024ULL;
#else
    std::ifstream in("/proc/meminfo");
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("MemTotal:", 0) == 0) {
            std::istringstream iss(line.substr(9));
            std::uint64_t kb = 0;
            if (iss >> kb && kb > 0) {
                return kb * 1024ULL;
            }
        }
    }
    return 8ULL * 1024ULL * 1024ULL * 1024ULL;
#endif
}

namespace {

GpuHardwareInfo probe_gpu_hardware_once() noexcept {
    GpuHardwareInfo best{};
#ifdef _WIN32
    using PfnCreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
    HMODULE mod = LoadLibraryW(L"dxgi.dll");
    if (mod != nullptr) {
        auto create_fn = reinterpret_cast<PfnCreateDXGIFactory1>(
            GetProcAddress(mod, "CreateDXGIFactory1"));
        if (create_fn != nullptr) {
            IDXGIFactory1* factory = nullptr;
            if (SUCCEEDED(create_fn(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) &&
                factory != nullptr) {
                for (UINT i = 0;; ++i) {
                    IDXGIAdapter1* adapter = nullptr;
                    if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) {
                        break;
                    }
                    if (adapter != nullptr) {
                        DXGI_ADAPTER_DESC1 desc{};
                        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
                            const bool is_sw = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
                            const std::uint64_t vram = static_cast<std::uint64_t>(desc.DedicatedVideoMemory);
                            if (!is_sw && vram > best.dedicated_vram_bytes) {
                                best.dedicated_vram_bytes = vram;
                                best.detected = true;
                                char utf8[256] = {};
                                const int n = WideCharToMultiByte(
                                    CP_UTF8, 0, desc.Description, -1, utf8, static_cast<int>(sizeof(utf8)), nullptr, nullptr);
                                if (n > 1) {
                                    best.device_name.assign(utf8);
                                }
                            }
                        }
                        adapter->Release();
                    }
                }
                factory->Release();
            }
        }
        FreeLibrary(mod);
    }
#elif defined(__APPLE__)
    // Apple Silicon uses unified memory (Metal recommends ~65-75% of RAM as GPU working set)
    const std::uint64_t total_ram = query_total_system_ram_bytes();
    if (total_ram > 0) {
        best.dedicated_vram_bytes = (total_ram * 65ULL) / 100ULL;
        best.detected = true;
        char brand[256]{};
        std::size_t blen = sizeof(brand);
        if (::sysctlbyname("machdep.cpu.brand_string", brand, &blen, nullptr, 0) == 0 && brand[0] != '\0') {
            best.device_name = std::string(brand) + " (Metal)";
        } else {
            best.device_name = "Apple GPU (Metal)";
        }
    }
#else
#ifdef MMEP_HAS_VULKAN_HEADER
    void* vk_lib = ::dlopen("libvulkan.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (vk_lib != nullptr) {
        auto get_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(::dlsym(vk_lib, "vkGetInstanceProcAddr"));
        if (get_proc != nullptr) {
            auto fn_create = reinterpret_cast<PFN_vkCreateInstance>(get_proc(nullptr, "vkCreateInstance"));
            if (fn_create != nullptr) {
                VkApplicationInfo app{};
                app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
                app.pApplicationName = "MMEP";
                app.apiVersion = VK_API_VERSION_1_0;
                VkInstanceCreateInfo ci{};
                ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
                ci.pApplicationInfo = &app;
                VkInstance inst = VK_NULL_HANDLE;
                if (fn_create(&ci, nullptr, &inst) == VK_SUCCESS && inst != VK_NULL_HANDLE) {
                    auto fn_enum = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
                        get_proc(inst, "vkEnumeratePhysicalDevices"));
                    auto fn_props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
                        get_proc(inst, "vkGetPhysicalDeviceProperties"));
                    auto fn_mem = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
                        get_proc(inst, "vkGetPhysicalDeviceMemoryProperties"));
                    auto fn_destroy = reinterpret_cast<PFN_vkDestroyInstance>(
                        get_proc(inst, "vkDestroyInstance"));
                    if (fn_enum && fn_props && fn_mem) {
                        std::uint32_t dev_count = 0;
                        if (fn_enum(inst, &dev_count, nullptr) == VK_SUCCESS && dev_count > 0) {
                            std::vector<VkPhysicalDevice> devs(dev_count);
                            if (fn_enum(inst, &dev_count, devs.data()) == VK_SUCCESS) {
                                int best_rank = -1;
                                for (VkPhysicalDevice pd : devs) {
                                    VkPhysicalDeviceProperties props{};
                                    VkPhysicalDeviceMemoryProperties mem{};
                                    fn_props(pd, &props);
                                    fn_mem(pd, &mem);
                                    std::uint64_t sum_local_bytes = 0;
                                    std::uint64_t max_local_bytes = 0;
                                    for (std::uint32_t h = 0; h < mem.memoryHeapCount; ++h) {
                                        if ((mem.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
                                            const auto sz = static_cast<std::uint64_t>(mem.memoryHeaps[h].size);
                                            sum_local_bytes += sz;
                                            if (sz > max_local_bytes) {
                                                max_local_bytes = sz;
                                            }
                                        }
                                    }
                                    // NVIDIA exposes PCIe BAR1 (~246 MiB) as a separate DEVICE_LOCAL heap
                                    // aliasing the primary VRAM heap, whereas AMD without ReBAR splits VRAM
                                    // into (total - 256 MiB) + 256 MiB. Avoid double-counting BAR1 aliases.
                                    std::uint64_t local_bytes = sum_local_bytes;
                                    constexpr std::uint64_t k512MiB = 512ULL * 1024ULL * 1024ULL;
                                    const std::uint64_t remainder = sum_local_bytes - max_local_bytes;
                                    if (props.vendorID == 0x10DEu ||
                                        (max_local_bytes >= k512MiB &&
                                         (max_local_bytes % k512MiB) == 0 &&
                                         remainder > 0 && remainder < k512MiB)) {
                                        local_bytes = max_local_bytes;
                                    }
                                    int rank = 0;
                                    if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) rank = 3;
                                    else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) rank = 2;
                                    else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) rank = 1;
                                    else continue; // Skip CPU software rasterizer (lavapipe) if real GPU exists

                                    if (local_bytes > 0 &&
                                        (rank > best_rank ||
                                         (rank == best_rank && local_bytes > best.dedicated_vram_bytes))) {
                                        best_rank = rank;
                                        best.device_name = props.deviceName;
                                        best.dedicated_vram_bytes = local_bytes;
                                        best.detected = true;
                                    }
                                }
                            }
                        }
                    }
                    if (fn_destroy) {
                        fn_destroy(inst, nullptr);
                    }
                }
            }
        }
        ::dlclose(vk_lib);
    }
#endif
    // Fallback: Linux DRM sysfs (AMD / Intel / Nouveau)
    if (!best.detected) {
        std::error_code ec;
        const std::filesystem::path drm_dir("/sys/class/drm");
        if (std::filesystem::is_directory(drm_dir, ec) && !ec) {
            for (const auto& entry : std::filesystem::directory_iterator(drm_dir, ec)) {
                if (ec) break;
                const auto vram_file = entry.path() / "device" / "mem_info_vram_total";
                if (std::filesystem::is_regular_file(vram_file, ec) && !ec) {
                    std::ifstream vf(vram_file);
                    std::uint64_t bytes = 0;
                    if (vf >> bytes && bytes > best.dedicated_vram_bytes) {
                        best.dedicated_vram_bytes = bytes;
                        best.device_name = "GPU (DRM)";
                        best.detected = true;
                    }
                }
            }
        }
    }
#endif
    return best;
}

} // namespace

const GpuHardwareInfo& query_gpu_hardware_info() noexcept {
    static const GpuHardwareInfo info = probe_gpu_hardware_once();
    return info;
}

int compute_recommended_vram_budget_mb() noexcept {
    const auto& gpu = query_gpu_hardware_info();
    if (gpu.detected && gpu.dedicated_vram_bytes > 0) {
        const std::uint64_t total_mb = gpu.dedicated_vram_bytes / (1024ULL * 1024ULL);
        // Leave >=2.0 GiB (on >=6 GiB GPUs) / 40% headroom for OS compositor, swapchain,
        // 4K mipmapped atlas, MSAA targets, and transient transfer buffers so Vulkan/D3D12
        // never hit Out-of-device-local-memory before the streaming cap triggers.
        std::uint64_t target = (total_mb * 60ULL) / 100ULL;
        if (total_mb >= 6144ULL) {
            target = std::min<std::uint64_t>(target, total_mb - 2048ULL);
        }
        const std::uint64_t rounded = ((target + 128ULL) / 256ULL) * 256ULL;
        return static_cast<int>(std::clamp<std::uint64_t>(rounded, 512ULL, std::max<std::uint64_t>(512ULL, total_mb)));
    }
    return 2048;
}

int compute_recommended_ram_budget_mb() noexcept {
    const std::uint64_t total_mb = query_total_system_ram_bytes() / (1024ULL * 1024ULL);
    if (total_mb == 0) {
        return 4096;
    }
    const std::uint64_t target = (total_mb * 65ULL) / 100ULL;
    const std::uint64_t rounded = ((target + 128ULL) / 256ULL) * 256ULL;
    return static_cast<int>(std::max<std::uint64_t>(1024ULL, rounded));
}

std::filesystem::path resolve_settings_file_path() {
    if (const std::string custom = read_env_str("MMEP_SETTINGS_FILE"); !custom.empty()) {
        return mmep::io::path_from_utf8(custom);
    }
    if (const char* base = SDL_GetBasePath(); base != nullptr && base[0] != '\0') {
        std::error_code ec;
        const std::filesystem::path exe_dir = mmep::io::path_from_utf8(base);
        if (std::filesystem::exists(exe_dir / "portable.mode", ec)) {
            return exe_dir / "settings.json";
        }
    }
#ifdef _WIN32
    if (const std::string appdata = read_env_str("APPDATA"); !appdata.empty()) {
        return mmep::io::path_from_utf8(appdata) / "mmep" / "settings.json";
    }
#elif defined(__APPLE__)
    if (const std::string home = read_env_str("HOME"); !home.empty()) {
        return mmep::io::path_from_utf8(home) / "Library" / "Application Support" / "MMEP" / "settings.json";
    }
#else
    if (const std::string xdg = read_env_str("XDG_CONFIG_HOME"); !xdg.empty()) {
        return mmep::io::path_from_utf8(xdg) / "mmep" / "settings.json";
    }
    if (const std::string home = read_env_str("HOME"); !home.empty()) {
        return mmep::io::path_from_utf8(home) / ".config" / "mmep" / "settings.json";
    }
#endif
    return std::filesystem::temp_directory_path() / "mmep-settings.json";
}

UserSettings load_user_settings() {
    return load_user_settings_from_path(resolve_settings_file_path(), nullptr);
}

UserSettings load_user_settings_from_path(const std::filesystem::path& path, bool* loaded_ok) {
    UserSettings s{};
    if (loaded_ok != nullptr) {
        *loaded_ok = false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return s;
    }

    try {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            return s;
        }
        nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
        if (!j.is_object()) {
            // Preserve the corrupt settings file as a backup instead of silently overwriting it on next save!
            in.close();
            std::filesystem::path bak = path;
            bak += ".corrupt.bak";
            std::error_code bec;
            std::filesystem::copy_file(path, bak, std::filesystem::copy_options::overwrite_existing, bec);
            return s;
        }
        const int format_version = j.value("format_version", 1);

        if (j.contains("theme") && j["theme"].is_number_integer()) {
            s.theme = static_cast<ThemePreset>(std::clamp(j["theme"].get<int>(), 0, 7));
        }
        if (j.contains("accent") && j["accent"].is_number_integer()) {
            s.accent = static_cast<AccentPreset>(std::clamp(j["accent"].get<int>(), 0, 5));
        }
        if (j.contains("ui_rounding") && j["ui_rounding"].is_number()) {
            s.ui_rounding = std::clamp(j["ui_rounding"].get<float>(), 0.0f, 8.0f);
        }
        if (j.contains("show_viewport_hud") && j["show_viewport_hud"].is_boolean()) {
            s.show_viewport_hud = j["show_viewport_hud"].get<bool>();
        }

        if (j.contains("default_camera_speed") && j["default_camera_speed"].is_number()) {
            s.default_camera_speed = std::clamp(j["default_camera_speed"].get<float>(), 0.5f, 50000.0f);
        }
        if (j.contains("camera_speed_min") && j["camera_speed_min"].is_number()) {
            s.camera_speed_min = std::clamp(j["camera_speed_min"].get<float>(), 0.5f, 50.0f);
        }
        if (j.contains("camera_speed_max") && j["camera_speed_max"].is_number()) {
            s.camera_speed_max = std::clamp(j["camera_speed_max"].get<float>(), 50.0f, 50000.0f);
        }
        if (j.contains("camera_sprint_multiplier") && j["camera_sprint_multiplier"].is_number()) {
            s.camera_sprint_multiplier = std::clamp(j["camera_sprint_multiplier"].get<float>(), 1.5f, 20.0f);
        }
        if (j.contains("camera_slow_multiplier") && j["camera_slow_multiplier"].is_number()) {
            s.camera_slow_multiplier = std::clamp(j["camera_slow_multiplier"].get<float>(), 0.05f, 0.8f);
        }
        if (j.contains("mouse_sensitivity") && j["mouse_sensitivity"].is_number()) {
            s.mouse_sensitivity = std::clamp(j["mouse_sensitivity"].get<float>(), 0.05f, 1.0f);
        }
        if (j.contains("invert_mouse_y") && j["invert_mouse_y"].is_boolean()) {
            s.invert_mouse_y = j["invert_mouse_y"].get<bool>();
        }
        if (j.contains("swap_qe_vertical") && j["swap_qe_vertical"].is_boolean()) {
            s.swap_qe_vertical = j["swap_qe_vertical"].get<bool>();
        }
        if (j.contains("walk_speed") && j["walk_speed"].is_number()) {
            s.walk_speed = std::clamp(j["walk_speed"].get<float>(), 2.0f, 30.0f);
        }
        if (j.contains("walk_through_doors") && j["walk_through_doors"].is_boolean()) {
            s.walk_through_doors = j["walk_through_doors"].get<bool>();
        }

        if (j.contains("default_stream_radius") && j["default_stream_radius"].is_number_integer()) {
            s.default_stream_radius = std::clamp(j["default_stream_radius"].get<int>(), 4, 128);
        }
        if (j.contains("auto_gpu_vram") && j["auto_gpu_vram"].is_boolean()) {
            s.auto_gpu_vram = j["auto_gpu_vram"].get<bool>();
        }
        if (j.contains("max_gpu_vram_mb") && j["max_gpu_vram_mb"].is_number_integer()) {
            s.max_gpu_vram_mb = std::clamp(j["max_gpu_vram_mb"].get<int>(), 128, 131072);
        }
        if (j.contains("enable_ram_mesh_cache") && j["enable_ram_mesh_cache"].is_boolean()) {
            s.enable_ram_mesh_cache = j["enable_ram_mesh_cache"].get<bool>();
        }
        if (j.contains("ram_mesh_cache_mb") && j["ram_mesh_cache_mb"].is_number_integer()) {
            s.ram_mesh_cache_mb = std::clamp(j["ram_mesh_cache_mb"].get<int>(), 256, 32768);
        }
        if (j.contains("auto_ram_budget") && j["auto_ram_budget"].is_boolean()) {
            s.auto_ram_budget = j["auto_ram_budget"].get<bool>();
        }
        if (j.contains("ram_budget_mb") && j["ram_budget_mb"].is_number_integer()) {
            s.ram_budget_mb = std::clamp(j["ram_budget_mb"].get<int>(), 0, 524288);
        }
        if (j.contains("world_cache_mb") && j["world_cache_mb"].is_number_integer()) {
            s.world_cache_mb = std::clamp(j["world_cache_mb"].get<int>(), 128, 262144);
        }
        if (j.contains("undo_budget_mb") && j["undo_budget_mb"].is_number_integer()) {
            s.undo_budget_mb = std::clamp(j["undo_budget_mb"].get<int>(), 0, 131072);
        }
        if (j.contains("worker_threads") && j["worker_threads"].is_number_integer()) {
            s.worker_threads = std::clamp(j["worker_threads"].get<int>(), 0, 128);
        }
        if (j.contains("ram_budget_percent") && j["ram_budget_percent"].is_number_integer()) {
            s.ram_budget_percent = std::clamp(j["ram_budget_percent"].get<int>(), 10, 100);
        }
        if (!s.auto_ram_budget && s.ram_budget_mb <= 0 &&
            j.contains("ram_budget_percent") && j["ram_budget_percent"].is_number_integer()) {
            const std::uint64_t total_mb = query_total_system_ram_bytes() / (1024ULL * 1024ULL);
            if (total_mb > 0) {
                s.ram_budget_mb = static_cast<int>(
                    std::max<std::uint64_t>(512ULL, (total_mb * static_cast<std::uint64_t>(s.ram_budget_percent)) / 100ULL));
            }
        }
        if (j.contains("auto_surface_threshold_chunks") && j["auto_surface_threshold_chunks"].is_number_integer()) {
            s.auto_surface_threshold_chunks = std::clamp(j["auto_surface_threshold_chunks"].get<int>(), 0, 16384);
        }
        if (j.contains("auto_cull_caves") && j["auto_cull_caves"].is_boolean()) {
            s.auto_cull_caves = j["auto_cull_caves"].get<bool>();
        }
        if (j.contains("colorize_without_client_jar") && j["colorize_without_client_jar"].is_boolean()) {
            s.colorize_without_client_jar = j["colorize_without_client_jar"].get<bool>();
        }
        if (j.contains("enable_fog") && j["enable_fog"].is_boolean()) {
            s.enable_fog = j["enable_fog"].get<bool>();
        }
        if (j.contains("use_atlas_mipmaps") && j["use_atlas_mipmaps"].is_boolean()) {
            s.use_atlas_mipmaps = j["use_atlas_mipmaps"].get<bool>();
        }
        if (j.contains("enable_msaa_4x") && j["enable_msaa_4x"].is_boolean()) {
            s.enable_msaa_4x = j["enable_msaa_4x"].get<bool>();
        }
        if (j.contains("enable_distant_lod") && j["enable_distant_lod"].is_boolean()) {
            s.enable_distant_lod = j["enable_distant_lod"].get<bool>();
        }
        if (j.contains("lod_distance_chunks") && j["lod_distance_chunks"].is_number_integer()) {
            s.lod_distance_chunks = std::clamp(j["lod_distance_chunks"].get<int>(), 8, 64);
        }
        if (j.contains("raycast_select_fluids") && j["raycast_select_fluids"].is_boolean()) {
            s.raycast_select_fluids = j["raycast_select_fluids"].get<bool>();
        }
        if (j.contains("show_barrier_blocks") && j["show_barrier_blocks"].is_boolean()) {
            s.show_barrier_blocks = j["show_barrier_blocks"].get<bool>();
        }
        if (j.contains("infinite_mouse_drag") && j["infinite_mouse_drag"].is_boolean()) {
            s.infinite_mouse_drag = j["infinite_mouse_drag"].get<bool>();
        }
        if (j.contains("vsync_mode") && j["vsync_mode"].is_number_integer()) {
            s.vsync_mode = std::clamp(j["vsync_mode"].get<int>(), 0, 2);
        }
        if (j.contains("max_fps") && j["max_fps"].is_number_integer()) {
            s.max_fps = std::clamp(j["max_fps"].get<int>(), 0, 360);
        }
        if (j.contains("auto_load_view_on_open") && j["auto_load_view_on_open"].is_boolean()) {
            s.auto_load_view_on_open = j["auto_load_view_on_open"].get<bool>();
        }

        if (j.contains("safe_world_copy_mode") && j["safe_world_copy_mode"].is_boolean()) {
            s.safe_world_copy_mode = j["safe_world_copy_mode"].get<bool>();
        }
        if (j.contains("world_copy_zero_write") && j["world_copy_zero_write"].is_boolean()) {
            s.world_copy_zero_write = j["world_copy_zero_write"].get<bool>();
        }
        if (j.contains("incremental_autosave") && j["incremental_autosave"].is_boolean()) {
            s.incremental_autosave = j["incremental_autosave"].get<bool>();
        }
        if (j.contains("reuse_existing_region_backup") && j["reuse_existing_region_backup"].is_boolean()) {
            s.reuse_existing_region_backup = j["reuse_existing_region_backup"].get<bool>();
        }
        if (j.contains("show_ssd_write_indicator") && j["show_ssd_write_indicator"].is_boolean()) {
            s.show_ssd_write_indicator = j["show_ssd_write_indicator"].get<bool>();
        }
        if (j.contains("verbose_debug_logs") && j["verbose_debug_logs"].is_boolean()) {
            s.verbose_debug_logs = j["verbose_debug_logs"].get<bool>();
        }
        if (j.contains("autosave_enabled") && j["autosave_enabled"].is_boolean()) {
            s.autosave_enabled = j["autosave_enabled"].get<bool>();
        }
        if (j.contains("autosave_interval_min") && j["autosave_interval_min"].is_number_integer()) {
            s.autosave_interval_min = std::clamp(j["autosave_interval_min"].get<int>(), 1, 60);
        }
        if (j.contains("autosave_max_versions") && j["autosave_max_versions"].is_number_integer()) {
            s.autosave_max_versions = std::clamp(j["autosave_max_versions"].get<int>(), 1, 20);
        }
        if (j.contains("autosave_write_directly") && j["autosave_write_directly"].is_boolean()) {
            s.autosave_write_directly = j["autosave_write_directly"].get<bool>();
        }
        if (j.contains("autosave_custom_dir") && j["autosave_custom_dir"].is_string()) {
            s.autosave_custom_dir = j["autosave_custom_dir"].get<std::string>();
        }
        if (j.contains("default_vanilla_client_jar") && j["default_vanilla_client_jar"].is_string()) {
            s.default_vanilla_client_jar = j["default_vanilla_client_jar"].get<std::string>();
        }
        if (j.contains("use_programmer_art") && j["use_programmer_art"].is_boolean()) {
            s.use_programmer_art = j["use_programmer_art"].get<bool>();
        }
        if (j.contains("programmer_art_path") && j["programmer_art_path"].is_string()) {
            s.programmer_art_path = j["programmer_art_path"].get<std::string>();
        }
        if (j.contains("remember_mods_on_startup") && j["remember_mods_on_startup"].is_boolean()) {
            s.remember_mods_on_startup = j["remember_mods_on_startup"].get<bool>();
        }
        if (j.contains("auto_mount_instance_mods") && j["auto_mount_instance_mods"].is_boolean()) {
            s.auto_mount_instance_mods = j["auto_mount_instance_mods"].get<bool>();
        }
        if (j.contains("auto_lookup_online_player_names") && j["auto_lookup_online_player_names"].is_boolean()) {
            s.auto_lookup_online_player_names = j["auto_lookup_online_player_names"].get<bool>();
        }
        if (j.contains("prefer_legacy_jar_for_old_worlds") && j["prefer_legacy_jar_for_old_worlds"].is_boolean()) {
            s.prefer_legacy_jar_for_old_worlds = j["prefer_legacy_jar_for_old_worlds"].get<bool>();
        }
        if (j.contains("prompt_open_options_on_world_click") && j["prompt_open_options_on_world_click"].is_boolean()) {
            s.prompt_open_options_on_world_click = j["prompt_open_options_on_world_click"].get<bool>();
        }
        if (j.contains("custom_launcher_dirs") && j["custom_launcher_dirs"].is_array()) {
            for (const auto& item : j["custom_launcher_dirs"]) {
                if (item.is_string()) {
                    const std::string p = item.get<std::string>();
                    if (!p.empty()) s.custom_launcher_dirs.push_back(p);
                }
                if (s.custom_launcher_dirs.size() >= 32) break;
            }
        }
        if (j.contains("world_asset_bindings") && j["world_asset_bindings"].is_array()) {
            for (const auto& item : j["world_asset_bindings"]) {
                if (!item.is_object() || !item.contains("world_path") || !item["world_path"].is_string()) {
                    continue;
                }
                WorldAssetBinding b{};
                b.world_path = item["world_path"].get<std::string>();
                b.client_jar = item.value("client_jar", std::string{});
                b.has_programmer_art_override = item.value("has_programmer_art_override", false);
                b.use_programmer_art = item.value("use_programmer_art", false);
                b.isolate_global_assets = item.value("isolate_global_assets", false);
                b.open_mode_override = std::clamp(item.value("open_mode_override", 0), 0, 3);
                auto read_list = [&](const char* k, std::vector<SavedSourceEntry>& dst, std::size_t max_n) {
                    if (!item.contains(k) || !item[k].is_array()) return;
                    for (const auto& se : item[k]) {
                        if (!se.is_object() || !se.contains("path") || !se["path"].is_string()) continue;
                        SavedSourceEntry e{};
                        e.path = se["path"].get<std::string>();
                        e.enabled = se.value("enabled", true);
                        if (!e.path.empty()) dst.push_back(std::move(e));
                        if (dst.size() >= max_n) break;
                    }
                };
                read_list("mods", b.mods, 512);
                read_list("resource_packs", b.resource_packs, 128);
                if (item.contains("camera_bookmarks") && item["camera_bookmarks"].is_array()) {
                    for (const auto& bm : item["camera_bookmarks"]) {
                        if (!bm.is_object()) continue;
                        WorldCameraBookmark cm{};
                        cm.name = bm.value("name", std::string{});
                        cm.dimension_id = bm.value("dimension_id", std::string{"minecraft:overworld"});
                        cm.x = bm.value("x", 0.0);
                        cm.y = bm.value("y", 64.0);
                        cm.z = bm.value("z", 0.0);
                        cm.yaw_deg = bm.value("yaw_deg", -135.0);
                        cm.pitch_deg = bm.value("pitch_deg", -35.264);
                        cm.viewport_mode = std::clamp(bm.value("viewport_mode", 1), 0, 3);
                        if (!cm.name.empty()) {
                            b.camera_bookmarks.push_back(std::move(cm));
                        }
                        if (b.camera_bookmarks.size() >= 32) break;
                    }
                }
                if (!b.world_path.empty()) {
                    s.world_asset_bindings.push_back(std::move(b));
                }
                if (s.world_asset_bindings.size() >= 256) break;
            }
        }
        if (j.contains("keybindings") && j["keybindings"].is_object()) {
            const auto& kb = j["keybindings"];
            auto read_key = [&](const char* k, int& dst) {
                if (kb.contains(k) && kb[k].is_number_integer()) {
                    const int v = kb[k].get<int>();
                    if (v == static_cast<int>(ImGuiKey_None) ||
                        (v >= static_cast<int>(ImGuiKey_NamedKey_BEGIN) &&
                         v < static_cast<int>(ImGuiKey_NamedKey_END))) {
                        dst = v;
                    }
                }
            };
            read_key("fly_up", s.keys.fly_up);
            read_key("fly_down", s.keys.fly_down);
            read_key("toggle_walk_physics", s.keys.toggle_walk_physics);
            read_key("focus_selection", s.keys.focus_selection);
            read_key("cycle_viewport_mode", s.keys.cycle_viewport_mode);
            read_key("tool_select", s.keys.tool_select);
            read_key("tool_eyedropper", s.keys.tool_eyedropper);
            read_key("brush_smaller", s.keys.brush_smaller);
            read_key("brush_larger", s.keys.brush_larger);
            read_key("open_command_bar", s.keys.open_command_bar);
            read_key("toggle_hd_frame", s.keys.toggle_hd_frame);
            read_key("delete_selection", s.keys.delete_selection);
            // Миграция format_version 1 -> 2: клавиша фокуса перенесена с F на Z
            if (format_version < 2 && s.keys.focus_selection == static_cast<int>(ImGuiKey_F)) {
                s.keys.focus_selection = static_cast<int>(ImGuiKey_Z);
            }
        }

        if (j.contains("recent_worlds") && j["recent_worlds"].is_array()) {
            for (const auto& item : j["recent_worlds"]) {
                if (!item.is_object() || !item.contains("path") || !item["path"].is_string()) {
                    continue;
                }
                RecentWorldEntry e{};
                e.path = item["path"].get<std::string>();
                e.name = item.value("name", std::string{});
                e.last_opened_unix = item.value("last_opened_unix", std::int64_t{0});
                if (!e.path.empty()) {
                    s.recent_worlds.push_back(std::move(e));
                }
                if (s.recent_worlds.size() >= 12) {
                    break;
                }
            }
        }

        auto load_sources = [&](const char* key, std::vector<SavedSourceEntry>& dst, std::size_t max_count) {
            if (!j.contains(key) || !j[key].is_array()) {
                return;
            }
            for (const auto& item : j[key]) {
                if (!item.is_object() || !item.contains("path") || !item["path"].is_string()) {
                    continue;
                }
                SavedSourceEntry entry{};
                entry.path = item["path"].get<std::string>();
                entry.enabled = item.value("enabled", true);
                if (!entry.path.empty()) {
                    dst.push_back(std::move(entry));
                }
                if (dst.size() >= max_count) {
                    break;
                }
            }
        };
        load_sources("saved_mods", s.saved_mods, 512);
        load_sources("saved_resource_packs", s.saved_resource_packs, 128);
        if (j.contains("disabled_lua_plugins") && j["disabled_lua_plugins"].is_array()) {
            for (const auto& item : j["disabled_lua_plugins"]) {
                if (item.is_string()) {
                    const std::string pid = item.get<std::string>();
                    if (!pid.empty()) {
                        s.disabled_lua_plugins.push_back(pid);
                    }
                }
                if (s.disabled_lua_plugins.size() >= 256) break;
            }
        }
        if (loaded_ok != nullptr) {
            *loaded_ok = true;
        }
    } catch (...) {
        spdlog::warn("Failed reading settings file {}, backing up and using defaults", mmep::io::path_to_utf8(path));
        std::filesystem::path bak = path;
        bak += ".corrupt.bak";
        std::error_code bec;
        std::filesystem::copy_file(path, bak, std::filesystem::copy_options::overwrite_existing, bec);
        s = UserSettings{};
    }

    return s;
}

bool save_user_settings(const UserSettings& s) {
    return save_user_settings_to_path(s, resolve_settings_file_path());
}

bool save_user_settings_to_path(const UserSettings& s, const std::filesystem::path& path) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    nlohmann::json j = nlohmann::json::object();
    j["format_version"] = 2;
    j["theme"] = static_cast<int>(s.theme);
    j["accent"] = static_cast<int>(s.accent);
    j["ui_rounding"] = s.ui_rounding;
    j["show_viewport_hud"] = s.show_viewport_hud;

    j["default_camera_speed"] = s.default_camera_speed;
    j["camera_speed_min"] = s.camera_speed_min;
    j["camera_speed_max"] = s.camera_speed_max;
    j["camera_sprint_multiplier"] = s.camera_sprint_multiplier;
    j["camera_slow_multiplier"] = s.camera_slow_multiplier;
    j["mouse_sensitivity"] = s.mouse_sensitivity;
    j["invert_mouse_y"] = s.invert_mouse_y;
    j["swap_qe_vertical"] = s.swap_qe_vertical;
    j["infinite_mouse_drag"] = s.infinite_mouse_drag;
    j["walk_speed"] = s.walk_speed;
    j["walk_through_doors"] = s.walk_through_doors;

    j["vsync_mode"] = s.vsync_mode;
    j["max_fps"] = s.max_fps;
    j["auto_load_view_on_open"] = s.auto_load_view_on_open;
    j["default_stream_radius"] = s.default_stream_radius;
    j["auto_gpu_vram"] = s.auto_gpu_vram;
    j["max_gpu_vram_mb"] = s.max_gpu_vram_mb;
    j["enable_ram_mesh_cache"] = s.enable_ram_mesh_cache;
    j["ram_mesh_cache_mb"] = s.ram_mesh_cache_mb;
    j["auto_ram_budget"] = s.auto_ram_budget;
    j["ram_budget_mb"] = s.ram_budget_mb;
    j["world_cache_mb"] = s.world_cache_mb;
    j["undo_budget_mb"] = s.undo_budget_mb;
    j["worker_threads"] = s.worker_threads;
    j["ram_budget_percent"] = s.ram_budget_percent;
    j["auto_surface_threshold_chunks"] = s.auto_surface_threshold_chunks;
    j["auto_cull_caves"] = s.auto_cull_caves;
    j["colorize_without_client_jar"] = s.colorize_without_client_jar;
    j["enable_fog"] = s.enable_fog;
    j["use_atlas_mipmaps"] = s.use_atlas_mipmaps;
    j["enable_msaa_4x"] = s.enable_msaa_4x;
    j["enable_distant_lod"] = s.enable_distant_lod;
    j["lod_distance_chunks"] = s.lod_distance_chunks;
    j["raycast_select_fluids"] = s.raycast_select_fluids;
    j["show_barrier_blocks"] = s.show_barrier_blocks;

    j["safe_world_copy_mode"] = s.safe_world_copy_mode;
    j["world_copy_zero_write"] = s.world_copy_zero_write;
    j["incremental_autosave"] = s.incremental_autosave;
    j["reuse_existing_region_backup"] = s.reuse_existing_region_backup;
    j["show_ssd_write_indicator"] = s.show_ssd_write_indicator;
    j["verbose_debug_logs"] = s.verbose_debug_logs;
    j["autosave_enabled"] = s.autosave_enabled;
    j["autosave_interval_min"] = s.autosave_interval_min;
    j["autosave_max_versions"] = s.autosave_max_versions;
    j["autosave_write_directly"] = s.autosave_write_directly;
    j["autosave_custom_dir"] = s.autosave_custom_dir;
    j["default_vanilla_client_jar"] = s.default_vanilla_client_jar;
    j["use_programmer_art"] = s.use_programmer_art;
    j["programmer_art_path"] = s.programmer_art_path;
    j["remember_mods_on_startup"] = s.remember_mods_on_startup;
    j["auto_mount_instance_mods"] = s.auto_mount_instance_mods;
    j["auto_lookup_online_player_names"] = s.auto_lookup_online_player_names;
    j["prefer_legacy_jar_for_old_worlds"] = s.prefer_legacy_jar_for_old_worlds;
    j["prompt_open_options_on_world_click"] = s.prompt_open_options_on_world_click;
    j["custom_launcher_dirs"] = s.custom_launcher_dirs;
    nlohmann::json bindings_arr = nlohmann::json::array();
    for (const auto& b : s.world_asset_bindings) {
        nlohmann::json bj = {
            {"world_path", b.world_path},
            {"client_jar", b.client_jar},
            {"has_programmer_art_override", b.has_programmer_art_override},
            {"use_programmer_art", b.use_programmer_art},
            {"isolate_global_assets", b.isolate_global_assets},
            {"open_mode_override", b.open_mode_override},
        };
        nlohmann::json bm = nlohmann::json::array();
        for (const auto& m : b.mods) {
            bm.push_back({{"path", m.path}, {"enabled", m.enabled}});
        }
        nlohmann::json br = nlohmann::json::array();
        for (const auto& r : b.resource_packs) {
            br.push_back({{"path", r.path}, {"enabled", r.enabled}});
        }
        bj["mods"] = std::move(bm);
        bj["resource_packs"] = std::move(br);
        nlohmann::json bms = nlohmann::json::array();
        for (const auto& cm : b.camera_bookmarks) {
            bms.push_back({
                {"name", cm.name},
                {"dimension_id", cm.dimension_id},
                {"x", cm.x},
                {"y", cm.y},
                {"z", cm.z},
                {"yaw_deg", cm.yaw_deg},
                {"pitch_deg", cm.pitch_deg},
                {"viewport_mode", cm.viewport_mode},
            });
        }
        bj["camera_bookmarks"] = std::move(bms);
        bindings_arr.push_back(std::move(bj));
    }
    j["world_asset_bindings"] = std::move(bindings_arr);

    j["keybindings"] = {
        {"fly_up", s.keys.fly_up},
        {"fly_down", s.keys.fly_down},
        {"toggle_walk_physics", s.keys.toggle_walk_physics},
        {"focus_selection", s.keys.focus_selection},
        {"cycle_viewport_mode", s.keys.cycle_viewport_mode},
        {"tool_select", s.keys.tool_select},
        {"tool_eyedropper", s.keys.tool_eyedropper},
        {"brush_smaller", s.keys.brush_smaller},
        {"brush_larger", s.keys.brush_larger},
        {"open_command_bar", s.keys.open_command_bar},
        {"toggle_hd_frame", s.keys.toggle_hd_frame},
        {"delete_selection", s.keys.delete_selection},
    };

    nlohmann::json recents = nlohmann::json::array();
    for (const auto& r : s.recent_worlds) {
        recents.push_back({
            {"name", r.name},
            {"path", r.path},
            {"last_opened_unix", r.last_opened_unix},
        });
    }
    j["recent_worlds"] = std::move(recents);

    auto encode_sources = [](const std::vector<SavedSourceEntry>& src) {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& e : src) {
            arr.push_back({
                {"path", e.path},
                {"enabled", e.enabled},
            });
        }
        return arr;
    };
    j["saved_mods"] = encode_sources(s.saved_mods);
    j["saved_resource_packs"] = encode_sources(s.saved_resource_packs);
    j["disabled_lua_plugins"] = s.disabled_lua_plugins;

    const std::string dumped = j.dump(2);
    const std::span<const std::uint8_t> raw(
        reinterpret_cast<const std::uint8_t*>(dumped.data()), dumped.size());
    return mmep::io::write_file_atomic_durable(path, raw).ok();
}

void record_recent_world(UserSettings& settings, const std::filesystem::path& world_dir) {
    std::error_code ec;
    const auto norm = std::filesystem::weakly_canonical(world_dir, ec);
    const std::string utf8 = mmep::io::path_to_utf8(ec ? world_dir : norm);
    if (utf8.empty()) {
        return;
    }
    std::string name = mmep::io::path_to_utf8(world_dir.filename());
    if (name.empty()) {
        name = utf8;
    }
    const std::int64_t now_unix = static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());

    settings.recent_worlds.erase(
        std::remove_if(
            settings.recent_worlds.begin(),
            settings.recent_worlds.end(),
            [&](const RecentWorldEntry& e) { return e.path == utf8; }),
        settings.recent_worlds.end());

    settings.recent_worlds.insert(
        settings.recent_worlds.begin(),
        RecentWorldEntry{std::move(name), utf8, now_unix});
    if (settings.recent_worlds.size() > 12) {
        settings.recent_worlds.resize(12);
    }
    (void)save_user_settings(settings);
}

std::string format_client_jar_label(const std::filesystem::path& jar_path) {
    if (jar_path.empty()) {
        return "(не выбран)";
    }
    const std::string fname = mmep::io::path_to_utf8(jar_path.filename());
    if (fname == "client.jar") {
        const std::string parent = mmep::io::path_to_utf8(jar_path.parent_path().filename());
        if (!parent.empty() && parent != "versions" && parent != "minecraft") {
            return parent + " (client.jar)";
        }
    }
    return fname;
}

bool is_mmep_cached_client_jar(const std::filesystem::path& jar_path) {
    const std::string p = mmep::io::path_to_utf8(jar_path);
    return p.find("/mmep/mc-data/versions/") != std::string::npos ||
           p.find("\\mmep\\mc-data\\versions\\") != std::string::npos;
}

std::vector<std::filesystem::path> discover_local_client_jars(
    const std::vector<std::string>& extra_launcher_dirs) {
    std::vector<std::filesystem::path> roots;
    auto push_launcher_jar_roots = [&](const std::filesystem::path& base) {
        roots.push_back(base / "versions");
        roots.push_back(base / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(base / "meta" / "versions");
        roots.push_back(base / "Install" / "versions");
    };
#ifdef _WIN32
    if (const std::string localapp = read_env_str("LOCALAPPDATA"); !localapp.empty()) {
        const auto la = mmep::io::path_from_utf8(localapp);
        roots.push_back(la / "mmep" / "mc-data" / "versions");
        push_launcher_jar_roots(la / "FTBA" / "bin");
        push_launcher_jar_roots(la / "xmcl");
    }
    if (const std::string appdata = read_env_str("APPDATA"); !appdata.empty()) {
        const auto ad = mmep::io::path_from_utf8(appdata);
        roots.push_back(ad / ".minecraft" / "versions");
        roots.push_back(ad / ".tlauncher" / "legacy" / "Minecraft" / "game" / "versions");
        roots.push_back(ad / "PrismLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(ad / "PolyMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(ad / "PollyMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(ad / "ElyPrismLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(ad / "FjordLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(ad / "MultiMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(ad / "UltimMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(ad / "ModrinthApp" / "meta" / "versions");
        roots.push_back(ad / "com.modrinth.theseus" / "meta" / "versions");
        roots.push_back(ad / "ATLauncher" / "configs" / "versions");
        roots.push_back(ad / "gdlauncher_carbon" / "data" / "datastore" / "minecraft" / "versions");
        roots.push_back(ad / "xmcl" / "versions");
    }
    if (const std::string up = read_env_str("USERPROFILE"); !up.empty()) {
        const auto u = mmep::io::path_from_utf8(up);
        roots.push_back(u / "curseforge" / "minecraft" / "Install" / "versions");
        roots.push_back(u / ".ftba" / "bin" / "versions");
    }
#elif defined(__APPLE__)
    if (const std::string home = read_env_str("HOME"); !home.empty()) {
        const auto h = mmep::io::path_from_utf8(home);
        const auto app_sup = h / "Library" / "Application Support";
        roots.push_back(app_sup / "mmep" / "mc-data" / "versions");
        roots.push_back(app_sup / "minecraft" / "versions");
        roots.push_back(app_sup / "PrismLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(app_sup / "PolyMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(app_sup / "PollyMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(app_sup / "ElyPrismLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(app_sup / "FjordLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(app_sup / "MultiMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(app_sup / "ModrinthApp" / "meta" / "versions");
        roots.push_back(app_sup / "com.modrinth.theseus" / "meta" / "versions");
        roots.push_back(app_sup / "ATLauncher" / "configs" / "versions");
        roots.push_back(app_sup / "xmcl" / "versions");
        roots.push_back(h / "Documents" / "curseforge" / "minecraft" / "Install" / "versions");
    }
#else
    if (const std::string xdg_data = read_env_str("XDG_DATA_HOME"); !xdg_data.empty()) {
        const auto xd = mmep::io::path_from_utf8(xdg_data);
        roots.push_back(xd / "mmep" / "mc-data" / "versions");
        roots.push_back(xd / "PrismLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(xd / "PolyMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(xd / "PollyMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(xd / "ElyPrismLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(xd / "FjordLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(xd / "multimc" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(xd / "ModrinthApp" / "meta" / "versions");
        roots.push_back(xd / "com.modrinth.theseus" / "meta" / "versions");
    }
    if (const std::string home = read_env_str("HOME"); !home.empty()) {
        const auto h = mmep::io::path_from_utf8(home);
        roots.push_back(h / ".local" / "share" / "mmep" / "mc-data" / "versions");
        roots.push_back(h / ".minecraft" / "versions");
        roots.push_back(h / ".tlauncher" / "legacy" / "Minecraft" / "game" / "versions");
        roots.push_back(h / ".local" / "share" / "PrismLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(h / ".var" / "app" / "org.prismlauncher.PrismLauncher" / "data" / "PrismLauncher" /
                        "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(h / ".local" / "share" / "PolyMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(h / ".var" / "app" / "org.polymc.PolyMC" / "data" / "PolyMC" /
                        "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(h / ".local" / "share" / "PollyMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(h / ".local" / "share" / "ElyPrismLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(h / ".var" / "app" / "io.github.elyprismlauncher.ElyPrismLauncher" / "data" / "ElyPrismLauncher" /
                        "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(h / ".local" / "share" / "FjordLauncher" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(h / ".local" / "share" / "multimc" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(h / ".local" / "share" / "UltimMC" / "libraries" / "com" / "mojang" / "minecraft");
        roots.push_back(h / ".config" / "ModrinthApp" / "meta" / "versions");
        roots.push_back(h / ".local" / "share" / "ModrinthApp" / "meta" / "versions");
        roots.push_back(h / ".var" / "app" / "com.modrinth.ModrinthApp" / "data" / "ModrinthApp" /
                        "meta" / "versions");
        roots.push_back(h / "curseforge" / "minecraft" / "Install" / "versions");
        roots.push_back(h / ".local" / "share" / "ATLauncher" / "configs" / "versions");
        roots.push_back(h / ".var" / "app" / "com.atlauncher.ATLauncher" / "data" / "ATLauncher" / "configs" / "versions");
        roots.push_back(h / ".local" / "share" / "xmcl" / "versions");
        roots.push_back(h / "snap" / "mc-installer" / "current" / ".minecraft" / "versions");
    }
#endif
    for (const auto& extra : extra_launcher_dirs) {
        if (!extra.empty()) {
            push_launcher_jar_roots(mmep::io::path_from_utf8(extra));
        }
    }

    std::set<std::filesystem::path> unique;
    std::vector<std::filesystem::path> found;
    std::error_code ec;

    for (const auto& root : roots) {
        if (!std::filesystem::is_directory(root, ec) || ec) {
            continue;
        }
        for (const auto& sub : std::filesystem::directory_iterator(root, ec)) {
            if (ec) {
                break;
            }
            if (!sub.is_directory(ec) || ec) {
                continue;
            }
            for (const auto& f : std::filesystem::directory_iterator(sub.path(), ec)) {
                if (ec) {
                    break;
                }
                if (!f.is_regular_file(ec) || ec) {
                    continue;
                }
                const auto fname = mmep::io::path_to_utf8(f.path().filename());
                if (!fname.ends_with(".jar")) {
                    continue;
                }
                const auto fsize = f.file_size(ec);
                // Настоящий client.jar всегда >= 10 МиБ (отсекаем мелкие вспомогательные jar)
                if (!ec && fsize >= 10ULL * 1024ULL * 1024ULL) {
                    const auto norm = std::filesystem::weakly_canonical(f.path(), ec);
                    const auto& p = ec ? f.path() : norm;
                    if (unique.insert(p).second) {
                        found.push_back(p);
                    }
                }
            }
        }
    }

    std::sort(found.begin(), found.end(), std::greater<>());
    return found;
}

std::vector<std::filesystem::path> discover_local_programmer_art_packs() {
    std::vector<std::filesystem::path> mmep_versions_roots;
    std::vector<std::filesystem::path> assets_roots;

    if (const std::string custom_data = read_env_str("MMEP_DATA_DIR"); !custom_data.empty()) {
        mmep_versions_roots.push_back(mmep::io::path_from_utf8(custom_data) / "mc-data" / "versions");
    }
#ifdef _WIN32
    if (const std::string localapp = read_env_str("LOCALAPPDATA"); !localapp.empty()) {
        mmep_versions_roots.push_back(mmep::io::path_from_utf8(localapp) / "mmep" / "mc-data" / "versions");
    }
    if (const std::string appdata = read_env_str("APPDATA"); !appdata.empty()) {
        const auto ad = mmep::io::path_from_utf8(appdata);
        assets_roots.push_back(ad / ".minecraft" / "assets");
        assets_roots.push_back(ad / "PrismLauncher" / "assets");
        assets_roots.push_back(ad / "PolyMC" / "assets");
        assets_roots.push_back(ad / "ModrinthApp" / "meta" / "assets");
    }
#elif defined(__APPLE__)
    if (const std::string home = read_env_str("HOME"); !home.empty()) {
        const auto h = mmep::io::path_from_utf8(home);
        const auto app_sup = h / "Library" / "Application Support";
        mmep_versions_roots.push_back(app_sup / "mmep" / "mc-data" / "versions");
        assets_roots.push_back(app_sup / "minecraft" / "assets");
        assets_roots.push_back(app_sup / "PrismLauncher" / "assets");
        assets_roots.push_back(app_sup / "PolyMC" / "assets");
        assets_roots.push_back(app_sup / "MultiMC" / "assets");
        assets_roots.push_back(app_sup / "ModrinthApp" / "meta" / "assets");
        assets_roots.push_back(app_sup / "com.modrinth.theseus" / "meta" / "assets");
    }
#else
    if (const std::string xdg_data = read_env_str("XDG_DATA_HOME"); !xdg_data.empty()) {
        mmep_versions_roots.push_back(mmep::io::path_from_utf8(xdg_data) / "mmep" / "mc-data" / "versions");
    }
    if (const std::string home = read_env_str("HOME"); !home.empty()) {
        const auto h = mmep::io::path_from_utf8(home);
        mmep_versions_roots.push_back(h / ".local" / "share" / "mmep" / "mc-data" / "versions");
        assets_roots.push_back(h / ".minecraft" / "assets");
        assets_roots.push_back(h / ".local" / "share" / "PrismLauncher" / "assets");
        assets_roots.push_back(h / ".var" / "app" / "org.prismlauncher.PrismLauncher" / "data" / "PrismLauncher" / "assets");
        assets_roots.push_back(h / ".local" / "share" / "PolyMC" / "assets");
        assets_roots.push_back(h / ".var" / "app" / "org.polymc.PolyMC" / "data" / "PolyMC" / "assets");
        assets_roots.push_back(h / ".local" / "share" / "multimc" / "assets");
        assets_roots.push_back(h / ".config" / "ModrinthApp" / "meta" / "assets");
        assets_roots.push_back(h / ".local" / "share" / "ModrinthApp" / "meta" / "assets");
        assets_roots.push_back(h / ".var" / "app" / "com.modrinth.ModrinthApp" / "data" / "ModrinthApp" / "meta" / "assets");
    }
#endif

    std::set<std::filesystem::path> unique;
    std::vector<std::filesystem::path> found;
    std::error_code ec;

    auto add_candidate = [&](const std::filesystem::path& p) {
        std::error_code fec;
        if (!std::filesystem::is_regular_file(p, fec) || fec) {
            return;
        }
        const auto sz = std::filesystem::file_size(p, fec);
        if (fec || sz < 64ULL * 1024ULL) {
            return;
        }
        const auto norm = std::filesystem::weakly_canonical(p, fec);
        const auto& final_p = fec ? p : norm;
        if (unique.insert(final_p).second) {
            found.push_back(final_p);
        }
    };

    // 1. MMEP cached versions/*/programmer_art.zip (newest versions first)
    std::vector<std::filesystem::path> cached_zips;
    for (const auto& root : mmep_versions_roots) {
        if (!std::filesystem::is_directory(root, ec) || ec) {
            continue;
        }
        for (const auto& sub : std::filesystem::directory_iterator(root, ec)) {
            if (ec) break;
            if (!sub.is_directory(ec) || ec) continue;
            cached_zips.push_back(sub.path() / "programmer_art.zip");
        }
    }
    std::sort(cached_zips.begin(), cached_zips.end(), std::greater<>());
    for (const auto& z : cached_zips) {
        add_candidate(z);
    }

    // 2. Official Mojang asset indexes -> assets/objects/<hh>/<sha1>
    for (const auto& assets_dir : assets_roots) {
        const auto indexes_dir = assets_dir / "indexes";
        const auto objects_dir = assets_dir / "objects";
        if (!std::filesystem::is_directory(indexes_dir, ec) || ec ||
            !std::filesystem::is_directory(objects_dir, ec) || ec) {
            continue;
        }
        std::vector<std::pair<int, std::filesystem::path>> idx_files;
        for (const auto& f : std::filesystem::directory_iterator(indexes_dir, ec)) {
            if (ec) break;
            if (!f.is_regular_file(ec) || ec) continue;
            const std::string stem = mmep::io::path_to_utf8(f.path().stem());
            const std::string ext = mmep::io::path_to_utf8(f.path().extension());
            if (ext != ".json") continue;
            int rank = 0;
            try {
                rank = std::stoi(stem);
            } catch (...) {
                rank = 0;
            }
            idx_files.emplace_back(rank, f.path());
        }
        std::sort(idx_files.begin(), idx_files.end(), [](const auto& a, const auto& b) {
            return (a.first != b.first) ? (a.first > b.first) : (a.second > b.second);
        });

        for (const auto& [rank, idx_path] : idx_files) {
            (void)rank;
            try {
                std::ifstream in(idx_path, std::ios::binary);
                if (!in) continue;
                const auto j = nlohmann::json::parse(in, nullptr, false);
                if (!j.is_object() || !j.contains("objects") || !j["objects"].is_object()) {
                    continue;
                }
                const auto& objs = j["objects"];
                constexpr const char* kKey = "minecraft/resourcepacks/programmer_art.zip";
                if (objs.contains(kKey) && objs[kKey].is_object() &&
                    objs[kKey].contains("hash") && objs[kKey]["hash"].is_string()) {
                    const std::string hash = objs[kKey]["hash"].get<std::string>();
                    if (hash.size() >= 4) {
                        add_candidate(objects_dir / hash.substr(0, 2) / hash);
                    }
                }
            } catch (...) {}
        }
    }

    return found;
}

} // namespace mmep::desktop
