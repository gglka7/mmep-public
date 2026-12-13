// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#pragma once

#include "mmep/io/result.hpp"
#include "mmep/render/camera.hpp"
#include "mmep/render/texture_atlas.hpp"
#include "mmep/render/world_map_2d.hpp"
#include "mmep/world/coords.hpp"

#include <SDL3/SDL_gpu.h>
#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace mmep::render {

struct RenderFrameParams {
    const Camera* camera = nullptr;
    world::BlockPos selection_min{-16, 60, -16};
    world::BlockPos selection_max{16, 96, 16};
    world::BlockPos cursor_block{0, 64, 0};

    bool show_grid = true;
    bool show_selection_box = true;
    bool show_cursor_box = true;
    bool enable_fog = true;

    std::array<float, 4> clear_color = {0.098f, 0.110f, 0.133f, 1.0f}; // Студийный графит
    std::array<float, 4> accent_color = {0.851f, 0.510f, 0.169f, 1.0f};
};

struct UploadedSceneStats {
    bool has_scene = false;
    world::BlockPos origin{0, 0, 0};
    int atlas_width = 0;
    int atlas_height = 0;
    std::size_t texture_count = 0;
    std::size_t opaque_triangles = 0;
    std::size_t cutout_triangles = 0;
    std::size_t translucent_triangles = 0;
};

// Автономный SDL_GPU воксельный рендерер (Vulkan SPIR-V и Direct3D 12 DXIL).
// Рендерит 3D-мир и 3D-оверлеи в оффскрин RGBA8 текстуру для вывода в ImGui::Image.
class VoxelRenderer {
public:
    VoxelRenderer() = default;
    ~VoxelRenderer();

    VoxelRenderer(const VoxelRenderer&) = delete;
    VoxelRenderer& operator=(const VoxelRenderer&) = delete;

    [[nodiscard]] io::Result<bool> init(SDL_GPUDevice* device);
    void shutdown();

    [[nodiscard]] bool is_initialized() const noexcept { return initialized_; }

    // Вызывать ДО ImGui::NewFrame(), чтобы color_texture() не пересоздавалась во время построения DrawData.
    void resize_if_needed(std::uint32_t width, std::uint32_t height);

    [[nodiscard]] SDL_GPUTexture* color_texture() const noexcept { return color_target_; }
    [[nodiscard]] std::uint32_t target_width() const noexcept { return target_w_; }
    [[nodiscard]] std::uint32_t target_height() const noexcept { return target_h_; }

    // Загружает упакованную сцену (атлас + 3 бакета) в VRAM.
    [[nodiscard]] io::Result<bool> upload_scene(const PackedVoxelScene& scene);
    void clear_scene();

    // Загружает 2D-карту мира (RGBA8_UNORM) в отдельный GPU-слот для вывода в ImGui (NEAREST).
    [[nodiscard]] io::Result<bool> upload_map_2d(const Map2DImage& image);
    void clear_map_2d();
    [[nodiscard]] SDL_GPUTexture* map_2d_texture() const noexcept { return map_2d_texture_; }
    [[nodiscard]] int map_2d_width() const noexcept { return map_2d_width_; }
    [[nodiscard]] int map_2d_height() const noexcept { return map_2d_height_; }

    [[nodiscard]] UploadedSceneStats scene_stats() const noexcept { return scene_stats_; }

    // Выполняет CopyPass (линии оверлеев) + оффскрин RenderPass на переданном command buffer.
    void render(SDL_GPUCommandBuffer* cmd, const RenderFrameParams& params);

private:
    struct GpuBucketBuffers {
        SDL_GPUBuffer* vertex_buffer = nullptr;
        SDL_GPUBuffer* index_buffer = nullptr;
        std::uint32_t index_count = 0;
    };

    struct LineVertex {
        float pos[3];
        std::uint8_t color[4];
    };
    static_assert(sizeof(LineVertex) == 16, "LineVertex must be 16 bytes");

    struct VoxelVertUniforms {
        glm::mat4 view_proj;
        glm::vec4 mesh_offset;
    };

    struct VoxelFragUniforms {
        glm::vec4 sun_dir;
        glm::vec4 fog_color;
        glm::vec4 fog_params;
    };

    struct LinesVertUniforms {
        glm::mat4 view_proj;
        glm::vec4 offset;
    };

    void release_bucket(GpuBucketBuffers& bucket);
    void release_targets();
    [[nodiscard]] bool upload_bucket(
        SDL_GPUCommandBuffer* cmd,
        SDL_GPUCopyPass* copy_pass,
        const GpuBucketMesh& src,
        GpuBucketBuffers& dst,
        std::vector<SDL_GPUTransferBuffer*>& temp_transfers);

    void ensure_line_buffers(std::size_t required_vertices);
    static void append_box_edges(
        std::vector<LineVertex>& out,
        const glm::vec3& lo,
        const glm::vec3& hi,
        std::array<std::uint8_t, 4> rgba);

    SDL_GPUDevice* device_ = nullptr;
    bool initialized_ = false;
    SDL_GPUTextureFormat depth_format_ = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;

    SDL_GPUGraphicsPipeline* pipeline_opaque_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_cutout_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_translucent_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_lines_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_lines_xray_ = nullptr;

    SDL_GPUSampler* nearest_sampler_ = nullptr;

    SDL_GPUTexture* color_target_ = nullptr;
    SDL_GPUTexture* depth_target_ = nullptr;
    std::uint32_t target_w_ = 0;
    std::uint32_t target_h_ = 0;

    SDL_GPUTexture* atlas_texture_ = nullptr;
    GpuBucketBuffers bucket_opaque_{};
    GpuBucketBuffers bucket_cutout_{};
    GpuBucketBuffers bucket_translucent_{};
    UploadedSceneStats scene_stats_{};

    SDL_GPUTexture* map_2d_texture_ = nullptr;
    int map_2d_width_ = 0;
    int map_2d_height_ = 0;

    SDL_GPUBuffer* lines_vb_ = nullptr;
    SDL_GPUTransferBuffer* lines_tb_ = nullptr;
    std::size_t lines_capacity_ = 0;
};

} // namespace mmep::render
