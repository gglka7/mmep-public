// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "ui_thumbnails.hpp"

#include "mmep/assets/texture_registry.hpp"
#include "mmep/io/path_utf8.hpp"
#include "mmep/io/zip_archive.hpp"
#include "mmep/world/world_metadata.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <vector>

namespace mmep::desktop {
namespace {

constexpr std::size_t kMaxCachedThumbnails = 160;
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

void UiThumbnailCache::shutdown() noexcept {
    if (device_ != nullptr) {
        for (auto& [k, entry] : textures_) {
            (void)k;
            if (entry.texture != nullptr) {
                SDL_ReleaseGPUTexture(device_, entry.texture);
                entry.texture = nullptr;
            }
        }
    }
    textures_.clear();
    world_meta_.clear();
    device_ = nullptr;
}

void UiThumbnailCache::clear_metadata() noexcept {
    world_meta_.clear();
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
    std::memcpy(mapped, upload_ptr, byte_size);
    SDL_UnmapGPUTransferBuffer(device_, tb);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
    if (cmd == nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTexture(device_, tex);
        return nullptr;
    }
    SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(cmd);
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
    SDL_SubmitGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(device_, tb);

    out_w = dst_w;
    out_h = dst_h;
    return tex;
}

ImTextureID UiThumbnailCache::get_world_icon(const std::filesystem::path& world_dir) {
    if (device_ == nullptr || world_dir.empty()) {
        return 0;
    }
    const std::string key = "w:" + mmep::io::path_to_utf8(world_dir);
    auto it = textures_.find(key);
    if (it != textures_.end()) {
        return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(it->second.texture));
    }
    if (textures_.size() >= kMaxCachedThumbnails) {
        return 0;
    }

    TextureEntry entry{};
    entry.attempted = true;
    const auto png = read_small_file(world_dir / "icon.png");
    if (!png.empty()) {
        entry.texture = upload_png_bytes(png, entry.width, entry.height);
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
    auto it = textures_.find(key);
    if (it != textures_.end()) {
        return static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(it->second.texture));
    }
    if (textures_.size() >= kMaxCachedThumbnails) {
        return 0;
    }

    TextureEntry entry{};
    entry.attempted = true;
    const auto png = extract_pack_or_mod_icon_png(pack_or_mod_path);
    if (!png.empty()) {
        entry.texture = upload_png_bytes(png, entry.width, entry.height);
    }
    const ImTextureID id = static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(entry.texture));
    textures_.emplace(key, entry);
    return id;
}

const CachedWorldCardMeta& UiThumbnailCache::get_world_card_meta(const std::filesystem::path& world_dir) {
    static const CachedWorldCardMeta kEmpty{};
    if (world_dir.empty()) {
        return kEmpty;
    }
    const std::string key = mmep::io::path_to_utf8(world_dir);
    if (auto it = world_meta_.find(key); it != world_meta_.end()) {
        return it->second;
    }

    CachedWorldCardMeta meta{};
    meta.loaded = true;
    const auto sum = mmep::world::inspect_world_summary(world_dir);
    meta.level_name = sum.level_name;
    meta.mc_version_label = sum.mc_version_label;
    meta.data_version = sum.data_version;
    meta.disk_size_bytes = sum.disk_size_bytes;
    meta.dimension_count = sum.dimension_count;
    return world_meta_.emplace(key, std::move(meta)).first->second;
}

} // namespace mmep::desktop
