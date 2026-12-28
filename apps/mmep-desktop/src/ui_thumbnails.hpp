// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include <SDL3/SDL_gpu.h>
#include <imgui.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace mmep::assets {
class ModelResolver;
class TextureRegistry;
}

namespace mmep::desktop {

struct CachedWorldCardMeta {
    bool loaded = false;
    std::string level_name;
    std::string mc_version_label;
    std::int32_t data_version = 0;
    std::uint64_t disk_size_bytes = 0;
    std::size_t dimension_count = 1;
};

// Лёгкий GPU-кэш миниатюр (world icon.png, resourcepack pack.png, mod icons) + метаданные карточек миров.
class UiThumbnailCache {
public:
    UiThumbnailCache() = default;
    ~UiThumbnailCache();

    UiThumbnailCache(const UiThumbnailCache&) = delete;
    UiThumbnailCache& operator=(const UiThumbnailCache&) = delete;

    void init(SDL_GPUDevice* device) noexcept;
    void shutdown() noexcept;
    void clear_metadata() noexcept;

    // Возвращает ImTextureID миниатюры icon.png из папки мира (или 0, если иконки нет).
    [[nodiscard]] ImTextureID get_world_icon(const std::filesystem::path& world_dir);

    // Возвращает ImTextureID иконки pack.png из ресурспака (.zip / папка) или иконки мода (.jar).
    [[nodiscard]] ImTextureID get_pack_icon(const std::filesystem::path& pack_or_mod_path);

    // Возвращает ImTextureID 16×16 текстуры блока для фильтров и палитры (авто-сброс при смене vfs_gen).
    [[nodiscard]] ImTextureID get_block_icon(
        std::string_view block_id,
        std::uint64_t vfs_gen,
        mmep::assets::ModelResolver* models,
        mmep::assets::TextureRegistry* textures);

    // Асинхронно загружаемые иконки проектов Modrinth (URL -> GPU текстура, до 128 шт.)
    [[nodiscard]] ImTextureID get_remote_icon(std::string_view url) const;
    [[nodiscard]] bool has_remote_icon_entry(std::string_view url) const;
    void store_remote_icon_bytes(std::string_view url, const std::vector<std::uint8_t>& img_bytes);
    void mark_remote_icon_failed(std::string_view url);

    // Кэшированные метаданные мира (версия MC, DataVersion, размер) для карточек на стартовом экране.
    [[nodiscard]] const CachedWorldCardMeta& get_world_card_meta(const std::filesystem::path& world_dir);

private:
    struct TextureEntry {
        bool attempted = false;
        SDL_GPUTexture* texture = nullptr;
        int width = 0;
        int height = 0;
    };

    [[nodiscard]] SDL_GPUTexture* upload_rgba_pixels(
        const std::uint8_t* rgba,
        int width,
        int height);

    [[nodiscard]] SDL_GPUTexture* upload_png_bytes(
        const std::vector<std::uint8_t>& png_bytes,
        int& out_w,
        int& out_h);

    SDL_GPUDevice* device_ = nullptr;
    std::unordered_map<std::string, TextureEntry> textures_;
    std::unordered_set<std::string> missing_icons_;
    std::unordered_map<std::string, TextureEntry> block_icons_;
    std::unordered_set<std::string> missing_block_icons_;
    std::uint64_t block_icons_vfs_gen_ = 0;
    std::unordered_map<std::string, CachedWorldCardMeta> world_meta_;

    // Background worker for Start Screen world metadata inspection (no synchronous disk I/O on UI thread)
    void meta_worker_loop();
    void stop_meta_worker() noexcept;

    std::mutex meta_mutex_;
    std::condition_variable meta_cv_;
    std::deque<std::pair<std::string, std::filesystem::path>> meta_queue_;
    std::unordered_set<std::string> meta_queued_;
    std::unordered_map<std::string, std::pair<std::uint64_t, CachedWorldCardMeta>> ready_meta_;
    std::uint64_t meta_generation_ = 1;
    bool meta_stop_ = false;
    std::thread meta_worker_;
};

} // namespace mmep::desktop
