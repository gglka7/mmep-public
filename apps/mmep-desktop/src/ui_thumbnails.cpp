// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_thumbnails.hpp"

#include "mmep/assets/block_model.hpp"
#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/world/world_metadata.hpp"

#include <SDL3/SDL_events.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <vector>

namespace mmep::desktop {
namespace {

constexpr std::size_t kMaxCachedThumbnails = 512;
constexpr std::size_t kMaxCachedBlockIcons = 512;
constexpr std::size_t kMaxIconFileBytes = 2ULL * 1024ULL * 1024ULL;
constexpr int kMaxThumbDim = 128;

std::vector<std::uint8_t> read_small_file(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return {};
    }
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec || sz == 0 || sz > kMaxIconFileBytes) {
        return {};
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return {};
    }
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz));
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(sz));
    if (!in) {
        return {};
    }
    return buf;
}

std::string trim_toml_quoted(std::string_view line) {
    const auto eq = line.find('=');
    if (eq == std::string_view::npos) return {};
    auto val = line.substr(eq + 1);
    while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
    if (val.size() >= 2 && (val.front() == '"' || val.front() == '\'')) {
        const char q = val.front();
        val.remove_prefix(1);
        const auto end_q = val.find(q);
        if (end_q != std::string_view::npos) {
            return std::string(val.substr(0, end_q));
        }
    }
    return {};
}

std::vector<std::uint8_t> extract_pack_or_mod_icon_png(const std::filesystem::path& path) {
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec) && !ec) {
        return read_small_file(path / "pack.png");
    }
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return {};
    }

    auto zip_res = mmep::io::ZipArchive::open_file(path);
    if (!zip_res) {
        return {};
    }
    const auto& zip = zip_res.value();

    // 1. Standard resource pack / Forge icon: pack.png
    if (zip.contains("pack.png")) {
        if (auto bytes = zip.read_entry("pack.png", kMaxIconFileBytes)) {
            return std::move(bytes.value());
        }
    }

    // 2. Fabric mod icon: fabric.mod.json -> "icon"
    if (zip.contains("fabric.mod.json")) {
        if (auto txt = zip.read_entry_string("fabric.mod.json", 512ULL * 1024ULL)) {
            try {
                const auto j = nlohmann::json::parse(txt.value(), nullptr, false);
                if (j.is_object() && j.contains("icon") && j["icon"].is_string()) {
                    std::string icon_path = j["icon"].get<std::string>();
                    while (!icon_path.empty() && icon_path.front() == '/') icon_path.erase(icon_path.begin());
                    if (!icon_path.empty() && zip.contains(icon_path)) {
                        if (auto bytes = zip.read_entry(icon_path, kMaxIconFileBytes)) {
                            return std::move(bytes.value());
                        }
                    }
                }
            } catch (...) {}
        }
    }

    // 3. Forge / NeoForge logoFile inside META-INF/neoforge.mods.toml or META-INF/mods.toml
    for (const char* toml_name : {"META-INF/neoforge.mods.toml", "META-INF/mods.toml"}) {
        if (!zip.contains(toml_name)) continue;
        if (auto txt = zip.read_entry_string(toml_name, 512ULL * 1024ULL)) {
            std::size_t pos = 0;
            const std::string& s = txt.value();
            while (pos < s.size()) {
                std::size_t nl = s.find('\n', pos);
                if (nl == std::string::npos) nl = s.size();
                std::string_view line(s.data() + pos, nl - pos);
                if (line.find("logoFile") != std::string_view::npos) {
                    std::string logo = trim_toml_quoted(line);
                    while (!logo.empty() && logo.front() == '/') logo.erase(logo.begin());
                    if (!logo.empty() && zip.contains(logo)) {
                        if (auto bytes = zip.read_entry(logo, kMaxIconFileBytes)) {
                            return std::move(bytes.value());
                        }
                    }
                }
                pos = nl + 1;
            }
        }
    }

    // 4. Quilt mod icon: quilt.mod.json -> quilt_loader.metadata.icon
    if (zip.contains("quilt.mod.json")) {
        if (auto txt = zip.read_entry_string("quilt.mod.json", 512ULL * 1024ULL)) {
            try {
                const auto j = nlohmann::json::parse(txt.value(), nullptr, false);
                if (j.is_object() && j.contains("quilt_loader") && j["quilt_loader"].is_object()) {
                    const auto& ql = j["quilt_loader"];
                    if (ql.contains("metadata") && ql["metadata"].is_object() &&
                        ql["metadata"].contains("icon") && ql["metadata"]["icon"].is_string()) {
                        std::string icon_path = ql["metadata"]["icon"].get<std::string>();
                        while (!icon_path.empty() && icon_path.front() == '/') icon_path.erase(icon_path.begin());
                        if (!icon_path.empty() && zip.contains(icon_path)) {
                            if (auto bytes = zip.read_entry(icon_path, kMaxIconFileBytes)) {
                                return std::move(bytes.value());
                            }
                        }
                    }
                }
            } catch (...) {}
        }
    }

    return {};
}

} // namespace

UiThumbnailCache::~UiThumbnailCache() {
    shutdown();
}

void UiThumbnailCache::init(SDL_GPUDevice* device) noexcept {
    device_ = device;
}

void UiThumbnailCache::stop_meta_worker() noexcept {
    {
        std::lock_guard lock(meta_mutex_);
        meta_stop_ = true;
        meta_queue_.clear();
        meta_queued_.clear();
        ready_meta_.clear();
    }
    meta_cv_.notify_all();
    if (meta_worker_.joinable()) {
        meta_worker_.join();
    }
    std::lock_guard lock(meta_mutex_);
    meta_stop_ = false;
}

void UiThumbnailCache::meta_worker_loop() {
    for (;;) {
        std::string key;
        std::filesystem::path dir;
        std::uint64_t gen = 0;
        {
            std::unique_lock lock(meta_mutex_);
            meta_cv_.wait(lock, [this]() { return meta_stop_ || !meta_queue_.empty(); });
            if (meta_stop_) {
                return;
            }
            auto item = std::move(meta_queue_.front());
            meta_queue_.pop_front();
            key = std::move(item.first);
            dir = std::move(item.second);
            gen = meta_generation_;
        }

        CachedWorldCardMeta meta{};
        meta.loaded = true;
        try {
            const auto sum = mmep::world::inspect_world_summary(dir);
            meta.level_name = sum.level_name;
            meta.mc_version_label = sum.mc_version_label;
            meta.data_version = sum.data_version;
            meta.disk_size_bytes = sum.disk_size_bytes;
            meta.dimension_count = sum.dimension_count;
        } catch (...) {
            // Never let filesystem/NBT exceptions terminate the background thumbnail metadata worker
        }

        bool wake_ui = false;
        {
            std::lock_guard lock(meta_mutex_);
            if (gen == meta_generation_) {
                meta_queued_.erase(key);
                if (!meta_stop_) {
                    ready_meta_[std::move(key)] = {gen, std::move(meta)};
                    wake_ui = true;
                }
            }
        }
        if (wake_ui) {
            SDL_Event ev{};
            ev.type = SDL_EVENT_USER;
            SDL_PushEvent(&ev);
        }
    }
}

void UiThumbnailCache::shutdown() noexcept {
    stop_meta_worker();
    if (device_ != nullptr) {
        for (auto& [k, entry] : textures_) {
            (void)k;
            if (entry.texture != nullptr) {
                SDL_ReleaseGPUTexture(device_, entry.texture);
                entry.texture = nullptr;
            }
        }
        for (auto& [k, entry] : block_icons_) {
            (void)k;
            if (entry.texture != nullptr) {
                SDL_ReleaseGPUTexture(device_, entry.texture);
                entry.texture = nullptr;
            }
        }
    }
    textures_.clear();
    missing_icons_.clear();
    block_icons_.clear();
    missing_block_icons_.clear();
    world_meta_.clear();
    device_ = nullptr;
}

void UiThumbnailCache::clear_metadata() noexcept {
    {
        std::lock_guard lock(meta_mutex_);
        ++meta_generation_;
        meta_queue_.clear();
        meta_queued_.clear();
        ready_meta_.clear();
    }
    world_meta_.clear();
}

SDL_GPUTexture* UiThumbnailCache::upload_rgba_pixels(
    const std::uint8_t* rgba,
    int dst_w,
    int dst_h) {
    if (device_ == nullptr || rgba == nullptr || dst_w <= 0 || dst_h <= 0) {
        return nullptr;
    }
    const std::size_t byte_size = static_cast<std::size_t>(dst_w) * static_cast<std::size_t>(dst_h) * 4ULL;

    SDL_GPUTextureCreateInfo tex_info{};
    tex_info.type = SDL_GPU_TEXTURETYPE_2D;
    tex_info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    tex_info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    tex_info.width = static_cast<std::uint32_t>(dst_w);
    tex_info.height = static_cast<std::uint32_t>(dst_h);
    tex_info.layer_count_or_depth = 1;
    tex_info.num_levels = 1;
    tex_info.sample_count = SDL_GPU_SAMPLECOUNT_1;

    SDL_GPUTexture* tex = SDL_CreateGPUTexture(device_, &tex_info);
    if (tex == nullptr) {
        return nullptr;
    }

    SDL_GPUTransferBufferCreateInfo tb_info{};
    tb_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tb_info.size = static_cast<std::uint32_t>(byte_size);
    SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &tb_info);
    if (tb == nullptr) {
        SDL_ReleaseGPUTexture(device_, tex);
        return nullptr;
    }

    void* mapped = SDL_MapGPUTransferBuffer(device_, tb, false);
    if (mapped == nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTexture(device_, tex);
        return nullptr;
    }
    std::memcpy(mapped, rgba, byte_size);
    SDL_UnmapGPUTransferBuffer(device_, tb);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
    if (cmd == nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTexture(device_, tex);
        return nullptr;
    }
    SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(cmd);
    if (copy_pass == nullptr) {
        SDL_CancelGPUCommandBuffer(cmd);
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTexture(device_, tex);
        return nullptr;
    }
    SDL_GPUTextureTransferInfo src{};
    src.transfer_buffer = tb;
    src.offset = 0;
    src.pixels_per_row = static_cast<std::uint32_t>(dst_w);
    src.rows_per_layer = static_cast<std::uint32_t>(dst_h);

    SDL_GPUTextureRegion dst{};
    dst.texture = tex;
    dst.w = static_cast<std::uint32_t>(dst_w);
    dst.h = static_cast<std::uint32_t>(dst_h);
    dst.d = 1;
    SDL_UploadToGPUTexture(copy_pass, &src, &dst, false);
    SDL_EndGPUCopyPass(copy_pass);
    if (!SDL_SubmitGPUCommandBuffer(cmd)) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTexture(device_, tex);
        return nullptr;
    }
    SDL_ReleaseGPUTransferBuffer(device_, tb);
    return tex;
}

SDL_GPUTexture* UiThumbnailCache::upload_png_bytes(
    const std::vector<std::uint8_t>& png_bytes,
    int& out_w,
    int& out_h) {
    if (device_ == nullptr || png_bytes.empty()) {
        return nullptr;
    }

    auto dec = mmep::assets::decode_png_texture("mmep:thumb", png_bytes);
    if (!dec) {
        return nullptr;
    }
    const auto& img = dec.value();
    const int src_w = img.frame_width;
    const int src_h = img.frame_height;
    if (src_w <= 0 || src_h <= 0 || img.rgba_first_frame.size() < static_cast<std::size_t>(src_w) * static_cast<std::size_t>(src_h) * 4ULL) {
        return nullptr;
    }

    int dst_w = src_w;
    int dst_h = src_h;
    std::vector<std::uint8_t> scaled;
    const std::uint8_t* upload_ptr = img.rgba_first_frame.data();

    if (src_w > kMaxThumbDim || src_h > kMaxThumbDim) {
        const float scale = std::min(
            static_cast<float>(kMaxThumbDim) / static_cast<float>(src_w),
            static_cast<float>(kMaxThumbDim) / static_cast<float>(src_h));
        dst_w = std::max(1, static_cast<int>(static_cast<float>(src_w) * scale));
        dst_h = std::max(1, static_cast<int>(static_cast<float>(src_h) * scale));
        scaled.resize(static_cast<std::size_t>(dst_w) * static_cast<std::size_t>(dst_h) * 4ULL);
        for (int y = 0; y < dst_h; ++y) {
            const int sy = std::min(src_h - 1, (y * src_h) / dst_h);
            for (int x = 0; x < dst_w; ++x) {
                const int sx = std::min(src_w - 1, (x * src_w) / dst_w);
                const std::size_t si = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(src_w) + static_cast<std::size_t>(sx)) * 4ULL;
                const std::size_t di = (static_cast<std::size_t>(y) * static_cast<std::size_t>(dst_w) + static_cast<std::size_t>(x)) * 4ULL;
                std::memcpy(scaled.data() + di, img.rgba_first_frame.data() + si, 4);
            }
        }
        upload_ptr = scaled.data();
    }

    SDL_GPUTexture* tex = upload_rgba_pixels(upload_ptr, dst_w, dst_h);
    if (tex == nullptr) {
        return nullptr;
    }
    out_w = dst_w;
    out_h = dst_h;
    return tex;
}

ImTextureID UiThumbnailCache::get_world_icon(const std::filesystem::path& world_dir) {
    if (device_ == nullptr || world_dir.empty()) {
        return 0;
    }
    const std::string key = "w:" + mmep::io::path_to_utf8(world_dir);
    if (missing_icons_.contains(key)) {
        return 0;
    }
    auto it = textures_.find(key);
    if (it != textures_.end()) {
        return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(it->second.texture));
    }
    if (textures_.size() >= kMaxCachedThumbnails) {
        return 0;
    }

    const auto png = read_small_file(world_dir / "icon.png");
    if (png.empty()) {
        missing_icons_.insert(key);
        return 0;
    }
    TextureEntry entry{};
    entry.attempted = true;
    entry.texture = upload_png_bytes(png, entry.width, entry.height);
    if (entry.texture == nullptr) {
        missing_icons_.insert(key);
        return 0;
    }
    const ImTextureID id = static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(entry.texture));
    textures_.emplace(key, entry);
    return id;
}

ImTextureID UiThumbnailCache::get_pack_icon(const std::filesystem::path& pack_or_mod_path) {
    if (device_ == nullptr || pack_or_mod_path.empty()) {
        return 0;
    }
    const std::string key = "p:" + mmep::io::path_to_utf8(pack_or_mod_path);
    if (missing_icons_.contains(key)) {
        return 0;
    }
    auto it = textures_.find(key);
    if (it != textures_.end()) {
        return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(it->second.texture));
    }
    if (textures_.size() >= kMaxCachedThumbnails) {
        return 0;
    }

    const auto png = extract_pack_or_mod_icon_png(pack_or_mod_path);
    if (png.empty()) {
        missing_icons_.insert(key);
        return 0;
    }
    TextureEntry entry{};
    entry.attempted = true;
    entry.texture = upload_png_bytes(png, entry.width, entry.height);
    if (entry.texture == nullptr) {
        missing_icons_.insert(key);
        return 0;
    }
    const ImTextureID id = static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(entry.texture));
    textures_.emplace(key, entry);
    return id;
}

ImTextureID UiThumbnailCache::get_block_icon(
    std::string_view block_id,
    std::uint64_t vfs_gen,
    mmep::assets::ModelResolver* models,
    mmep::assets::TextureRegistry* textures) {
    if (device_ == nullptr || block_id.empty() || models == nullptr || textures == nullptr) {
        return 0;
    }
    if (block_icons_vfs_gen_ != vfs_gen) {
        for (auto& [k, e] : block_icons_) {
            (void)k;
            if (e.texture != nullptr) {
                SDL_ReleaseGPUTexture(device_, e.texture);
            }
        }
        block_icons_.clear();
        missing_block_icons_.clear();
        block_icons_vfs_gen_ = vfs_gen;
    }

    const std::string key(block_id);
    if (auto it = block_icons_.find(key); it != block_icons_.end()) {
        return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(it->second.texture));
    }
    if (missing_block_icons_.contains(key)) {
        return 0;
    }
    if (block_icons_.size() >= kMaxCachedBlockIcons) {
        return 0;
    }

    std::string tex_id;
    const auto app = models->resolve(block_id, {}, 0);
    if (!app.is_missing_fallback) {
        // Prefer front/north or top face for recognizable block thumbnails
        for (const auto& part : app.parts) {
            if (!part.model) continue;
            for (const auto& elem : part.model->elements) {
                for (const auto dir : {mmep::assets::Direction::North,
                                       mmep::assets::Direction::South,
                                       mmep::assets::Direction::Up,
                                       mmep::assets::Direction::East}) {
                    const auto& f = elem.faces[static_cast<std::size_t>(dir)];
                    if (f.has_value() && !f->texture.empty()) {
                        tex_id = f->texture;
                        break;
                    }
                }
                if (!tex_id.empty()) break;
            }
            if (!tex_id.empty()) break;
        }
        if (tex_id.empty()) {
            for (const auto& part : app.parts) {
                if (!part.model) continue;
                if (auto pit = part.model->textures.find("particle");
                    pit != part.model->textures.end() && !pit->second.empty()) {
                    tex_id = pit->second;
                    break;
                }
            }
        }
    }
    if (tex_id.empty()) {
        std::string_view ns = "minecraft";
        std::string_view path = block_id;
        if (const auto colon = block_id.find(':'); colon != std::string_view::npos) {
            ns = block_id.substr(0, colon);
            path = block_id.substr(colon + 1);
        }
        tex_id = std::string(ns) + ":block/" + std::string(path);
    }

    TextureEntry entry{};
    entry.attempted = true;
    auto dec_res = textures->load_texture(tex_id);
    if (dec_res && dec_res.value() != nullptr && dec_res.value()->frame_width > 0 && dec_res.value()->frame_height > 0) {
        const auto& dt = *dec_res.value();
        const std::size_t expected_bytes =
            static_cast<std::size_t>(dt.frame_width) * static_cast<std::size_t>(dt.frame_height) * 4ULL;
        if (dt.rgba_first_frame.size() >= expected_bytes) {
            constexpr int kIconSz = 16;
            std::vector<std::uint8_t> icon_rgba(kIconSz * kIconSz * 4, 0);
            for (int y = 0; y < kIconSz; ++y) {
                const int sy = std::min(dt.frame_height - 1, (y * dt.frame_height) / kIconSz);
                for (int x = 0; x < kIconSz; ++x) {
                    const int sx = std::min(dt.frame_width - 1, (x * dt.frame_width) / kIconSz);
                    const std::size_t si = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(dt.frame_width) +
                                            static_cast<std::size_t>(sx)) * 4ULL;
                    const std::size_t di = (static_cast<std::size_t>(y) * kIconSz + static_cast<std::size_t>(x)) * 4ULL;
                    std::memcpy(icon_rgba.data() + di, dt.rgba_first_frame.data() + si, 4);
                }
            }
            entry.texture = upload_rgba_pixels(icon_rgba.data(), kIconSz, kIconSz);
            entry.width = kIconSz;
            entry.height = kIconSz;
        }
    }
    if (entry.texture == nullptr) {
        if (missing_block_icons_.size() < 8192U) {
            missing_block_icons_.insert(key);
        }
        return 0;
    }
    const ImTextureID tid = static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(entry.texture));
    block_icons_.emplace(key, entry);
    return tid;
}

ImTextureID UiThumbnailCache::get_remote_icon(std::string_view url) const {
    if (device_ == nullptr || url.empty()) {
        return 0;
    }
    const std::string key = "r:" + std::string(url);
    auto it = textures_.find(key);
    if (it == textures_.end() || it->second.texture == nullptr) {
        return 0;
    }
    return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(it->second.texture));
}

bool UiThumbnailCache::has_remote_icon_entry(std::string_view url) const {
    if (url.empty()) {
        return true;
    }
    const std::string key = "r:" + std::string(url);
    return textures_.contains(key) || missing_icons_.contains(key);
}

void UiThumbnailCache::store_remote_icon_bytes(
    std::string_view url,
    const std::vector<std::uint8_t>& img_bytes) {
    if (device_ == nullptr || url.empty()) {
        return;
    }
    const std::string key = "r:" + std::string(url);
    if (textures_.contains(key)) {
        return;
    }
    if (textures_.size() >= kMaxCachedThumbnails) {
        // Evict one remote icon entry first, falling back to any entry so GPU cache NEVER exceeds cap
        auto evict_it = textures_.end();
        for (auto it = textures_.begin(); it != textures_.end(); ++it) {
            if (it->first.starts_with("r:")) {
                evict_it = it;
                break;
            }
        }
        if (evict_it == textures_.end()) {
            evict_it = textures_.begin();
        }
        if (evict_it != textures_.end()) {
            if (evict_it->second.texture != nullptr) {
                SDL_ReleaseGPUTexture(device_, evict_it->second.texture);
            }
            textures_.erase(evict_it);
        }
    }
    if (img_bytes.empty()) {
        missing_icons_.insert(key);
        return;
    }
    TextureEntry entry{};
    entry.attempted = true;
    entry.texture = upload_png_bytes(img_bytes, entry.width, entry.height);
    if (entry.texture == nullptr) {
        missing_icons_.insert(key);
        return;
    }
    missing_icons_.erase(key);
    textures_.emplace(key, entry);
}

void UiThumbnailCache::mark_remote_icon_failed(std::string_view url) {
    if (url.empty()) {
        return;
    }
    missing_icons_.insert("r:" + std::string(url));
}

const CachedWorldCardMeta& UiThumbnailCache::get_world_card_meta(const std::filesystem::path& world_dir) {
    static const CachedWorldCardMeta kEmpty{};
    if (world_dir.empty()) {
        return kEmpty;
    }

    // Drain any asynchronously inspected metadata into the UI-thread map (non-blocking)
    {
        std::lock_guard lock(meta_mutex_);
        if (!ready_meta_.empty()) {
            for (auto& [rk, val] : ready_meta_) {
                if (val.first == meta_generation_) {
                    world_meta_[rk] = std::move(val.second);
                }
            }
            ready_meta_.clear();
        }
    }

    const std::string key = mmep::io::path_to_utf8(world_dir);
    if (auto it = world_meta_.find(key); it != world_meta_.end()) {
        return it->second;
    }

    // Insert immediate non-blocking placeholder and inspect world summary on background thread
    CachedWorldCardMeta placeholder{};
    placeholder.loaded = false;
    placeholder.level_name = mmep::io::path_to_utf8(world_dir.filename());
    auto [ins_it, inserted] = world_meta_.emplace(key, std::move(placeholder));
    (void)inserted;

    {
        std::lock_guard lock(meta_mutex_);
        if (!meta_stop_ && meta_queued_.insert(key).second) {
            meta_queue_.emplace_back(key, world_dir);
            if (!meta_worker_.joinable()) {
                meta_worker_ = std::thread(&UiThumbnailCache::meta_worker_loop, this);
            }
            meta_cv_.notify_one();
        }
    }
    return ins_it->second;
}

} // namespace mmep::desktop
