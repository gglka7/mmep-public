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
#include <map>
#include <span>
#include <vector>

namespace mmep::render {

enum class GhostPreviewKind : std::uint8_t {
    None         = 0,
    BlockBox     = 1, // Одиночный блок (постановка/удаление)
    CubeBrush    = 2, // Кубическая кисть (центр + радиус)
    SphereBrush  = 3, // Сферическая кисть / Сглаживание / Биом (3 ортогональных круга)
    ClipboardBox = 4, // Штамп вставки буфера / .schem (бокс WxHxL + стрелка ориентации)
};

struct GhostPreviewParams {
    GhostPreviewKind kind = GhostPreviewKind::None;
    world::BlockPos center{0, 0, 0};
    int radius = 0;
    glm::ivec3 box_size{1, 1, 1};
    int orientation_turns = 0; // 0=North(-Z), 1=East(+X), 2=South(+Z), 3=West(-X)
    bool has_hit_face = false;
    world::BlockPos hit_block{0, 0, 0};
    glm::ivec3 hit_normal{0, 1, 0};
    std::array<float, 4> color = {0.36f, 0.86f, 0.68f, 0.95f};
};

struct RenderFrameParams {
    const Camera* camera = nullptr;
    world::BlockPos selection_min{-16, 60, -16};
    world::BlockPos selection_max{16, 96, 16};
    world::BlockPos cursor_block{0, 64, 0};

    bool show_grid = true;
    bool show_selection_box = true;
    bool show_selection_handles = false;
    int highlighted_selection_face = -1; // 0=-X, 1=+X, 2=-Y, 3=+Y, 4=-Z, 5=+Z
    bool show_cursor_box = true;
    bool enable_fog = false;
    bool use_mipmaps = true;
    bool enable_msaa = true;
    float fog_start = 280.0f;
    float fog_end = 1280.0f;

    // Опциональная обрезка 3D-рендера строго по боксу [clip_min..clip_max] (для HD PNG SelectionBox)
    bool clip_to_box = false;
    world::BlockPos clip_min{0, 0, 0};
    world::BlockPos clip_max{0, 0, 0};

    GhostPreviewParams ghost_preview{};

    // Оверлей границы мира (World Border) в 3D (отсекается вокруг камеры для точной double-precision отрисовки даже на ±30M)
    struct WorldBorderOverlay {
        bool show = false;
        double center_x = 0.0;
        double center_z = 0.0;
        double size = world::kMinecraftWorldBorderDefaultSize;
        double min_y = -64.0;
        double max_y = 320.0;
    };
    WorldBorderOverlay world_border_overlay{};

    // Маркеры игроков мира в 3D («летающие головы» + направление взгляда)
    struct PlayerMarkerOverlay {
        double x = 0.0;
        double y = 64.0;
        double z = 0.0;
        float yaw_deg = 0.0f;   // Minecraft yaw (0=+Z South, 90=-X West, 180=-Z North, -90=+X East)
        float pitch_deg = 0.0f;
        bool is_singleplayer = false;
    };
    bool show_player_markers = true;
    std::vector<PlayerMarkerOverlay> player_markers;

    std::array<float, 4> clear_color = {0.098f, 0.110f, 0.133f, 1.0f}; // Студийный графит
    std::array<float, 4> accent_color = {0.851f, 0.510f, 0.169f, 1.0f};
};

struct UploadedSceneStats {
    bool has_scene = false;
    world::BlockPos origin{0, 0, 0};
    bool has_geometry_bounds = false;
    world::BlockPos geometry_min{0, 0, 0};
    world::BlockPos geometry_max{0, 0, 0};
    int atlas_width = 0;
    int atlas_height = 0;
    std::size_t texture_count = 0;
    std::size_t chunk_count = 0;
    std::size_t lod_bucket_count = 0;
    std::size_t visible_chunks_last_frame = 0;
    std::size_t opaque_triangles = 0;
    std::size_t cutout_triangles = 0;
    std::size_t translucent_triangles = 0;
    std::size_t lod_triangles = 0;
    std::size_t gpu_geometry_bytes = 0;
};

// Автономный SDL_GPU воксельный рендерер (Vulkan SPIR-V и Direct3D 12 DXIL).
// Рендерит 3D-мир и 3D-оверлеи в оффскрин RGBA8 текстуру для вывода в ImGui::Image.
class VoxelRenderer {
public:
    VoxelRenderer() = default;
    ~VoxelRenderer();

    VoxelRenderer(const VoxelRenderer&) = delete;
    VoxelRenderer& operator=(const VoxelRenderer&) = delete;

    [[nodiscard]] static SDL_GPUShaderFormat embedded_shader_formats() noexcept;

    [[nodiscard]] io::Result<bool> init(SDL_GPUDevice* device);
    void shutdown();

    [[nodiscard]] bool is_initialized() const noexcept { return initialized_; }

    // Вызывать ДО ImGui::NewFrame(), чтобы color_texture() не пересоздавалась во время построения DrawData.
    void resize_if_needed(std::uint32_t width, std::uint32_t height);

    [[nodiscard]] SDL_GPUTexture* color_texture() const noexcept { return color_target_; }
    [[nodiscard]] std::uint32_t target_width() const noexcept { return target_w_; }
    [[nodiscard]] std::uint32_t target_height() const noexcept { return target_h_; }

    // Инициализирует пустую стриминговую сцену с фиксированным динамическим атласом (2048x2048).
    [[nodiscard]] io::Result<bool> init_streaming_scene(
        int atlas_w,
        int atlas_h,
        std::span<const std::uint8_t> initial_rgba,
        world::BlockPos bounds_origin);
    // Обновляет только изменённые строки текстурного атласа на GPU (без пересоздания текстуры).
    [[nodiscard]] io::Result<bool> update_atlas_rows(
        int y_start,
        int y_height,
        std::span<const std::uint8_t> rgba_rows,
        std::size_t texture_count);
    // Инкрементально обновляет или добавляет GPU-буферы указанных чанков без пересборки атласа.
    [[nodiscard]] io::Result<bool> update_chunks(const std::vector<PackedChunkMesh>& updated_chunks);
    // Выгружает указанные дальние чанки из VRAM (для удержания бюджета памяти).
    void remove_chunks(const std::vector<world::ChunkPos>& chunks_to_remove);
    [[nodiscard]] bool has_chunk(world::ChunkPos pos) const noexcept;
    // Инкрементально обновляет супер-чанки дальнего LOD (4x4 чанков в одном draw call).
    [[nodiscard]] io::Result<bool> update_lod_chunks(const std::vector<PackedChunkMesh>& updated_lod_chunks);
    void remove_lod_chunks(const std::vector<world::ChunkPos>& lod_keys_to_remove);
    void clear_lod_chunks();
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

    // Оффскрин HD-рендер сцены в произвольное разрешение (до 8192x8192) с выгрузкой RGBA8 в RAM.
    // Подходит для HD-скриншотов 2.5D Indev (в том числе с прозрачным фоном clear_color.a == 0).
    [[nodiscard]] io::Result<std::vector<std::uint8_t>> render_offscreen_rgba(
        std::uint32_t width,
        std::uint32_t height,
        const RenderFrameParams& params);

private:
    struct GpuBucketBuffers {
        SDL_GPUBuffer* vertex_buffer = nullptr;
        SDL_GPUBuffer* index_buffer = nullptr;
        std::uint32_t index_count = 0;
        std::size_t gpu_bytes = 0;
    };

    struct ChunkGpuBuckets {
        world::BlockPos origin{0, 0, 0};
        bool has_bounds = false;
        world::BlockPos bounds_min{0, 0, 0};
        world::BlockPos bounds_max{0, 0, 0};
        GpuBucketBuffers opaque{};
        GpuBucketBuffers cutout{};
        GpuBucketBuffers translucent{};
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
        glm::vec4 clip_min;
        glm::vec4 clip_max;
    };

    struct LinesVertUniforms {
        glm::mat4 view_proj;
        glm::vec4 offset;
    };

    void release_bucket(GpuBucketBuffers& bucket);
    void release_chunk_buckets(ChunkGpuBuckets& chunk);
    void recompute_scene_triangle_stats() noexcept;
    void release_targets();
    [[nodiscard]] bool upload_bucket(
        SDL_GPUCommandBuffer* cmd,
        SDL_GPUCopyPass* copy_pass,
        const GpuBucketMesh& src,
        GpuBucketBuffers& dst,
        std::vector<SDL_GPUTransferBuffer*>& temp_transfers);

    void ensure_line_buffers(std::size_t required_vertices);
    [[nodiscard]] bool render_into_targets(
        SDL_GPUCommandBuffer* cmd,
        SDL_GPUTexture* color_tex,
        SDL_GPUTexture* depth_tex,
        std::uint32_t width,
        std::uint32_t height,
        const RenderFrameParams& params,
        SDL_GPUTexture* msaa_color_tex = nullptr,
        SDL_GPUTexture* msaa_depth_tex = nullptr);
    static void append_box_edges(
        std::vector<LineVertex>& out,
        const glm::vec3& lo,
        const glm::vec3& hi,
        std::array<std::uint8_t, 4> rgba);
    static void append_hit_face_quad(
        std::vector<LineVertex>& out,
        const glm::vec3& block_lo,
        const glm::ivec3& normal,
        std::array<std::uint8_t, 4> rgba);
    static void append_sphere_circles(
        std::vector<LineVertex>& out,
        const glm::vec3& center,
        float radius,
        std::array<std::uint8_t, 4> rgba);

    SDL_GPUDevice* device_ = nullptr;
    bool initialized_ = false;
    bool msaa_4x_supported_ = false;
    bool msaa_alloc_failed_ = false;
    SDL_GPUTextureFormat depth_format_ = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;

    SDL_GPUGraphicsPipeline* pipeline_opaque_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_cutout_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_translucent_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_lines_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_lines_xray_ = nullptr;

    SDL_GPUGraphicsPipeline* pipeline_opaque_msaa_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_cutout_msaa_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_translucent_msaa_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_lines_msaa_ = nullptr;
    SDL_GPUGraphicsPipeline* pipeline_lines_xray_msaa_ = nullptr;

    SDL_GPUSampler* nearest_sampler_ = nullptr;
    SDL_GPUSampler* mipmapped_sampler_ = nullptr;

    SDL_GPUTexture* color_target_ = nullptr;
    SDL_GPUTexture* depth_target_ = nullptr;
    SDL_GPUTexture* msaa_color_target_ = nullptr;
    SDL_GPUTexture* msaa_depth_target_ = nullptr;
    std::uint32_t target_w_ = 0;
    std::uint32_t target_h_ = 0;

    SDL_GPUTexture* atlas_texture_ = nullptr;
    std::uint32_t atlas_mip_levels_ = 1;
    std::map<world::ChunkPos, ChunkGpuBuckets> chunk_buckets_;
    std::map<world::ChunkPos, ChunkGpuBuckets> lod_super_buckets_;
    UploadedSceneStats scene_stats_{};

    SDL_GPUTexture* map_2d_texture_ = nullptr;
    int map_2d_width_ = 0;
    int map_2d_height_ = 0;

    SDL_GPUBuffer* lines_vb_ = nullptr;
    SDL_GPUTransferBuffer* lines_tb_ = nullptr;
    std::size_t lines_capacity_ = 0;

    // Reusable per-frame visible bucket lists (zero heap reallocations during render loop)
    std::vector<const ChunkGpuBuckets*> vis_opaque_;
    std::vector<const ChunkGpuBuckets*> vis_cutout_;
    std::vector<std::pair<double, const ChunkGpuBuckets*>> vis_translucent_;
};

} // namespace mmep::render
