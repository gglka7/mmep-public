// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 MMEP Contributors

#include "mmep/render/voxel_renderer.hpp"

#include "mmep_render_shaders.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace mmep::render {

namespace {

constexpr SDL_GPUTextureFormat kColorTargetFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;

std::array<std::uint8_t, 4> float4_to_rgba8(const std::array<float, 4>& c, float alpha_scale = 1.0f) noexcept {
    auto to_u8 = [](float v) -> std::uint8_t {
        return static_cast<std::uint8_t>(std::clamp(std::lround(v * 255.0f), 0L, 255L));
    };
    return {to_u8(c[0]), to_u8(c[1]), to_u8(c[2]), to_u8(c[3] * alpha_scale)};
}

SDL_GPUShader* create_shader_from_embedded(
    SDL_GPUDevice* device,
    SDL_GPUShaderStage stage,
    std::span<const std::uint8_t> spv,
    std::span<const std::uint8_t> dxil,
    std::span<const std::uint8_t> msl,
    std::uint32_t num_samplers,
    std::uint32_t num_uniform_buffers) {
    const SDL_GPUShaderFormat supported = SDL_GetGPUShaderFormats(device);

    SDL_GPUShaderFormat chosen_format = SDL_GPU_SHADERFORMAT_INVALID;
    std::span<const std::uint8_t> code{};
    const char* entrypoint = "main";

    if ((supported & SDL_GPU_SHADERFORMAT_SPIRV) != 0 && !spv.empty()) {
        chosen_format = SDL_GPU_SHADERFORMAT_SPIRV;
        code = spv;
    } else if ((supported & SDL_GPU_SHADERFORMAT_DXIL) != 0 && !dxil.empty()) {
        chosen_format = SDL_GPU_SHADERFORMAT_DXIL;
        code = dxil;
    } else if ((supported & SDL_GPU_SHADERFORMAT_MSL) != 0 && !msl.empty()) {
        chosen_format = SDL_GPU_SHADERFORMAT_MSL;
        code = msl;
        entrypoint = "main0";
    } else {
        return nullptr;
    }

    SDL_GPUShaderCreateInfo info{};
    info.code_size = code.size();
    info.code = code.data();
    info.entrypoint = entrypoint;
    info.format = chosen_format;
    info.stage = stage;
    info.num_samplers = num_samplers;
    info.num_storage_textures = 0;
    info.num_storage_buffers = 0;
    info.num_uniform_buffers = num_uniform_buffers;

    return SDL_CreateGPUShader(device, &info);
}

} // namespace

SDL_GPUShaderFormat VoxelRenderer::embedded_shader_formats() noexcept {
    SDL_GPUShaderFormat formats = SDL_GPU_SHADERFORMAT_INVALID;
    if (!shaders::kVoxelVertSpv.empty() && !shaders::kVoxelFragSpv.empty() &&
        !shaders::kLinesVertSpv.empty() && !shaders::kLinesFragSpv.empty()) {
        formats |= SDL_GPU_SHADERFORMAT_SPIRV;
    }
    if (!shaders::kVoxelVertDxil.empty() && !shaders::kVoxelFragDxil.empty() &&
        !shaders::kLinesVertDxil.empty() && !shaders::kLinesFragDxil.empty()) {
        // Include DXBC alongside DXIL because Dear ImGui's SDL_GPU3 backend submits DXBC shaders on Direct3D 12.
        formats |= SDL_GPU_SHADERFORMAT_DXIL | SDL_GPU_SHADERFORMAT_DXBC;
    }
    if (!shaders::kVoxelVertMsl.empty() && !shaders::kVoxelFragMsl.empty() &&
        !shaders::kLinesVertMsl.empty() && !shaders::kLinesFragMsl.empty()) {
        formats |= SDL_GPU_SHADERFORMAT_MSL;
    }
    return formats;
}

VoxelRenderer::~VoxelRenderer() {
    shutdown();
}

io::Result<bool> VoxelRenderer::init(SDL_GPUDevice* device) {
    if (device == nullptr) {
        return io::make_error("SDL_GPUDevice is null");
    }
    shutdown();
    device_ = device;

    if (SDL_GPUTextureSupportsFormat(
            device_,
            SDL_GPU_TEXTUREFORMAT_D32_FLOAT,
            SDL_GPU_TEXTURETYPE_2D,
            SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
        depth_format_ = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
    } else {
        depth_format_ = SDL_GPU_TEXTUREFORMAT_D24_UNORM;
    }

    SDL_GPUShader* voxel_vs = create_shader_from_embedded(
        device_,
        SDL_GPU_SHADERSTAGE_VERTEX,
        shaders::kVoxelVertSpv,
        shaders::kVoxelVertDxil,
        shaders::kVoxelVertMsl,
        0,
        1);
    SDL_GPUShader* voxel_fs = create_shader_from_embedded(
        device_,
        SDL_GPU_SHADERSTAGE_FRAGMENT,
        shaders::kVoxelFragSpv,
        shaders::kVoxelFragDxil,
        shaders::kVoxelFragMsl,
        1,
        1);
    SDL_GPUShader* lines_vs = create_shader_from_embedded(
        device_,
        SDL_GPU_SHADERSTAGE_VERTEX,
        shaders::kLinesVertSpv,
        shaders::kLinesVertDxil,
        shaders::kLinesVertMsl,
        0,
        1);
    SDL_GPUShader* lines_fs = create_shader_from_embedded(
        device_,
        SDL_GPU_SHADERSTAGE_FRAGMENT,
        shaders::kLinesFragSpv,
        shaders::kLinesFragDxil,
        shaders::kLinesFragMsl,
        0,
        0);

    auto release_temp_shaders = [&]() {
        if (voxel_vs != nullptr) {
            SDL_ReleaseGPUShader(device_, voxel_vs);
        }
        if (voxel_fs != nullptr) {
            SDL_ReleaseGPUShader(device_, voxel_fs);
        }
        if (lines_vs != nullptr) {
            SDL_ReleaseGPUShader(device_, lines_vs);
        }
        if (lines_fs != nullptr) {
            SDL_ReleaseGPUShader(device_, lines_fs);
        }
    };

    if (voxel_vs == nullptr || voxel_fs == nullptr || lines_vs == nullptr || lines_fs == nullptr) {
        release_temp_shaders();
        shutdown();
        return io::make_error(
            std::string("Failed to create SDL_GPU shaders for active driver: ") + SDL_GetError());
    }

    // 1. Vertex input описания для вокселей (36 байт)
    SDL_GPUVertexBufferDescription voxel_vb_desc{};
    voxel_vb_desc.slot = 0;
    voxel_vb_desc.pitch = sizeof(GpuVoxelVertex);
    voxel_vb_desc.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

    SDL_GPUVertexAttribute voxel_attrs[4]{};
    voxel_attrs[0].location = 0;
    voxel_attrs[0].buffer_slot = 0;
    voxel_attrs[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    voxel_attrs[0].offset = 0;

    voxel_attrs[1].location = 1;
    voxel_attrs[1].buffer_slot = 0;
    voxel_attrs[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    voxel_attrs[1].offset = 12;

    voxel_attrs[2].location = 2;
    voxel_attrs[2].buffer_slot = 0;
    voxel_attrs[2].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
    voxel_attrs[2].offset = 24;

    voxel_attrs[3].location = 3;
    voxel_attrs[3].buffer_slot = 0;
    voxel_attrs[3].format = SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM;
    voxel_attrs[3].offset = 32;

    SDL_GPUColorTargetDescription color_opaque_desc{};
    color_opaque_desc.format = kColorTargetFormat;

    SDL_GPUColorTargetDescription color_blend_desc{};
    color_blend_desc.format = kColorTargetFormat;
    color_blend_desc.blend_state.enable_blend = true;
    color_blend_desc.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    color_blend_desc.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    color_blend_desc.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
    color_blend_desc.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    color_blend_desc.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    color_blend_desc.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;

    SDL_GPUGraphicsPipelineCreateInfo base_voxel{};
    base_voxel.vertex_shader = voxel_vs;
    base_voxel.fragment_shader = voxel_fs;
    base_voxel.vertex_input_state.vertex_buffer_descriptions = &voxel_vb_desc;
    base_voxel.vertex_input_state.num_vertex_buffers = 1;
    base_voxel.vertex_input_state.vertex_attributes = voxel_attrs;
    base_voxel.vertex_input_state.num_vertex_attributes = 4;
    base_voxel.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    base_voxel.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    base_voxel.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    base_voxel.rasterizer_state.enable_depth_clip = true;
    base_voxel.depth_stencil_state.enable_depth_test = true;
    base_voxel.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_GREATER_OR_EQUAL; // Reverse-Z
    base_voxel.target_info.num_color_targets = 1;
    base_voxel.target_info.has_depth_stencil_target = true;
    base_voxel.target_info.depth_stencil_format = depth_format_;

    // Pipeline Opaque
    base_voxel.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_BACK;
    base_voxel.depth_stencil_state.enable_depth_write = true;
    base_voxel.target_info.color_target_descriptions = &color_opaque_desc;
    pipeline_opaque_ = SDL_CreateGPUGraphicsPipeline(device_, &base_voxel);

    // Pipeline Cutout (backface culling ON как в ванильном Minecraft: чистая объёмная листва без внутренней каши;
    // тонкие растения cross/vine/lily_pad уже имеют обе грани в JSON-моделях)
    base_voxel.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_BACK;
    base_voxel.depth_stencil_state.enable_depth_write = true;
    base_voxel.target_info.color_target_descriptions = &color_opaque_desc;
    pipeline_cutout_ = SDL_CreateGPUGraphicsPipeline(device_, &base_voxel);

    // Pipeline Translucent (backface culling ON как в RenderType.translucent() Minecraft —
    // исключает двойное смешивание задних граней стеклянных панелей и водопадов;
    // чанки сортируются back-to-front перед отрисовкой)
    base_voxel.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_BACK;
    base_voxel.depth_stencil_state.enable_depth_write = false;
    base_voxel.target_info.color_target_descriptions = &color_blend_desc;
    pipeline_translucent_ = SDL_CreateGPUGraphicsPipeline(device_, &base_voxel);

    // 2. Пайплайны 3D-линий (сетка, рамка выделения, курсор)
    SDL_GPUVertexBufferDescription lines_vb_desc{};
    lines_vb_desc.slot = 0;
    lines_vb_desc.pitch = sizeof(LineVertex);
    lines_vb_desc.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

    SDL_GPUVertexAttribute lines_attrs[2]{};
    lines_attrs[0].location = 0;
    lines_attrs[0].buffer_slot = 0;
    lines_attrs[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
    lines_attrs[0].offset = 0;

    lines_attrs[1].location = 1;
    lines_attrs[1].buffer_slot = 0;
    lines_attrs[1].format = SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM;
    lines_attrs[1].offset = 12;

    SDL_GPUGraphicsPipelineCreateInfo lines_info{};
    lines_info.vertex_shader = lines_vs;
    lines_info.fragment_shader = lines_fs;
    lines_info.vertex_input_state.vertex_buffer_descriptions = &lines_vb_desc;
    lines_info.vertex_input_state.num_vertex_buffers = 1;
    lines_info.vertex_input_state.vertex_attributes = lines_attrs;
    lines_info.vertex_input_state.num_vertex_attributes = 2;
    lines_info.primitive_type = SDL_GPU_PRIMITIVETYPE_LINELIST;
    lines_info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    lines_info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    lines_info.rasterizer_state.enable_depth_clip = true;
    lines_info.depth_stencil_state.enable_depth_test = true;
    lines_info.depth_stencil_state.enable_depth_write = false;
    lines_info.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
    lines_info.target_info.num_color_targets = 1;
    lines_info.target_info.color_target_descriptions = &color_blend_desc;
    lines_info.target_info.has_depth_stencil_target = true;
    lines_info.target_info.depth_stencil_format = depth_format_;
    pipeline_lines_ = SDL_CreateGPUGraphicsPipeline(device_, &lines_info);

    // X-Ray проход для линий выделения сквозь стены
    lines_info.depth_stencil_state.enable_depth_test = false;
    pipeline_lines_xray_ = SDL_CreateGPUGraphicsPipeline(device_, &lines_info);

    // Опциональные MSAA 4x + Alpha-to-Coverage пайплайны (проверяем поддержку 4x для color + D32_FLOAT depth,
    // что также безопасно обходит баг Intel Iris Xe D3D12 #16124 с D24S8 MSAA)
    msaa_4x_supported_ =
        SDL_GPUTextureSupportsSampleCount(device_, kColorTargetFormat, SDL_GPU_SAMPLECOUNT_4) &&
        SDL_GPUTextureSupportsSampleCount(device_, depth_format_, SDL_GPU_SAMPLECOUNT_4);
    if (msaa_4x_supported_) {
        SDL_GPUGraphicsPipelineCreateInfo msaa_voxel = base_voxel;
        msaa_voxel.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_4;
        msaa_voxel.multisample_state.enable_alpha_to_coverage = false;

        msaa_voxel.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_BACK;
        msaa_voxel.depth_stencil_state.enable_depth_write = true;
        msaa_voxel.target_info.color_target_descriptions = &color_opaque_desc;
        pipeline_opaque_msaa_ = SDL_CreateGPUGraphicsPipeline(device_, &msaa_voxel);

        // Cutout MSAA 4x + Alpha-to-Coverage: антиалиасинг краёв листвы/травы без ряби и потемнения.
        // Маска записи RGB (без Alpha) сохраняет alpha=1.0 непрозрачного фона в 3D-вьюпорте,
        // чтобы сквозь листву никогда не просвечивал фон окна ImGui!
        SDL_GPUColorTargetDescription color_cutout_msaa_desc = color_opaque_desc;
        color_cutout_msaa_desc.blend_state.enable_color_write_mask = true;
        color_cutout_msaa_desc.blend_state.color_write_mask =
            SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B;
        msaa_voxel.target_info.color_target_descriptions = &color_cutout_msaa_desc;
        msaa_voxel.multisample_state.enable_alpha_to_coverage = true;
        pipeline_cutout_msaa_ = SDL_CreateGPUGraphicsPipeline(device_, &msaa_voxel);

        msaa_voxel.multisample_state.enable_alpha_to_coverage = false;
        msaa_voxel.depth_stencil_state.enable_depth_write = false;
        msaa_voxel.target_info.color_target_descriptions = &color_blend_desc;
        pipeline_translucent_msaa_ = SDL_CreateGPUGraphicsPipeline(device_, &msaa_voxel);

        SDL_GPUGraphicsPipelineCreateInfo msaa_lines = lines_info;
        msaa_lines.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_4;
        msaa_lines.depth_stencil_state.enable_depth_test = true;
        pipeline_lines_msaa_ = SDL_CreateGPUGraphicsPipeline(device_, &msaa_lines);

        msaa_lines.depth_stencil_state.enable_depth_test = false;
        pipeline_lines_xray_msaa_ = SDL_CreateGPUGraphicsPipeline(device_, &msaa_lines);

        if (pipeline_opaque_msaa_ == nullptr ||
            pipeline_cutout_msaa_ == nullptr ||
            pipeline_translucent_msaa_ == nullptr ||
            pipeline_lines_msaa_ == nullptr ||
            pipeline_lines_xray_msaa_ == nullptr) {
            if (pipeline_opaque_msaa_) { SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_opaque_msaa_); pipeline_opaque_msaa_ = nullptr; }
            if (pipeline_cutout_msaa_) { SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_cutout_msaa_); pipeline_cutout_msaa_ = nullptr; }
            if (pipeline_translucent_msaa_) { SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_translucent_msaa_); pipeline_translucent_msaa_ = nullptr; }
            if (pipeline_lines_msaa_) { SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_lines_msaa_); pipeline_lines_msaa_ = nullptr; }
            if (pipeline_lines_xray_msaa_) { SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_lines_xray_msaa_); pipeline_lines_xray_msaa_ = nullptr; }
            msaa_4x_supported_ = false;
        }
    }

    release_temp_shaders();

    SDL_GPUSamplerCreateInfo sampler_info{};
    sampler_info.min_filter = SDL_GPU_FILTER_NEAREST;
    sampler_info.mag_filter = SDL_GPU_FILTER_NEAREST;
    sampler_info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sampler_info.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler_info.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler_info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler_info.min_lod = 0.0f;
    sampler_info.max_lod = 0.0f;
    sampler_info.enable_anisotropy = false;
    sampler_info.max_anisotropy = 1.0f;
    nearest_sampler_ = SDL_CreateGPUSampler(device_, &sampler_info);

    // Чёткие пиксели вблизи (mag = NEAREST) + 4-уровневые trilinear-мипмапы (0..3).
    // КРИТИЧНО для Direct3D 12: D3D12_FILTER запрещает комбинацию MAG_POINT + ANISOTROPIC (SDL3 выдаёт
    // невалидный код 0x51 -> NVIDIA D3D12 снимает устройство с DXGI_ERROR_INVALID_CALL 0x887A0001!).
    // Поэтому 2x анизотропию включаем только на Vulkan/Metal; на D3D12 используем валидный 0x11
    // (MIN_LINEAR_MAG_POINT_MIP_LINEAR) без анизотропии.
    const char* active_gpu_driver = SDL_GetGPUDeviceDriver(device_);
    const bool is_d3d12 =
        (active_gpu_driver != nullptr && std::string_view(active_gpu_driver) == "direct3d12");

    SDL_GPUSamplerCreateInfo mip_sampler_info{};
    mip_sampler_info.min_filter = SDL_GPU_FILTER_LINEAR;
    mip_sampler_info.mag_filter = SDL_GPU_FILTER_NEAREST;
    mip_sampler_info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
    mip_sampler_info.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    mip_sampler_info.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    mip_sampler_info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    mip_sampler_info.min_lod = 0.0f;
    mip_sampler_info.max_lod = 3.0f;
    mip_sampler_info.enable_anisotropy = !is_d3d12;
    mip_sampler_info.max_anisotropy = is_d3d12 ? 1.0f : 2.0f;
    mipmapped_sampler_ = SDL_CreateGPUSampler(device_, &mip_sampler_info);

    if (pipeline_opaque_ == nullptr ||
        pipeline_cutout_ == nullptr ||
        pipeline_translucent_ == nullptr ||
        pipeline_lines_ == nullptr ||
        pipeline_lines_xray_ == nullptr ||
        nearest_sampler_ == nullptr ||
        mipmapped_sampler_ == nullptr) {
        shutdown();
        return io::make_error(
            std::string("Failed to create SDL_GPU pipelines/sampler: ") + SDL_GetError());
    }

    initialized_ = true;
    return true;
}

void VoxelRenderer::shutdown() {
    if (device_ == nullptr) {
        return;
    }

    clear_scene();
    clear_map_2d();
    release_targets();

    if (lines_vb_ != nullptr) {
        SDL_ReleaseGPUBuffer(device_, lines_vb_);
        lines_vb_ = nullptr;
    }
    if (lines_tb_ != nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, lines_tb_);
        lines_tb_ = nullptr;
    }
    lines_capacity_ = 0;

    if (nearest_sampler_ != nullptr) {
        SDL_ReleaseGPUSampler(device_, nearest_sampler_);
        nearest_sampler_ = nullptr;
    }
    if (mipmapped_sampler_ != nullptr) {
        SDL_ReleaseGPUSampler(device_, mipmapped_sampler_);
        mipmapped_sampler_ = nullptr;
    }
    if (pipeline_opaque_ != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_opaque_);
        pipeline_opaque_ = nullptr;
    }
    if (pipeline_cutout_ != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_cutout_);
        pipeline_cutout_ = nullptr;
    }
    if (pipeline_translucent_ != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_translucent_);
        pipeline_translucent_ = nullptr;
    }
    if (pipeline_lines_ != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_lines_);
        pipeline_lines_ = nullptr;
    }
    if (pipeline_lines_xray_ != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_lines_xray_);
        pipeline_lines_xray_ = nullptr;
    }
    if (pipeline_opaque_msaa_ != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_opaque_msaa_);
        pipeline_opaque_msaa_ = nullptr;
    }
    if (pipeline_cutout_msaa_ != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_cutout_msaa_);
        pipeline_cutout_msaa_ = nullptr;
    }
    if (pipeline_translucent_msaa_ != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_translucent_msaa_);
        pipeline_translucent_msaa_ = nullptr;
    }
    if (pipeline_lines_msaa_ != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_lines_msaa_);
        pipeline_lines_msaa_ = nullptr;
    }
    if (pipeline_lines_xray_msaa_ != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(device_, pipeline_lines_xray_msaa_);
        pipeline_lines_xray_msaa_ = nullptr;
    }

    device_ = nullptr;
    initialized_ = false;
    msaa_4x_supported_ = false;
}

void VoxelRenderer::release_bucket(GpuBucketBuffers& bucket) {
    if (device_ == nullptr) {
        return;
    }
    if (bucket.vertex_buffer != nullptr) {
        SDL_ReleaseGPUBuffer(device_, bucket.vertex_buffer);
        bucket.vertex_buffer = nullptr;
    }
    if (bucket.index_buffer != nullptr) {
        SDL_ReleaseGPUBuffer(device_, bucket.index_buffer);
        bucket.index_buffer = nullptr;
    }
    bucket.index_count = 0;
    bucket.gpu_bytes = 0;
}

void VoxelRenderer::release_chunk_buckets(ChunkGpuBuckets& chunk) {
    release_bucket(chunk.opaque);
    release_bucket(chunk.cutout);
    release_bucket(chunk.translucent);
}

void VoxelRenderer::recompute_scene_triangle_stats() noexcept {
    scene_stats_.chunk_count = chunk_buckets_.size();
    scene_stats_.lod_bucket_count = lod_super_buckets_.size();
    scene_stats_.opaque_triangles = 0;
    scene_stats_.cutout_triangles = 0;
    scene_stats_.translucent_triangles = 0;
    scene_stats_.lod_triangles = 0;
    scene_stats_.gpu_geometry_bytes = 0;
    scene_stats_.has_geometry_bounds = false;
    scene_stats_.geometry_min = {0, 0, 0};
    scene_stats_.geometry_max = {0, 0, 0};

    auto accumulate_bounds = [&](const ChunkGpuBuckets& cb, std::size_t chunk_tris) {
        if (cb.has_bounds && chunk_tris > 0) {
            if (!scene_stats_.has_geometry_bounds) {
                scene_stats_.has_geometry_bounds = true;
                scene_stats_.geometry_min = cb.bounds_min;
                scene_stats_.geometry_max = cb.bounds_max;
            } else {
                scene_stats_.geometry_min.x = std::min(scene_stats_.geometry_min.x, cb.bounds_min.x);
                scene_stats_.geometry_min.y = std::min(scene_stats_.geometry_min.y, cb.bounds_min.y);
                scene_stats_.geometry_min.z = std::min(scene_stats_.geometry_min.z, cb.bounds_min.z);
                scene_stats_.geometry_max.x = std::max(scene_stats_.geometry_max.x, cb.bounds_max.x);
                scene_stats_.geometry_max.y = std::max(scene_stats_.geometry_max.y, cb.bounds_max.y);
                scene_stats_.geometry_max.z = std::max(scene_stats_.geometry_max.z, cb.bounds_max.z);
            }
        }
    };

    for (const auto& [cpos, cb] : chunk_buckets_) {
        (void)cpos;
        const std::size_t chunk_tris =
            (cb.opaque.index_count + cb.cutout.index_count + cb.translucent.index_count) / 3;
        scene_stats_.opaque_triangles += cb.opaque.index_count / 3;
        scene_stats_.cutout_triangles += cb.cutout.index_count / 3;
        scene_stats_.translucent_triangles += cb.translucent.index_count / 3;
        scene_stats_.gpu_geometry_bytes +=
            cb.opaque.gpu_bytes + cb.cutout.gpu_bytes + cb.translucent.gpu_bytes;
        accumulate_bounds(cb, chunk_tris);
    }
    for (const auto& [lpos, cb] : lod_super_buckets_) {
        (void)lpos;
        const std::size_t lod_tris =
            (cb.opaque.index_count + cb.cutout.index_count + cb.translucent.index_count) / 3;
        scene_stats_.opaque_triangles += cb.opaque.index_count / 3;
        scene_stats_.cutout_triangles += cb.cutout.index_count / 3;
        scene_stats_.translucent_triangles += cb.translucent.index_count / 3;
        scene_stats_.lod_triangles += lod_tris;
        scene_stats_.gpu_geometry_bytes +=
            cb.opaque.gpu_bytes + cb.cutout.gpu_bytes + cb.translucent.gpu_bytes;
        accumulate_bounds(cb, lod_tris);
    }
}

void VoxelRenderer::release_targets() {
    if (device_ == nullptr) {
        return;
    }
    if (color_target_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, color_target_);
        color_target_ = nullptr;
    }
    if (depth_target_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, depth_target_);
        depth_target_ = nullptr;
    }
    if (msaa_color_target_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, msaa_color_target_);
        msaa_color_target_ = nullptr;
    }
    if (msaa_depth_target_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, msaa_depth_target_);
        msaa_depth_target_ = nullptr;
    }
    target_w_ = 0;
    target_h_ = 0;
    msaa_alloc_failed_ = false;
}

void VoxelRenderer::resize_if_needed(std::uint32_t width, std::uint32_t height) {
    if (!initialized_ || device_ == nullptr) {
        return;
    }
    const std::uint32_t clamped_w = std::clamp<std::uint32_t>(width, 1U, 8192U);
    const std::uint32_t clamped_h = std::clamp<std::uint32_t>(height, 1U, 8192U);
    if (color_target_ != nullptr && depth_target_ != nullptr &&
        target_w_ == clamped_w && target_h_ == clamped_h) {
        return;
    }

    release_targets();

    SDL_GPUTextureCreateInfo color_info{};
    color_info.type = SDL_GPU_TEXTURETYPE_2D;
    color_info.format = kColorTargetFormat;
    color_info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    color_info.width = clamped_w;
    color_info.height = clamped_h;
    color_info.layer_count_or_depth = 1;
    color_info.num_levels = 1;
    color_info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    color_target_ = SDL_CreateGPUTexture(device_, &color_info);

    SDL_GPUTextureCreateInfo depth_info{};
    depth_info.type = SDL_GPU_TEXTURETYPE_2D;
    depth_info.format = depth_format_;
    depth_info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    depth_info.width = clamped_w;
    depth_info.height = clamped_h;
    depth_info.layer_count_or_depth = 1;
    depth_info.num_levels = 1;
    depth_info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    depth_target_ = SDL_CreateGPUTexture(device_, &depth_info);

    if (color_target_ == nullptr || depth_target_ == nullptr) {
        release_targets();
        return;
    }

    // MSAA 4x targets are allocated lazily on first MSAA frame (saves VRAM and avoids unused D3D12 allocations)
    target_w_ = clamped_w;
    target_h_ = clamped_h;
}

bool VoxelRenderer::upload_bucket(
    SDL_GPUCommandBuffer* cmd,
    SDL_GPUCopyPass* copy_pass,
    const GpuBucketMesh& src,
    GpuBucketBuffers& dst,
    std::vector<SDL_GPUTransferBuffer*>& temp_transfers) {
    (void)cmd;
    if (src.vertices.empty() || src.indices.empty()) {
        return true;
    }

    const std::uint32_t vb_bytes = static_cast<std::uint32_t>(src.vertices.size() * sizeof(GpuVoxelVertex));
    const std::uint32_t ib_bytes = static_cast<std::uint32_t>(src.indices.size() * sizeof(std::uint32_t));

    SDL_GPUBufferCreateInfo vb_info{};
    vb_info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    vb_info.size = vb_bytes;
    dst.vertex_buffer = SDL_CreateGPUBuffer(device_, &vb_info);

    SDL_GPUBufferCreateInfo ib_info{};
    ib_info.usage = SDL_GPU_BUFFERUSAGE_INDEX;
    ib_info.size = ib_bytes;
    dst.index_buffer = SDL_CreateGPUBuffer(device_, &ib_info);

    if (dst.vertex_buffer == nullptr || dst.index_buffer == nullptr) {
        release_bucket(dst);
        return false;
    }

    SDL_GPUTransferBufferCreateInfo tb_info{};
    tb_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tb_info.size = vb_bytes + ib_bytes;
    SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &tb_info);
    if (tb == nullptr) {
        release_bucket(dst);
        return false;
    }
    temp_transfers.push_back(tb);

    auto* mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device_, tb, false));
    if (mapped == nullptr) {
        release_bucket(dst);
        return false;
    }
    std::memcpy(mapped, src.vertices.data(), vb_bytes);
    std::memcpy(mapped + vb_bytes, src.indices.data(), ib_bytes);
    SDL_UnmapGPUTransferBuffer(device_, tb);

    SDL_GPUTransferBufferLocation vb_src{tb, 0};
    SDL_GPUBufferRegion vb_dst{dst.vertex_buffer, 0, vb_bytes};
    SDL_UploadToGPUBuffer(copy_pass, &vb_src, &vb_dst, false);

    SDL_GPUTransferBufferLocation ib_src{tb, vb_bytes};
    SDL_GPUBufferRegion ib_dst{dst.index_buffer, 0, ib_bytes};
    SDL_UploadToGPUBuffer(copy_pass, &ib_src, &ib_dst, false);

    dst.index_count = static_cast<std::uint32_t>(src.indices.size());
    dst.gpu_bytes = static_cast<std::size_t>(vb_bytes) + static_cast<std::size_t>(ib_bytes);
    return true;
}

io::Result<bool> VoxelRenderer::update_chunks(const std::vector<PackedChunkMesh>& updated_chunks) {
    if (!initialized_ || device_ == nullptr) {
        return io::make_error("VoxelRenderer is not initialized");
    }
    if (!scene_stats_.has_scene || atlas_texture_ == nullptr) {
        return io::make_error("Cannot update chunks before initial scene upload");
    }
    if (updated_chunks.empty()) {
        return true;
    }

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
    if (cmd == nullptr) {
        return io::make_error(std::string("Failed to acquire GPU command buffer for chunk upload: ") + SDL_GetError());
    }
    SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(cmd);
    if (copy_pass == nullptr) {
        SDL_CancelGPUCommandBuffer(cmd);
        return io::make_error(std::string("Failed to begin GPU copy pass for chunk upload: ") + SDL_GetError());
    }

    std::vector<SDL_GPUTransferBuffer*> temp_transfers;
    std::vector<std::pair<world::ChunkPos, ChunkGpuBuckets>> staged;
    staged.reserve(updated_chunks.size());

    bool ok = true;
    std::optional<ChunkGpuBuckets> failed_chunk;
    for (const auto& cm : updated_chunks) {
        ChunkGpuBuckets gpu_chunk{};
        gpu_chunk.origin = cm.origin;
        gpu_chunk.has_bounds = cm.has_bounds;
        gpu_chunk.bounds_min = cm.bounds_min;
        gpu_chunk.bounds_max = cm.bounds_max;
        ok = upload_bucket(cmd, copy_pass, cm.opaque, gpu_chunk.opaque, temp_transfers) &&
             upload_bucket(cmd, copy_pass, cm.cutout, gpu_chunk.cutout, temp_transfers) &&
             upload_bucket(cmd, copy_pass, cm.translucent, gpu_chunk.translucent, temp_transfers);
        if (!ok) {
            failed_chunk = gpu_chunk;
            break;
        }
        staged.emplace_back(cm.chunk_pos, gpu_chunk);
    }

    SDL_EndGPUCopyPass(copy_pass);
    bool submitted = false;
    if (ok) {
        submitted = SDL_SubmitGPUCommandBuffer(cmd);
    } else {
        SDL_CancelGPUCommandBuffer(cmd);
    }

    for (SDL_GPUTransferBuffer* tb : temp_transfers) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
    }

    if (!ok || !submitted) {
        if (failed_chunk.has_value()) {
            release_chunk_buckets(*failed_chunk);
        }
        for (auto& [cpos, cb] : staged) {
            (void)cpos;
            release_chunk_buckets(cb);
        }
        return io::make_error(
            std::string("Failed to upload updated chunk buffers to GPU: ") + SDL_GetError());
    }

    for (auto& [cpos, cb] : staged) {
        if (auto it = chunk_buckets_.find(cpos); it != chunk_buckets_.end()) {
            release_chunk_buckets(it->second);
            it->second = cb;
        } else {
            chunk_buckets_.emplace(cpos, cb);
        }
    }

    recompute_scene_triangle_stats();
    return true;
}

io::Result<bool> VoxelRenderer::init_streaming_scene(
    int atlas_w,
    int atlas_h,
    std::span<const std::uint8_t> initial_rgba,
    world::BlockPos bounds_origin) {
    if (!initialized_ || device_ == nullptr) {
        return io::make_error("VoxelRenderer is not initialized");
    }
    if (atlas_w <= 0 || atlas_h <= 0 || atlas_w > 8192 || atlas_h > 8192) {
        return io::make_error("Invalid streaming atlas dimensions");
    }
    const std::size_t expected =
        static_cast<std::size_t>(atlas_w) * static_cast<std::size_t>(atlas_h) * 4ULL;
    if (initial_rgba.size() < expected) {
        return io::make_error("Streaming atlas initial RGBA buffer too small");
    }

    const std::uint32_t mip_levels =
        (atlas_w >= 8 && atlas_h >= 8 && (atlas_w % 8) == 0 && (atlas_h % 8) == 0) ? 4U : 1U;

    SDL_GPUTextureCreateInfo tex_info{};
    tex_info.type = SDL_GPU_TEXTURETYPE_2D;
    tex_info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    tex_info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    tex_info.width = static_cast<std::uint32_t>(atlas_w);
    tex_info.height = static_cast<std::uint32_t>(atlas_h);
    tex_info.layer_count_or_depth = 1;
    tex_info.num_levels = mip_levels;
    tex_info.sample_count = SDL_GPU_SAMPLECOUNT_1;

    SDL_GPUTexture* new_atlas = SDL_CreateGPUTexture(device_, &tex_info);
    if (new_atlas == nullptr) {
        return io::make_error(
            std::string("Failed to create streaming GPU atlas: ") + SDL_GetError());
    }

    // Строим пирамиду мип-уровней 0..mip_levels-1 с альфа-взвешенным бокс-фильтром (без просачивания тайлов)
    struct MipUpload {
        std::uint32_t level = 0;
        int w = 0;
        int h = 0;
        std::size_t offset = 0;
        std::vector<std::uint8_t> owned_bytes;
    };
    std::vector<MipUpload> mips;
    mips.reserve(mip_levels);
    std::size_t total_tb_bytes = expected;
    mips.push_back(MipUpload{0U, atlas_w, atlas_h, 0ULL, {}});

    const std::uint8_t* prev_ptr = initial_rgba.data();
    int prev_w = atlas_w;
    int prev_h = atlas_h;
    for (std::uint32_t lvl = 1; lvl < mip_levels; ++lvl) {
        auto down = downsample_atlas_mip_rgba(prev_ptr, prev_w, prev_h, (lvl >= 4U) ? 2 : 4);
        const int mw = std::max(1, prev_w / 2);
        const int mh = std::max(1, prev_h / 2);
        const std::size_t off = total_tb_bytes;
        total_tb_bytes += down.size();
        mips.push_back(MipUpload{lvl, mw, mh, off, std::move(down)});
        prev_ptr = mips.back().owned_bytes.data();
        prev_w = mw;
        prev_h = mh;
    }

    SDL_GPUTransferBufferCreateInfo tb_info{};
    tb_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tb_info.size = static_cast<std::uint32_t>(total_tb_bytes);
    SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &tb_info);
    if (tb == nullptr) {
        SDL_ReleaseGPUTexture(device_, new_atlas);
        return io::make_error(
            std::string("Failed to create streaming atlas transfer buffer: ") + SDL_GetError());
    }

    auto* mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device_, tb, false));
    if (mapped == nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTexture(device_, new_atlas);
        return io::make_error("Failed to map streaming atlas transfer buffer");
    }
    std::memcpy(mapped, initial_rgba.data(), expected);
    for (std::size_t i = 1; i < mips.size(); ++i) {
        std::memcpy(mapped + mips[i].offset, mips[i].owned_bytes.data(), mips[i].owned_bytes.size());
    }
    SDL_UnmapGPUTransferBuffer(device_, tb);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
    if (cmd == nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTexture(device_, new_atlas);
        return io::make_error(std::string("Failed to acquire GPU command buffer for atlas init: ") + SDL_GetError());
    }
    SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(cmd);
    if (copy_pass == nullptr) {
        SDL_CancelGPUCommandBuffer(cmd);
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTexture(device_, new_atlas);
        return io::make_error(std::string("Failed to begin GPU copy pass for atlas init: ") + SDL_GetError());
    }
    for (const auto& m : mips) {
        SDL_GPUTextureTransferInfo tex_src{};
        tex_src.transfer_buffer = tb;
        tex_src.offset = static_cast<std::uint32_t>(m.offset);
        tex_src.pixels_per_row = static_cast<std::uint32_t>(m.w);
        tex_src.rows_per_layer = static_cast<std::uint32_t>(m.h);

        SDL_GPUTextureRegion tex_dst{};
        tex_dst.texture = new_atlas;
        tex_dst.mip_level = m.level;
        tex_dst.w = static_cast<std::uint32_t>(m.w);
        tex_dst.h = static_cast<std::uint32_t>(m.h);
        tex_dst.d = 1;
        SDL_UploadToGPUTexture(copy_pass, &tex_src, &tex_dst, false);
    }
    SDL_EndGPUCopyPass(copy_pass);
    const bool submitted = SDL_SubmitGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(device_, tb);
    if (!submitted) {
        SDL_ReleaseGPUTexture(device_, new_atlas);
        return io::make_error(std::string("Failed to submit GPU streaming atlas upload: ") + SDL_GetError());
    }

    clear_scene();
    atlas_texture_ = new_atlas;
    atlas_mip_levels_ = mip_levels;
    scene_stats_.has_scene = true;
    scene_stats_.origin = bounds_origin;
    scene_stats_.atlas_width = atlas_w;
    scene_stats_.atlas_height = atlas_h;
    scene_stats_.texture_count = 0;
    recompute_scene_triangle_stats();
    return true;
}

io::Result<bool> VoxelRenderer::update_atlas_rows(
    int y_start,
    int y_height,
    std::span<const std::uint8_t> rgba_rows,
    std::size_t texture_count) {
    if (!initialized_ || device_ == nullptr || atlas_texture_ == nullptr) {
        return io::make_error("Streaming atlas texture is not initialized");
    }
    if (y_height <= 0 || y_start < 0 || y_start + y_height > scene_stats_.atlas_height) {
        return io::make_error("Invalid atlas row update range");
    }
    const std::size_t expected =
        static_cast<std::size_t>(scene_stats_.atlas_width) *
        static_cast<std::size_t>(y_height) * 4ULL;
    if (rgba_rows.size() < expected) {
        return io::make_error("Atlas row update buffer too small");
    }

    struct MipRowUpload {
        std::uint32_t level = 0;
        int w = 0;
        int y = 0;
        int h = 0;
        std::size_t offset = 0;
        std::vector<std::uint8_t> owned_bytes;
    };
    std::vector<MipRowUpload> mips;
    mips.reserve(atlas_mip_levels_);
    std::size_t total_tb_bytes = expected;
    mips.push_back(MipRowUpload{0U, scene_stats_.atlas_width, y_start, y_height, 0ULL, {}});

    const int req_align = 8;
    const bool can_mip_slice =
        (atlas_mip_levels_ > 1U &&
         (y_start % req_align) == 0 && (y_height % req_align) == 0 &&
         (scene_stats_.atlas_width % req_align) == 0);
    if (can_mip_slice) {
        const std::uint8_t* prev_ptr = rgba_rows.data();
        int prev_w = scene_stats_.atlas_width;
        int prev_y = y_start;
        int prev_h = y_height;
        for (std::uint32_t lvl = 1; lvl < atlas_mip_levels_; ++lvl) {
            auto down = downsample_atlas_mip_rgba(prev_ptr, prev_w, prev_h, 4);
            const int mw = std::max(1, prev_w / 2);
            const int my = prev_y / 2;
            const int mh = std::max(1, prev_h / 2);
            const std::size_t off = total_tb_bytes;
            total_tb_bytes += down.size();
            mips.push_back(MipRowUpload{lvl, mw, my, mh, off, std::move(down)});
            prev_ptr = mips.back().owned_bytes.data();
            prev_w = mw;
            prev_y = my;
            prev_h = mh;
        }
    }

    SDL_GPUTransferBufferCreateInfo tb_info{};
    tb_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tb_info.size = static_cast<std::uint32_t>(total_tb_bytes);
    SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &tb_info);
    if (tb == nullptr) {
        return io::make_error(
            std::string("Failed to create atlas row transfer buffer: ") + SDL_GetError());
    }

    auto* mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device_, tb, false));
    if (mapped == nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        return io::make_error("Failed to map atlas row transfer buffer");
    }
    std::memcpy(mapped, rgba_rows.data(), expected);
    for (std::size_t i = 1; i < mips.size(); ++i) {
        std::memcpy(mapped + mips[i].offset, mips[i].owned_bytes.data(), mips[i].owned_bytes.size());
    }
    SDL_UnmapGPUTransferBuffer(device_, tb);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
    if (cmd == nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        return io::make_error(std::string("Failed to acquire GPU command buffer for atlas rows: ") + SDL_GetError());
    }
    SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(cmd);
    if (copy_pass == nullptr) {
        SDL_CancelGPUCommandBuffer(cmd);
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        return io::make_error(std::string("Failed to begin GPU copy pass for atlas rows: ") + SDL_GetError());
    }

    for (const auto& m : mips) {
        SDL_GPUTextureTransferInfo tex_src{};
        tex_src.transfer_buffer = tb;
        tex_src.offset = static_cast<std::uint32_t>(m.offset);
        tex_src.pixels_per_row = static_cast<std::uint32_t>(m.w);
        tex_src.rows_per_layer = static_cast<std::uint32_t>(m.h);

        SDL_GPUTextureRegion tex_dst{};
        tex_dst.texture = atlas_texture_;
        tex_dst.mip_level = m.level;
        tex_dst.x = 0;
        tex_dst.y = static_cast<std::uint32_t>(m.y);
        tex_dst.w = static_cast<std::uint32_t>(m.w);
        tex_dst.h = static_cast<std::uint32_t>(m.h);
        tex_dst.d = 1;
        SDL_UploadToGPUTexture(copy_pass, &tex_src, &tex_dst, false);
    }

    SDL_EndGPUCopyPass(copy_pass);
    const bool submitted = SDL_SubmitGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(device_, tb);
    if (!submitted) {
        return io::make_error(std::string("Failed to submit GPU atlas row update: ") + SDL_GetError());
    }

    scene_stats_.texture_count = texture_count;
    return true;
}

void VoxelRenderer::remove_chunks(const std::vector<world::ChunkPos>& chunks_to_remove) {
    if (chunks_to_remove.empty()) {
        return;
    }
    bool changed = false;
    for (const auto& pos : chunks_to_remove) {
        if (auto it = chunk_buckets_.find(pos); it != chunk_buckets_.end()) {
            release_chunk_buckets(it->second);
            chunk_buckets_.erase(it);
            changed = true;
        }
    }
    if (changed) {
        recompute_scene_triangle_stats();
    }
}

bool VoxelRenderer::has_chunk(world::ChunkPos pos) const noexcept {
    return chunk_buckets_.find(pos) != chunk_buckets_.end();
}

io::Result<bool> VoxelRenderer::update_lod_chunks(const std::vector<PackedChunkMesh>& updated_lod_chunks) {
    if (!initialized_ || device_ == nullptr) {
        return io::make_error("VoxelRenderer is not initialized");
    }
    if (!scene_stats_.has_scene || atlas_texture_ == nullptr) {
        return io::make_error("Cannot update LOD chunks before initial scene upload");
    }
    if (updated_lod_chunks.empty()) {
        return true;
    }

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
    if (cmd == nullptr) {
        return io::make_error(std::string("Failed to acquire GPU command buffer for LOD upload: ") + SDL_GetError());
    }
    SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(cmd);
    if (copy_pass == nullptr) {
        SDL_CancelGPUCommandBuffer(cmd);
        return io::make_error(std::string("Failed to begin GPU copy pass for LOD upload: ") + SDL_GetError());
    }

    std::vector<SDL_GPUTransferBuffer*> temp_transfers;
    std::vector<std::pair<world::ChunkPos, ChunkGpuBuckets>> staged;
    staged.reserve(updated_lod_chunks.size());

    bool ok = true;
    std::optional<ChunkGpuBuckets> failed_chunk;
    for (const auto& cm : updated_lod_chunks) {
        ChunkGpuBuckets gpu_chunk{};
        gpu_chunk.origin = cm.origin;
        gpu_chunk.has_bounds = cm.has_bounds;
        gpu_chunk.bounds_min = cm.bounds_min;
        gpu_chunk.bounds_max = cm.bounds_max;
        ok = upload_bucket(cmd, copy_pass, cm.opaque, gpu_chunk.opaque, temp_transfers) &&
             upload_bucket(cmd, copy_pass, cm.cutout, gpu_chunk.cutout, temp_transfers) &&
             upload_bucket(cmd, copy_pass, cm.translucent, gpu_chunk.translucent, temp_transfers);
        if (!ok) {
            failed_chunk = gpu_chunk;
            break;
        }
        staged.emplace_back(cm.chunk_pos, gpu_chunk);
    }

    SDL_EndGPUCopyPass(copy_pass);
    bool submitted = false;
    if (ok) {
        submitted = SDL_SubmitGPUCommandBuffer(cmd);
    } else {
        SDL_CancelGPUCommandBuffer(cmd);
    }

    for (SDL_GPUTransferBuffer* tb : temp_transfers) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
    }

    if (!ok || !submitted) {
        if (failed_chunk.has_value()) {
            release_chunk_buckets(*failed_chunk);
        }
        for (auto& [lpos, cb] : staged) {
            (void)lpos;
            release_chunk_buckets(cb);
        }
        return io::make_error(
            std::string("Failed to upload LOD super-chunk buffers to GPU: ") + SDL_GetError());
    }

    for (auto& [lpos, cb] : staged) {
        if (auto it = lod_super_buckets_.find(lpos); it != lod_super_buckets_.end()) {
            release_chunk_buckets(it->second);
            it->second = cb;
        } else {
            lod_super_buckets_.emplace(lpos, cb);
        }
    }

    recompute_scene_triangle_stats();
    return true;
}

void VoxelRenderer::remove_lod_chunks(const std::vector<world::ChunkPos>& lod_keys_to_remove) {
    if (lod_keys_to_remove.empty()) {
        return;
    }
    bool changed = false;
    for (const auto& pos : lod_keys_to_remove) {
        if (auto it = lod_super_buckets_.find(pos); it != lod_super_buckets_.end()) {
            release_chunk_buckets(it->second);
            lod_super_buckets_.erase(it);
            changed = true;
        }
    }
    if (changed) {
        recompute_scene_triangle_stats();
    }
}

void VoxelRenderer::clear_lod_chunks() {
    if (lod_super_buckets_.empty()) {
        return;
    }
    for (auto& [lpos, cb] : lod_super_buckets_) {
        (void)lpos;
        release_chunk_buckets(cb);
    }
    lod_super_buckets_.clear();
    recompute_scene_triangle_stats();
}

void VoxelRenderer::clear_scene() {
    if (device_ != nullptr && atlas_texture_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, atlas_texture_);
        atlas_texture_ = nullptr;
    }
    atlas_mip_levels_ = 1;
    for (auto& [cpos, cb] : chunk_buckets_) {
        (void)cpos;
        release_chunk_buckets(cb);
    }
    chunk_buckets_.clear();
    for (auto& [lpos, cb] : lod_super_buckets_) {
        (void)lpos;
        release_chunk_buckets(cb);
    }
    lod_super_buckets_.clear();
    scene_stats_ = UploadedSceneStats{};
}

io::Result<bool> VoxelRenderer::upload_map_2d(const Map2DImage& image) {
    if (!initialized_ || device_ == nullptr) {
        return io::make_error("VoxelRenderer is not initialized");
    }
    if (image.empty() || image.width > 8192 || image.height > 8192) {
        return io::make_error("Map2DImage is empty or exceeds 8192x8192 GPU texture limit");
    }
    const std::size_t expected_bytes =
        static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height) * 4ULL;
    if (image.rgba.size() < expected_bytes) {
        return io::make_error("Map2DImage RGBA buffer size mismatch");
    }

    SDL_GPUTextureCreateInfo tex_info{};
    tex_info.type = SDL_GPU_TEXTURETYPE_2D;
    tex_info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    tex_info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    tex_info.width = static_cast<std::uint32_t>(image.width);
    tex_info.height = static_cast<std::uint32_t>(image.height);
    tex_info.layer_count_or_depth = 1;
    tex_info.num_levels = 1;
    tex_info.sample_count = SDL_GPU_SAMPLECOUNT_1;

    SDL_GPUTexture* new_tex = SDL_CreateGPUTexture(device_, &tex_info);
    if (new_tex == nullptr) {
        return io::make_error(
            std::string("Failed to create GPU 2D map texture: ") + SDL_GetError());
    }

    SDL_GPUTransferBufferCreateInfo tb_info{};
    tb_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tb_info.size = static_cast<std::uint32_t>(expected_bytes);
    SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &tb_info);
    if (tb == nullptr) {
        SDL_ReleaseGPUTexture(device_, new_tex);
        return io::make_error(
            std::string("Failed to create 2D map transfer buffer: ") + SDL_GetError());
    }

    void* mapped = SDL_MapGPUTransferBuffer(device_, tb, false);
    if (mapped == nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTexture(device_, new_tex);
        return io::make_error("Failed to map 2D map transfer buffer");
    }
    std::memcpy(mapped, image.rgba.data(), expected_bytes);
    SDL_UnmapGPUTransferBuffer(device_, tb);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
    if (cmd == nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTexture(device_, new_tex);
        return io::make_error(std::string("Failed to acquire GPU command buffer for 2D map: ") + SDL_GetError());
    }
    SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(cmd);
    if (copy_pass == nullptr) {
        SDL_CancelGPUCommandBuffer(cmd);
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTexture(device_, new_tex);
        return io::make_error(std::string("Failed to begin GPU copy pass for 2D map: ") + SDL_GetError());
    }

    SDL_GPUTextureTransferInfo tex_src{};
    tex_src.transfer_buffer = tb;
    tex_src.offset = 0;
    tex_src.pixels_per_row = static_cast<std::uint32_t>(image.width);
    tex_src.rows_per_layer = static_cast<std::uint32_t>(image.height);

    SDL_GPUTextureRegion tex_dst{};
    tex_dst.texture = new_tex;
    tex_dst.w = static_cast<std::uint32_t>(image.width);
    tex_dst.h = static_cast<std::uint32_t>(image.height);
    tex_dst.d = 1;
    SDL_UploadToGPUTexture(copy_pass, &tex_src, &tex_dst, false);

    SDL_EndGPUCopyPass(copy_pass);
    const bool submitted = SDL_SubmitGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(device_, tb);
    if (!submitted) {
        SDL_ReleaseGPUTexture(device_, new_tex);
        return io::make_error(std::string("Failed to submit GPU 2D map upload: ") + SDL_GetError());
    }

    clear_map_2d();
    map_2d_texture_ = new_tex;
    map_2d_width_ = image.width;
    map_2d_height_ = image.height;
    return true;
}

void VoxelRenderer::clear_map_2d() {
    if (device_ != nullptr && map_2d_texture_ != nullptr) {
        SDL_ReleaseGPUTexture(device_, map_2d_texture_);
        map_2d_texture_ = nullptr;
    }
    map_2d_width_ = 0;
    map_2d_height_ = 0;
}

void VoxelRenderer::ensure_line_buffers(std::size_t required_vertices) {
    if (required_vertices <= lines_capacity_ && lines_vb_ != nullptr && lines_tb_ != nullptr) {
        return;
    }

    const std::size_t new_cap = std::max<std::size_t>(2048, required_vertices * 2);
    const std::uint32_t byte_size = static_cast<std::uint32_t>(new_cap * sizeof(LineVertex));

    if (lines_vb_ != nullptr) {
        SDL_ReleaseGPUBuffer(device_, lines_vb_);
        lines_vb_ = nullptr;
    }
    if (lines_tb_ != nullptr) {
        SDL_ReleaseGPUTransferBuffer(device_, lines_tb_);
        lines_tb_ = nullptr;
    }

    SDL_GPUBufferCreateInfo vb_info{};
    vb_info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
    vb_info.size = byte_size;
    lines_vb_ = SDL_CreateGPUBuffer(device_, &vb_info);

    SDL_GPUTransferBufferCreateInfo tb_info{};
    tb_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    tb_info.size = byte_size;
    lines_tb_ = SDL_CreateGPUTransferBuffer(device_, &tb_info);

    lines_capacity_ = (lines_vb_ != nullptr && lines_tb_ != nullptr) ? new_cap : 0;
}

void VoxelRenderer::append_box_edges(
    std::vector<LineVertex>& out,
    const glm::vec3& lo,
    const glm::vec3& hi,
    std::array<std::uint8_t, 4> rgba) {
    auto push_seg = [&](const glm::vec3& a, const glm::vec3& b) {
        out.push_back(LineVertex{{a.x, a.y, a.z}, {rgba[0], rgba[1], rgba[2], rgba[3]}});
        out.push_back(LineVertex{{b.x, b.y, b.z}, {rgba[0], rgba[1], rgba[2], rgba[3]}});
    };

    const glm::vec3 p000(lo.x, lo.y, lo.z);
    const glm::vec3 p100(hi.x, lo.y, lo.z);
    const glm::vec3 p101(hi.x, lo.y, hi.z);
    const glm::vec3 p001(lo.x, lo.y, hi.z);
    const glm::vec3 p010(lo.x, hi.y, lo.z);
    const glm::vec3 p110(hi.x, hi.y, lo.z);
    const glm::vec3 p111(hi.x, hi.y, hi.z);
    const glm::vec3 p011(lo.x, hi.y, hi.z);

    push_seg(p000, p100);
    push_seg(p100, p101);
    push_seg(p101, p001);
    push_seg(p001, p000);

    push_seg(p010, p110);
    push_seg(p110, p111);
    push_seg(p111, p011);
    push_seg(p011, p010);

    push_seg(p000, p010);
    push_seg(p100, p110);
    push_seg(p101, p111);
    push_seg(p001, p011);
}

void VoxelRenderer::append_hit_face_quad(
    std::vector<LineVertex>& out,
    const glm::vec3& block_lo,
    const glm::ivec3& normal,
    std::array<std::uint8_t, 4> rgba) {
    auto push_seg = [&](const glm::vec3& a, const glm::vec3& b) {
        out.push_back(LineVertex{{a.x, a.y, a.z}, {rgba[0], rgba[1], rgba[2], rgba[3]}});
        out.push_back(LineVertex{{b.x, b.y, b.z}, {rgba[0], rgba[1], rgba[2], rgba[3]}});
    };

    constexpr float kEps = 0.016f;
    std::array<glm::vec3, 4> c{};
    if (normal.y > 0) {
        const float y = block_lo.y + 1.0f + kEps;
        c = {glm::vec3(block_lo.x, y, block_lo.z), glm::vec3(block_lo.x + 1.0f, y, block_lo.z),
             glm::vec3(block_lo.x + 1.0f, y, block_lo.z + 1.0f), glm::vec3(block_lo.x, y, block_lo.z + 1.0f)};
    } else if (normal.y < 0) {
        const float y = block_lo.y - kEps;
        c = {glm::vec3(block_lo.x, y, block_lo.z), glm::vec3(block_lo.x + 1.0f, y, block_lo.z),
             glm::vec3(block_lo.x + 1.0f, y, block_lo.z + 1.0f), glm::vec3(block_lo.x, y, block_lo.z + 1.0f)};
    } else if (normal.x > 0) {
        const float x = block_lo.x + 1.0f + kEps;
        c = {glm::vec3(x, block_lo.y, block_lo.z), glm::vec3(x, block_lo.y + 1.0f, block_lo.z),
             glm::vec3(x, block_lo.y + 1.0f, block_lo.z + 1.0f), glm::vec3(x, block_lo.y, block_lo.z + 1.0f)};
    } else if (normal.x < 0) {
        const float x = block_lo.x - kEps;
        c = {glm::vec3(x, block_lo.y, block_lo.z), glm::vec3(x, block_lo.y + 1.0f, block_lo.z),
             glm::vec3(x, block_lo.y + 1.0f, block_lo.z + 1.0f), glm::vec3(x, block_lo.y, block_lo.z + 1.0f)};
    } else if (normal.z > 0) {
        const float z = block_lo.z + 1.0f + kEps;
        c = {glm::vec3(block_lo.x, block_lo.y, z), glm::vec3(block_lo.x + 1.0f, block_lo.y, z),
             glm::vec3(block_lo.x + 1.0f, block_lo.y + 1.0f, z), glm::vec3(block_lo.x, block_lo.y + 1.0f, z)};
    } else {
        const float z = block_lo.z - kEps;
        c = {glm::vec3(block_lo.x, block_lo.y, z), glm::vec3(block_lo.x + 1.0f, block_lo.y, z),
             glm::vec3(block_lo.x + 1.0f, block_lo.y + 1.0f, z), glm::vec3(block_lo.x, block_lo.y + 1.0f, z)};
    }

    push_seg(c[0], c[1]);
    push_seg(c[1], c[2]);
    push_seg(c[2], c[3]);
    push_seg(c[3], c[0]);
}

void VoxelRenderer::append_sphere_circles(
    std::vector<LineVertex>& out,
    const glm::vec3& center,
    float radius,
    std::array<std::uint8_t, 4> rgba) {
    constexpr int kSegments = 36;
    constexpr float kTwoPi = 6.28318530717958647692f;

    auto push_ring = [&](int plane) {
        for (int i = 0; i < kSegments; ++i) {
            const float a0 = (static_cast<float>(i) / static_cast<float>(kSegments)) * kTwoPi;
            const float a1 = (static_cast<float>(i + 1) / static_cast<float>(kSegments)) * kTwoPi;
            const float c0 = std::cos(a0) * radius;
            const float s0 = std::sin(a0) * radius;
            const float c1 = std::cos(a1) * radius;
            const float s1 = std::sin(a1) * radius;

            glm::vec3 p0 = center;
            glm::vec3 p1 = center;
            if (plane == 0) { // XZ
                p0 += glm::vec3(c0, 0.0f, s0);
                p1 += glm::vec3(c1, 0.0f, s1);
            } else if (plane == 1) { // XY
                p0 += glm::vec3(c0, s0, 0.0f);
                p1 += glm::vec3(c1, s1, 0.0f);
            } else { // YZ
                p0 += glm::vec3(0.0f, c0, s0);
                p1 += glm::vec3(0.0f, c1, s1);
            }
            out.push_back(LineVertex{{p0.x, p0.y, p0.z}, {rgba[0], rgba[1], rgba[2], rgba[3]}});
            out.push_back(LineVertex{{p1.x, p1.y, p1.z}, {rgba[0], rgba[1], rgba[2], rgba[3]}});
        }
    };

    push_ring(0);
    push_ring(1);
    push_ring(2);
}

void VoxelRenderer::render(SDL_GPUCommandBuffer* cmd, const RenderFrameParams& params) {
    if (!params.enable_msaa) {
        if (msaa_color_target_ != nullptr) {
            SDL_ReleaseGPUTexture(device_, msaa_color_target_);
            msaa_color_target_ = nullptr;
        }
        if (msaa_depth_target_ != nullptr) {
            SDL_ReleaseGPUTexture(device_, msaa_depth_target_);
            msaa_depth_target_ = nullptr;
        }
    } else if (msaa_4x_supported_ && !msaa_alloc_failed_ && target_w_ > 0 && target_h_ > 0 &&
               (msaa_color_target_ == nullptr || msaa_depth_target_ == nullptr)) {
        SDL_GPUTextureCreateInfo msaa_c{};
        msaa_c.type = SDL_GPU_TEXTURETYPE_2D;
        msaa_c.format = kColorTargetFormat;
        msaa_c.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        msaa_c.width = target_w_;
        msaa_c.height = target_h_;
        msaa_c.layer_count_or_depth = 1;
        msaa_c.num_levels = 1;
        msaa_c.sample_count = SDL_GPU_SAMPLECOUNT_4;
        msaa_color_target_ = SDL_CreateGPUTexture(device_, &msaa_c);

        SDL_GPUTextureCreateInfo msaa_d{};
        msaa_d.type = SDL_GPU_TEXTURETYPE_2D;
        msaa_d.format = depth_format_;
        msaa_d.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        msaa_d.width = target_w_;
        msaa_d.height = target_h_;
        msaa_d.layer_count_or_depth = 1;
        msaa_d.num_levels = 1;
        msaa_d.sample_count = SDL_GPU_SAMPLECOUNT_4;
        msaa_depth_target_ = SDL_CreateGPUTexture(device_, &msaa_d);

        if (msaa_color_target_ == nullptr || msaa_depth_target_ == nullptr) {
            if (msaa_color_target_ != nullptr) {
                SDL_ReleaseGPUTexture(device_, msaa_color_target_);
                msaa_color_target_ = nullptr;
            }
            if (msaa_depth_target_ != nullptr) {
                SDL_ReleaseGPUTexture(device_, msaa_depth_target_);
                msaa_depth_target_ = nullptr;
            }
            msaa_alloc_failed_ = true;
        }
    }
    (void)render_into_targets(
        cmd,
        color_target_,
        depth_target_,
        target_w_,
        target_h_,
        params,
        msaa_color_target_,
        msaa_depth_target_);
}

io::Result<std::vector<std::uint8_t>> VoxelRenderer::render_offscreen_rgba(
    std::uint32_t width,
    std::uint32_t height,
    const RenderFrameParams& params) {
    if (!initialized_ || device_ == nullptr) {
        return io::make_error("VoxelRenderer is not initialized");
    }
    if (params.camera == nullptr) {
        return io::make_error("RenderFrameParams::camera is null");
    }
    if (width < 16U || height < 16U || width > 8192U || height > 8192U) {
        return io::make_error("Offscreen render dimensions must be within [16..8192]");
    }

    const std::size_t byte_size =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4ULL;

    SDL_GPUTextureCreateInfo color_info{};
    color_info.type = SDL_GPU_TEXTURETYPE_2D;
    color_info.format = kColorTargetFormat;
    color_info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    color_info.width = width;
    color_info.height = height;
    color_info.layer_count_or_depth = 1;
    color_info.num_levels = 1;
    color_info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    SDL_GPUTexture* off_color = SDL_CreateGPUTexture(device_, &color_info);

    SDL_GPUTextureCreateInfo depth_info{};
    depth_info.type = SDL_GPU_TEXTURETYPE_2D;
    depth_info.format = depth_format_;
    depth_info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    depth_info.width = width;
    depth_info.height = height;
    depth_info.layer_count_or_depth = 1;
    depth_info.num_levels = 1;
    depth_info.sample_count = SDL_GPU_SAMPLECOUNT_1;
    SDL_GPUTexture* off_depth = SDL_CreateGPUTexture(device_, &depth_info);

    SDL_GPUTexture* off_msaa_color = nullptr;
    SDL_GPUTexture* off_msaa_depth = nullptr;
    const bool want_off_msaa = params.enable_msaa && msaa_4x_supported_ &&
                               pipeline_opaque_msaa_ != nullptr &&
                               pipeline_cutout_msaa_ != nullptr &&
                               pipeline_translucent_msaa_ != nullptr &&
                               pipeline_lines_msaa_ != nullptr &&
                               pipeline_lines_xray_msaa_ != nullptr;
    if (want_off_msaa) {
        SDL_GPUTextureCreateInfo mc_info = color_info;
        mc_info.sample_count = SDL_GPU_SAMPLECOUNT_4;
        off_msaa_color = SDL_CreateGPUTexture(device_, &mc_info);

        SDL_GPUTextureCreateInfo md_info = depth_info;
        md_info.sample_count = SDL_GPU_SAMPLECOUNT_4;
        off_msaa_depth = SDL_CreateGPUTexture(device_, &md_info);
        if (off_msaa_color == nullptr || off_msaa_depth == nullptr) {
            if (off_msaa_color != nullptr) { SDL_ReleaseGPUTexture(device_, off_msaa_color); off_msaa_color = nullptr; }
            if (off_msaa_depth != nullptr) { SDL_ReleaseGPUTexture(device_, off_msaa_depth); off_msaa_depth = nullptr; }
        }
    }

    SDL_GPUTransferBufferCreateInfo tb_info{};
    tb_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    tb_info.size = static_cast<std::uint32_t>(byte_size);
    SDL_GPUTransferBuffer* dl_tb = SDL_CreateGPUTransferBuffer(device_, &tb_info);

    auto cleanup = [&]() {
        if (dl_tb != nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, dl_tb);
        }
        if (off_msaa_color != nullptr) {
            SDL_ReleaseGPUTexture(device_, off_msaa_color);
        }
        if (off_msaa_depth != nullptr) {
            SDL_ReleaseGPUTexture(device_, off_msaa_depth);
        }
        if (off_color != nullptr) {
            SDL_ReleaseGPUTexture(device_, off_color);
        }
        if (off_depth != nullptr) {
            SDL_ReleaseGPUTexture(device_, off_depth);
        }
    };

    if (off_color == nullptr || off_depth == nullptr || dl_tb == nullptr) {
        cleanup();
        return io::make_error(
            std::string("Failed to allocate offscreen HD render targets: ") + SDL_GetError());
    }

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
    if (cmd == nullptr) {
        cleanup();
        return io::make_error(
            std::string("Failed to acquire SDL_GPUCommandBuffer for HD render: ") + SDL_GetError());
    }

    if (!render_into_targets(cmd, off_color, off_depth, width, height, params, off_msaa_color, off_msaa_depth)) {
        SDL_CancelGPUCommandBuffer(cmd);
        cleanup();
        return io::make_error(
            std::string("Failed to begin GPU render pass for HD offscreen render: ") + SDL_GetError());
    }

    SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(cmd);
    if (copy_pass == nullptr) {
        SDL_CancelGPUCommandBuffer(cmd);
        cleanup();
        return io::make_error(
            std::string("Failed to begin GPU copy pass for HD render readback: ") + SDL_GetError());
    }
    SDL_GPUTextureRegion src_reg{};
    src_reg.texture = off_color;
    src_reg.w = width;
    src_reg.h = height;
    src_reg.d = 1;

    SDL_GPUTextureTransferInfo dst_info{};
    dst_info.transfer_buffer = dl_tb;
    dst_info.offset = 0;
    dst_info.pixels_per_row = width;
    dst_info.rows_per_layer = height;
    SDL_DownloadFromGPUTexture(copy_pass, &src_reg, &dst_info);
    SDL_EndGPUCopyPass(copy_pass);

    SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (fence == nullptr) {
        cleanup();
        return io::make_error(
            std::string("Failed to submit HD render command buffer: ") + SDL_GetError());
    }

    const bool waited = SDL_WaitForGPUFences(device_, true, &fence, 1);
    SDL_ReleaseGPUFence(device_, fence);
    if (!waited) {
        cleanup();
        return io::make_error(
            std::string("Failed waiting for HD render GPU fence: ") + SDL_GetError());
    }

    void* mapped = SDL_MapGPUTransferBuffer(device_, dl_tb, false);
    if (mapped == nullptr) {
        cleanup();
        return io::make_error(
            std::string("Failed to map HD render download buffer: ") + SDL_GetError());
    }

    std::vector<std::uint8_t> rgba(byte_size);
    std::memcpy(rgba.data(), mapped, byte_size);
    SDL_UnmapGPUTransferBuffer(device_, dl_tb);

    // When rendering onto a transparent background (clear alpha < 1), GPU blending produces
    // premultiplied RGB (src_rgb * src_a) while PNG requires straight (unassociated) RGBA!
    // Unpremultiply partially transparent pixels so stained glass & water keep true brightness.
    if (params.clear_color[3] < 0.999f) {
        for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
            const std::uint8_t a = rgba[i + 3];
            if (a > 0U && a < 255U) {
                const float inv_a = 255.0f / static_cast<float>(a);
                rgba[i + 0] = static_cast<std::uint8_t>(std::min(255.0f, static_cast<float>(rgba[i + 0]) * inv_a + 0.5f));
                rgba[i + 1] = static_cast<std::uint8_t>(std::min(255.0f, static_cast<float>(rgba[i + 1]) * inv_a + 0.5f));
                rgba[i + 2] = static_cast<std::uint8_t>(std::min(255.0f, static_cast<float>(rgba[i + 2]) * inv_a + 0.5f));
            }
        }
    }

    cleanup();
    return rgba;
}

bool VoxelRenderer::render_into_targets(
    SDL_GPUCommandBuffer* cmd,
    SDL_GPUTexture* color_tex,
    SDL_GPUTexture* depth_tex,
    std::uint32_t width,
    std::uint32_t height,
    const RenderFrameParams& params,
    SDL_GPUTexture* msaa_color_tex,
    SDL_GPUTexture* msaa_depth_tex) {
    if (!initialized_ || cmd == nullptr || params.camera == nullptr ||
        color_tex == nullptr || depth_tex == nullptr ||
        width == 0 || height == 0) {
        return false;
    }

    const Camera& cam = *params.camera;
    const glm::dvec3 ref_origin = cam.reference_origin();
    const float aspect = static_cast<float>(width) / static_cast<float>(height);
    const glm::mat4 vp = cam.view_projection_relative(aspect);

    // 1. Строим вершины 3D-сетки, рамки выделения и курсора в camera-relative пространстве
    std::vector<LineVertex> depth_lines;
    std::vector<LineVertex> xray_lines;
    depth_lines.reserve(512);
    xray_lines.reserve(48);

    const world::BlockPos sel_lo{
        std::min(params.selection_min.x, params.selection_max.x),
        std::min(params.selection_min.y, params.selection_max.y),
        std::min(params.selection_min.z, params.selection_max.z),
    };
    const world::BlockPos sel_hi{
        std::max(params.selection_min.x, params.selection_max.x),
        std::max(params.selection_min.y, params.selection_max.y),
        std::max(params.selection_min.z, params.selection_max.z),
    };

    if (params.show_grid) {
        const double grid_y = static_cast<double>(sel_lo.y) - 0.01 - ref_origin.y;
        const int center_x = ((sel_lo.x + sel_hi.x) / 2) & ~15;
        const int center_z = ((sel_lo.z + sel_hi.z) / 2) & ~15;
        constexpr int kHalfSpan = 128;
        constexpr int kStep = 16; // Чанковая сетка 16x16

        const std::array<std::uint8_t, 4> col_minor{52, 58, 70, 150};
        const std::array<std::uint8_t, 4> col_axis_x{205, 82, 82, 220};
        const std::array<std::uint8_t, 4> col_axis_z{82, 144, 215, 220};

        for (int offset = -kHalfSpan; offset <= kHalfSpan; offset += kStep) {
            const double wx = static_cast<double>(center_x + offset);
            const double wz = static_cast<double>(center_z + offset);

            const float rx = static_cast<float>(wx - ref_origin.x);
            const float rz0 = static_cast<float>(static_cast<double>(center_z - kHalfSpan) - ref_origin.z);
            const float rz1 = static_cast<float>(static_cast<double>(center_z + kHalfSpan) - ref_origin.z);
            const auto c_z = (center_x + offset == 0) ? col_axis_z : col_minor;
            depth_lines.push_back(LineVertex{{rx, static_cast<float>(grid_y), rz0}, {c_z[0], c_z[1], c_z[2], c_z[3]}});
            depth_lines.push_back(LineVertex{{rx, static_cast<float>(grid_y), rz1}, {c_z[0], c_z[1], c_z[2], c_z[3]}});

            const float rz = static_cast<float>(wz - ref_origin.z);
            const float rx0 = static_cast<float>(static_cast<double>(center_x - kHalfSpan) - ref_origin.x);
            const float rx1 = static_cast<float>(static_cast<double>(center_x + kHalfSpan) - ref_origin.x);
            const auto c_x = (center_z + offset == 0) ? col_axis_x : col_minor;
            depth_lines.push_back(LineVertex{{rx0, static_cast<float>(grid_y), rz}, {c_x[0], c_x[1], c_x[2], c_x[3]}});
            depth_lines.push_back(LineVertex{{rx1, static_cast<float>(grid_y), rz}, {c_x[0], c_x[1], c_x[2], c_x[3]}});
        }
    }

    if (params.show_selection_box) {
        const glm::vec3 lo(
            static_cast<float>(static_cast<double>(sel_lo.x) - 0.02 - ref_origin.x),
            static_cast<float>(static_cast<double>(sel_lo.y) - 0.02 - ref_origin.y),
            static_cast<float>(static_cast<double>(sel_lo.z) - 0.02 - ref_origin.z));
        const glm::vec3 hi(
            static_cast<float>(static_cast<double>(sel_hi.x + 1) + 0.02 - ref_origin.x),
            static_cast<float>(static_cast<double>(sel_hi.y + 1) + 0.02 - ref_origin.y),
            static_cast<float>(static_cast<double>(sel_hi.z + 1) + 0.02 - ref_origin.z));

        append_box_edges(depth_lines, lo, hi, float4_to_rgba8(params.accent_color, 1.0f));
        append_box_edges(xray_lines, lo, hi, float4_to_rgba8(params.accent_color, 0.30f));

        // Ручки перетягивания граней выделения (как в Mine-imator / Blender): Red=±X, Green=±Y, Blue=±Z
        if (params.show_selection_handles || params.highlighted_selection_face >= 0) {
            const glm::vec3 ctr = (lo + hi) * 0.5f;
            const glm::vec3 span = hi - lo;
            const float handle_r = std::clamp(std::min({span.x, span.y, span.z}) * 0.14f, 0.25f, 2.5f);

            auto push_line = [](std::vector<LineVertex>& dst,
                                const glm::vec3& a,
                                const glm::vec3& b,
                                std::array<std::uint8_t, 4> c) {
                dst.push_back(LineVertex{{a.x, a.y, a.z}, {c[0], c[1], c[2], c[3]}});
                dst.push_back(LineVertex{{b.x, b.y, b.z}, {c[0], c[1], c[2], c[3]}});
            };

            const std::array<std::array<std::uint8_t, 4>, 6> face_cols{{
                {235, 92, 92, 230},   // 0: -X
                {235, 92, 92, 230},   // 1: +X
                {96, 208, 120, 230},  // 2: -Y
                {96, 208, 120, 230},  // 3: +Y
                {92, 158, 238, 230},  // 4: -Z
                {92, 158, 238, 230},  // 5: +Z
            }};

            for (int f = 0; f < 6; ++f) {
                const bool is_hl = (params.highlighted_selection_face == f);
                if (!params.show_selection_handles && !is_hl) {
                    continue;
                }
                std::array<glm::vec3, 4> fc{};
                glm::vec3 fctr = ctr;
                glm::vec3 u_ax(0.0f);
                glm::vec3 v_ax(0.0f);
                if (f == 0 || f == 1) {
                    const float x = (f == 0) ? lo.x : hi.x;
                    fctr.x = x;
                    fc = {glm::vec3(x, lo.y, lo.z), glm::vec3(x, hi.y, lo.z),
                          glm::vec3(x, hi.y, hi.z), glm::vec3(x, lo.y, hi.z)};
                    u_ax = glm::vec3(0.0f, handle_r, 0.0f);
                    v_ax = glm::vec3(0.0f, 0.0f, handle_r);
                } else if (f == 2 || f == 3) {
                    const float y = (f == 2) ? lo.y : hi.y;
                    fctr.y = y;
                    fc = {glm::vec3(lo.x, y, lo.z), glm::vec3(hi.x, y, lo.z),
                          glm::vec3(hi.x, y, hi.z), glm::vec3(lo.x, y, hi.z)};
                    u_ax = glm::vec3(handle_r, 0.0f, 0.0f);
                    v_ax = glm::vec3(0.0f, 0.0f, handle_r);
                } else {
                    const float z = (f == 4) ? lo.z : hi.z;
                    fctr.z = z;
                    fc = {glm::vec3(lo.x, lo.y, z), glm::vec3(hi.x, lo.y, z),
                          glm::vec3(hi.x, hi.y, z), glm::vec3(lo.x, hi.y, z)};
                    u_ax = glm::vec3(handle_r, 0.0f, 0.0f);
                    v_ax = glm::vec3(0.0f, handle_r, 0.0f);
                }

                const auto col = face_cols[static_cast<std::size_t>(f)];
                const std::array<std::uint8_t, 4> bright{
                    static_cast<std::uint8_t>(std::min(255, int(col[0]) + 20)),
                    static_cast<std::uint8_t>(std::min(255, int(col[1]) + 20)),
                    static_cast<std::uint8_t>(std::min(255, int(col[2]) + 20)),
                    255};

                // Ромб-ручка в центре каждой грани (видна сквозь геометрию через xray_lines)
                const auto h_col = is_hl ? bright : col;
                push_line(xray_lines, fctr + u_ax, fctr + v_ax, h_col);
                push_line(xray_lines, fctr + v_ax, fctr - u_ax, h_col);
                push_line(xray_lines, fctr - u_ax, fctr - v_ax, h_col);
                push_line(xray_lines, fctr - v_ax, fctr + u_ax, h_col);

                if (is_hl) {
                    // Подсветка контура и диагоналей активной/наведённой грани
                    for (int k = 0; k < 4; ++k) {
                        push_line(xray_lines, fc[static_cast<std::size_t>(k)], fc[static_cast<std::size_t>((k + 1) % 4)], bright);
                    }
                    const std::array<std::uint8_t, 4> diag_col{bright[0], bright[1], bright[2], 145};
                    push_line(xray_lines, fc[0], fc[2], diag_col);
                    push_line(xray_lines, fc[1], fc[3], diag_col);
                }
            }
        }
    }

    if (params.show_cursor_box) {
        const glm::vec3 lo(
            static_cast<float>(static_cast<double>(params.cursor_block.x) - 0.015 - ref_origin.x),
            static_cast<float>(static_cast<double>(params.cursor_block.y) - 0.015 - ref_origin.y),
            static_cast<float>(static_cast<double>(params.cursor_block.z) - 0.015 - ref_origin.z));
        const glm::vec3 hi(
            static_cast<float>(static_cast<double>(params.cursor_block.x + 1) + 0.015 - ref_origin.x),
            static_cast<float>(static_cast<double>(params.cursor_block.y + 1) + 0.015 - ref_origin.y),
            static_cast<float>(static_cast<double>(params.cursor_block.z + 1) + 0.015 - ref_origin.z));
        append_box_edges(depth_lines, lo, hi, {236, 240, 246, 235});
    }

    // 1.5 Ghost-превью активного 3D-инструмента (грань попадания, блок или объем кисти)
    const auto& ghost = params.ghost_preview;
    if (ghost.has_hit_face) {
        const glm::vec3 hit_lo(
            static_cast<float>(static_cast<double>(ghost.hit_block.x) - ref_origin.x),
            static_cast<float>(static_cast<double>(ghost.hit_block.y) - ref_origin.y),
            static_cast<float>(static_cast<double>(ghost.hit_block.z) - ref_origin.z));
        append_hit_face_quad(depth_lines, hit_lo, ghost.hit_normal, {245, 248, 255, 245});
    }
    if (ghost.kind != GhostPreviewKind::None) {
        const auto col_main = float4_to_rgba8(ghost.color, 1.0f);
        const auto col_xray = float4_to_rgba8(ghost.color, 0.28f);

        if (ghost.kind == GhostPreviewKind::BlockBox) {
            const glm::vec3 lo(
                static_cast<float>(static_cast<double>(ghost.center.x) - 0.018 - ref_origin.x),
                static_cast<float>(static_cast<double>(ghost.center.y) - 0.018 - ref_origin.y),
                static_cast<float>(static_cast<double>(ghost.center.z) - 0.018 - ref_origin.z));
            const glm::vec3 hi(
                static_cast<float>(static_cast<double>(ghost.center.x + 1) + 0.018 - ref_origin.x),
                static_cast<float>(static_cast<double>(ghost.center.y + 1) + 0.018 - ref_origin.y),
                static_cast<float>(static_cast<double>(ghost.center.z + 1) + 0.018 - ref_origin.z));
            append_box_edges(depth_lines, lo, hi, col_main);
            append_box_edges(xray_lines, lo, hi, col_xray);
        } else if (ghost.kind == GhostPreviewKind::CubeBrush) {
            const int r = std::clamp(ghost.radius, 0, 64);
            const glm::vec3 lo(
                static_cast<float>(static_cast<double>(ghost.center.x - r) - 0.02 - ref_origin.x),
                static_cast<float>(static_cast<double>(ghost.center.y - r) - 0.02 - ref_origin.y),
                static_cast<float>(static_cast<double>(ghost.center.z - r) - 0.02 - ref_origin.z));
            const glm::vec3 hi(
                static_cast<float>(static_cast<double>(ghost.center.x + r + 1) + 0.02 - ref_origin.x),
                static_cast<float>(static_cast<double>(ghost.center.y + r + 1) + 0.02 - ref_origin.y),
                static_cast<float>(static_cast<double>(ghost.center.z + r + 1) + 0.02 - ref_origin.z));
            append_box_edges(depth_lines, lo, hi, col_main);
            append_box_edges(xray_lines, lo, hi, col_xray);
        } else if (ghost.kind == GhostPreviewKind::SphereBrush) {
            const int r = std::clamp(ghost.radius, 0, 64);
            const glm::vec3 ctr(
                static_cast<float>(static_cast<double>(ghost.center.x) + 0.5 - ref_origin.x),
                static_cast<float>(static_cast<double>(ghost.center.y) + 0.5 - ref_origin.y),
                static_cast<float>(static_cast<double>(ghost.center.z) + 0.5 - ref_origin.z));
            const float rad = static_cast<float>(r) + 0.52f;
            append_sphere_circles(depth_lines, ctr, rad, col_main);
            append_sphere_circles(xray_lines, ctr, rad, col_xray);
        } else if (ghost.kind == GhostPreviewKind::ClipboardBox) {
            const int bw = std::max(1, ghost.box_size.x);
            const int bh = std::max(1, ghost.box_size.y);
            const int bl = std::max(1, ghost.box_size.z);
            const glm::vec3 lo(
                static_cast<float>(static_cast<double>(ghost.center.x) - 0.025 - ref_origin.x),
                static_cast<float>(static_cast<double>(ghost.center.y) - 0.025 - ref_origin.y),
                static_cast<float>(static_cast<double>(ghost.center.z) - 0.025 - ref_origin.z));
            const glm::vec3 hi(
                static_cast<float>(static_cast<double>(ghost.center.x + bw) + 0.025 - ref_origin.x),
                static_cast<float>(static_cast<double>(ghost.center.y + bh) + 0.025 - ref_origin.y),
                static_cast<float>(static_cast<double>(ghost.center.z + bl) + 0.025 - ref_origin.z));
            append_box_edges(depth_lines, lo, hi, col_main);
            append_box_edges(xray_lines, lo, hi, col_xray);

            // Стрелка ориентации на нижней плоскости штампа (показывает поворот 0/90/180/270°)
            const glm::vec3 base_c((lo.x + hi.x) * 0.5f, lo.y + 0.08f, (lo.z + hi.z) * 0.5f);
            const float span_x = (hi.x - lo.x) * 0.38f;
            const float span_z = (hi.z - lo.z) * 0.38f;
            const int turns = ((ghost.orientation_turns % 4) + 4) % 4;
            glm::vec3 fwd(0.0f, 0.0f, -1.0f);
            glm::vec3 right(1.0f, 0.0f, 0.0f);
            float arrow_len = span_z;
            float head_half = std::min(span_x, span_z) * 0.42f;
            if (turns == 1) {
                fwd = glm::vec3(1.0f, 0.0f, 0.0f);
                right = glm::vec3(0.0f, 0.0f, 1.0f);
                arrow_len = span_x;
            } else if (turns == 2) {
                fwd = glm::vec3(0.0f, 0.0f, 1.0f);
                right = glm::vec3(-1.0f, 0.0f, 0.0f);
                arrow_len = span_z;
            } else if (turns == 3) {
                fwd = glm::vec3(-1.0f, 0.0f, 0.0f);
                right = glm::vec3(0.0f, 0.0f, -1.0f);
                arrow_len = span_x;
            }
            arrow_len = std::max(0.45f, arrow_len);
            head_half = std::clamp(head_half, 0.22f, arrow_len * 0.55f);

            const glm::vec3 tail = base_c - fwd * (arrow_len * 0.55f);
            const glm::vec3 tip = base_c + fwd * arrow_len;
            const glm::vec3 wing_l = tip - fwd * head_half - right * (head_half * 0.75f);
            const glm::vec3 wing_r = tip - fwd * head_half + right * (head_half * 0.75f);
            const std::array<std::uint8_t, 4> arrow_col{255, 232, 130, 255};
            auto push_arrow_seg = [&](const glm::vec3& a, const glm::vec3& b) {
                xray_lines.push_back(LineVertex{{a.x, a.y, a.z}, {arrow_col[0], arrow_col[1], arrow_col[2], arrow_col[3]}});
                xray_lines.push_back(LineVertex{{b.x, b.y, b.z}, {arrow_col[0], arrow_col[1], arrow_col[2], arrow_col[3]}});
            };
            push_arrow_seg(tail, tip);
            push_arrow_seg(tip, wing_l);
            push_arrow_seg(tip, wing_r);
        }
    }

    // 1.6 Граница мира (World Border) в 3D — клипирована в double-precision вокруг камеры (работает без дрожания даже на ±30M!)
    if (params.world_border_overlay.show && params.world_border_overlay.size >= 1.0) {
        const auto& wb = params.world_border_overlay;
        const double half = wb.size * 0.5;
        const double bx0 = wb.center_x - half;
        const double bx1 = wb.center_x + half;
        const double bz0 = wb.center_z - half;
        const double bz1 = wb.center_z + half;
        constexpr double kClipRadius = 2048.0;
        const double wy0 = std::max(wb.min_y, ref_origin.y - 256.0);
        const double wy1 = std::min(wb.max_y, ref_origin.y + 256.0);
        const std::array<std::uint8_t, 4> col_wb{54, 212, 240, 220};
        const std::array<std::uint8_t, 4> col_wb_xray{54, 212, 240, 95};

        auto push_wb_seg = [&](const glm::vec3& a, const glm::vec3& b) {
            depth_lines.push_back(LineVertex{{a.x, a.y, a.z}, {col_wb[0], col_wb[1], col_wb[2], col_wb[3]}});
            depth_lines.push_back(LineVertex{{b.x, b.y, b.z}, {col_wb[0], col_wb[1], col_wb[2], col_wb[3]}});
            xray_lines.push_back(LineVertex{{a.x, a.y, a.z}, {col_wb_xray[0], col_wb_xray[1], col_wb_xray[2], col_wb_xray[3]}});
            xray_lines.push_back(LineVertex{{b.x, b.y, b.z}, {col_wb_xray[0], col_wb_xray[1], col_wb_xray[2], col_wb_xray[3]}});
        };

        auto emit_border_wall_x = [&](double wall_x) {
            if (std::fabs(wall_x - ref_origin.x) > kClipRadius) {
                return;
            }
            const double z_lo = std::max(bz0, ref_origin.z - kClipRadius);
            const double z_hi = std::min(bz1, ref_origin.z + kClipRadius);
            if (z_hi <= z_lo) return;
            const float rx = static_cast<float>(wall_x - ref_origin.x);
            const float rz0 = static_cast<float>(z_lo - ref_origin.z);
            const float rz1 = static_cast<float>(z_hi - ref_origin.z);
            const float ry0 = static_cast<float>(wy0 - ref_origin.y);
            const float ry1 = static_cast<float>(wy1 - ref_origin.y);
            // Горизонтальные полосы каждые 32 блока по высоте
            const double y_step = 32.0;
            for (double y = std::floor(wy0 / y_step) * y_step; y <= wy1 + 0.1; y += y_step) {
                const float ry = static_cast<float>(std::clamp(y, wy0, wy1) - ref_origin.y);
                push_wb_seg({rx, ry, rz0}, {rx, ry, rz1});
            }
            // Вертикальные столбы каждые 32 блока вдоль видимого участка стены
            const double z_step = std::max(16.0, std::min(64.0, (z_hi - z_lo) / 32.0));
            const double z_start = std::ceil(z_lo / z_step) * z_step;
            push_wb_seg({rx, ry0, rz0}, {rx, ry1, rz0});
            for (double z = z_start; z < z_hi; z += z_step) {
                const float rz = static_cast<float>(z - ref_origin.z);
                push_wb_seg({rx, ry0, rz}, {rx, ry1, rz});
            }
            push_wb_seg({rx, ry0, rz1}, {rx, ry1, rz1});
        };

        auto emit_border_wall_z = [&](double wall_z) {
            if (std::fabs(wall_z - ref_origin.z) > kClipRadius) {
                return;
            }
            const double x_lo = std::max(bx0, ref_origin.x - kClipRadius);
            const double x_hi = std::min(bx1, ref_origin.x + kClipRadius);
            if (x_hi <= x_lo) return;
            const float rz = static_cast<float>(wall_z - ref_origin.z);
            const float rx0 = static_cast<float>(x_lo - ref_origin.x);
            const float rx1 = static_cast<float>(x_hi - ref_origin.x);
            const float ry0 = static_cast<float>(wy0 - ref_origin.y);
            const float ry1 = static_cast<float>(wy1 - ref_origin.y);
            const double y_step = 32.0;
            for (double y = std::floor(wy0 / y_step) * y_step; y <= wy1 + 0.1; y += y_step) {
                const float ry = static_cast<float>(std::clamp(y, wy0, wy1) - ref_origin.y);
                push_wb_seg({rx0, ry, rz}, {rx1, ry, rz});
            }
            const double x_step = std::max(16.0, std::min(64.0, (x_hi - x_lo) / 32.0));
            const double x_start = std::ceil(x_lo / x_step) * x_step;
            push_wb_seg({rx0, ry0, rz}, {rx0, ry1, rz});
            for (double x = x_start; x < x_hi; x += x_step) {
                const float rx = static_cast<float>(x - ref_origin.x);
                push_wb_seg({rx, ry0, rz}, {rx, ry1, rz});
            }
            push_wb_seg({rx1, ry0, rz}, {rx1, ry1, rz});
        };

        emit_border_wall_x(bx0);
        emit_border_wall_x(bx1);
        emit_border_wall_z(bz0);
        emit_border_wall_z(bz1);
    }

    // 1.7 Игроки мира в 3D (аккуратный студийный 3D-маркер: кольцо на земле + октаэдр-маяк + указатель взгляда)
    if (params.show_player_markers && !params.player_markers.empty()) {
        constexpr double kPi = 3.14159265358979323846;
        auto push_seg = [&](std::vector<LineVertex>& dst,
                            const glm::vec3& a,
                            const glm::vec3& b,
                            std::array<std::uint8_t, 4> c) {
            dst.push_back(LineVertex{{a.x, a.y, a.z}, {c[0], c[1], c[2], c[3]}});
            dst.push_back(LineVertex{{b.x, b.y, b.z}, {c[0], c[1], c[2], c[3]}});
        };

        for (const auto& pm : params.player_markers) {
            const double dx = pm.x - ref_origin.x;
            const double dy_feet = pm.y - ref_origin.y;
            const double dz = pm.z - ref_origin.z;
            const double horiz_dist = std::hypot(dx, dz);
            if (horiz_dist > 32768.0) {
                continue;
            }
            const glm::vec3 eye_rel(
                static_cast<float>(dx),
                static_cast<float>(dy_feet + 1.62),
                static_cast<float>(dz));
            const glm::vec3 feet_rel(
                static_cast<float>(dx),
                static_cast<float>(dy_feet),
                static_cast<float>(dz));

            const std::array<std::uint8_t, 4> col_main = pm.is_singleplayer
                ? std::array<std::uint8_t, 4>{255, 210, 76, 255}
                : std::array<std::uint8_t, 4>{86, 220, 255, 255};
            const std::array<std::uint8_t, 4> col_soft{col_main[0], col_main[1], col_main[2], 145};
            const std::array<std::uint8_t, 4> col_ring{col_main[0], col_main[1], col_main[2], 210};

            // 1) Аккуратное кольцо-подсветка у ног игрока (16 сегментов)
            constexpr int kRingSegs = 16;
            constexpr float kRingR = 0.42f;
            for (int si = 0; si < kRingSegs; ++si) {
                const float a0 = static_cast<float>(si) * (2.0f * static_cast<float>(kPi) / static_cast<float>(kRingSegs));
                const float a1 = static_cast<float>(si + 1) * (2.0f * static_cast<float>(kPi) / static_cast<float>(kRingSegs));
                const glm::vec3 p0(feet_rel.x + std::cos(a0) * kRingR, feet_rel.y + 0.04f, feet_rel.z + std::sin(a0) * kRingR);
                const glm::vec3 p1(feet_rel.x + std::cos(a1) * kRingR, feet_rel.y + 0.04f, feet_rel.z + std::sin(a1) * kRingR);
                push_seg(depth_lines, p0, p1, col_ring);
                push_seg(xray_lines, p0, p1, {col_main[0], col_main[1], col_main[2], 95});
            }

            // 2) Минималистичный 3D-пин (ось от земли до ромба на высоте глаз)
            push_seg(depth_lines, glm::vec3(feet_rel.x, feet_rel.y + 0.04f, feet_rel.z), glm::vec3(eye_rel.x, eye_rel.y - 0.32f, eye_rel.z), col_soft);
            const float r_gem = 0.28f;
            const glm::vec3 g_top(eye_rel.x, eye_rel.y + 0.34f, eye_rel.z);
            const glm::vec3 g_bot(eye_rel.x, eye_rel.y - 0.34f, eye_rel.z);
            const std::array<glm::vec3, 4> g_mid{{
                {eye_rel.x + r_gem, eye_rel.y, eye_rel.z},
                {eye_rel.x, eye_rel.y, eye_rel.z + r_gem},
                {eye_rel.x - r_gem, eye_rel.y, eye_rel.z},
                {eye_rel.x, eye_rel.y, eye_rel.z - r_gem},
            }};
            for (std::size_t k = 0; k < 4; ++k) {
                const auto& a = g_mid[k];
                const auto& b = g_mid[(k + 1) % 4];
                push_seg(depth_lines, g_top, a, col_main);
                push_seg(depth_lines, g_bot, a, col_main);
                push_seg(depth_lines, a, b, col_main);
                push_seg(xray_lines, g_top, a, col_soft);
                push_seg(xray_lines, g_bot, a, col_soft);
            }

            // 3) Дальний тонкий маяк над игроком при большом удалении
            if (horiz_dist > 24.0 || std::fabs(dy_feet) > 24.0) {
                const float beacon_h = static_cast<float>(std::clamp(horiz_dist * 0.12, 6.0, 80.0));
                push_seg(depth_lines, glm::vec3(eye_rel.x, eye_rel.y + 0.40f, eye_rel.z),
                         glm::vec3(eye_rel.x, eye_rel.y + 0.40f + beacon_h, eye_rel.z), {col_main[0], col_main[1], col_main[2], 140});
                push_seg(xray_lines, glm::vec3(eye_rel.x, eye_rel.y + 0.40f, eye_rel.z),
                         glm::vec3(eye_rel.x, eye_rel.y + 0.40f + beacon_h, eye_rel.z), {col_main[0], col_main[1], col_main[2], 70});
            }

            // 4) Аккуратная V-стрелка направления взгляда игрока (по Minecraft yaw/pitch)
            const double yaw_r = static_cast<double>(pm.yaw_deg) * (kPi / 180.0);
            const double pitch_r = static_cast<double>(pm.pitch_deg) * (kPi / 180.0);
            const glm::vec3 look_dir(
                static_cast<float>(-std::sin(yaw_r) * std::cos(pitch_r)),
                static_cast<float>(-std::sin(pitch_r)),
                static_cast<float>(std::cos(yaw_r) * std::cos(pitch_r)));
            const glm::vec3 right_dir(
                static_cast<float>(std::cos(yaw_r)),
                0.0f,
                static_cast<float>(std::sin(yaw_r)));
            const glm::vec3 arrow_start = eye_rel + look_dir * 0.34f;
            const glm::vec3 arrow_tip = eye_rel + look_dir * 1.25f;
            const glm::vec3 wing_l = arrow_tip - look_dir * 0.28f - right_dir * 0.20f;
            const glm::vec3 wing_r = arrow_tip - look_dir * 0.28f + right_dir * 0.20f;
            const std::array<std::uint8_t, 4> col_look{255, 128, 86, 255};
            push_seg(depth_lines, arrow_start, arrow_tip, col_look);
            push_seg(depth_lines, arrow_tip, wing_l, col_look);
            push_seg(depth_lines, arrow_tip, wing_r, col_look);
            push_seg(xray_lines, arrow_start, arrow_tip, {col_look[0], col_look[1], col_look[2], 150});
        }
    }

    const std::size_t depth_count = depth_lines.size();
    const std::size_t xray_count = xray_lines.size();
    const std::size_t total_line_verts = depth_count + xray_count;
    bool lines_uploaded = false;

    if (total_line_verts > 0) {
        ensure_line_buffers(total_line_verts);
        if (lines_vb_ != nullptr && lines_tb_ != nullptr && total_line_verts <= lines_capacity_) {
            auto* mapped = static_cast<LineVertex*>(SDL_MapGPUTransferBuffer(device_, lines_tb_, true));
            if (mapped != nullptr) {
                if (depth_count > 0) {
                    std::memcpy(mapped, depth_lines.data(), depth_count * sizeof(LineVertex));
                }
                if (xray_count > 0) {
                    std::memcpy(mapped + depth_count, xray_lines.data(), xray_count * sizeof(LineVertex));
                }
                SDL_UnmapGPUTransferBuffer(device_, lines_tb_);

                SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(cmd);
                if (copy_pass != nullptr) {
                    SDL_GPUTransferBufferLocation src_loc{lines_tb_, 0};
                    SDL_GPUBufferRegion dst_reg{
                        lines_vb_,
                        0,
                        static_cast<std::uint32_t>(total_line_verts * sizeof(LineVertex)),
                    };
                    SDL_UploadToGPUBuffer(copy_pass, &src_loc, &dst_reg, true);
                    SDL_EndGPUCopyPass(copy_pass);
                    lines_uploaded = true;
                }
            }
        }
    }

    const bool use_msaa =
        params.enable_msaa &&
        msaa_4x_supported_ &&
        msaa_color_tex != nullptr &&
        msaa_depth_tex != nullptr &&
        pipeline_opaque_msaa_ != nullptr &&
        pipeline_cutout_msaa_ != nullptr &&
        pipeline_translucent_msaa_ != nullptr &&
        pipeline_lines_msaa_ != nullptr &&
        pipeline_lines_xray_msaa_ != nullptr;

    // 2. Оффскрин RenderPass с Reverse-Z (очистка глубины в 0.0) + опциональный MSAA 4x Resolve
    SDL_GPUColorTargetInfo color_target{};
    color_target.texture = use_msaa ? msaa_color_tex : color_tex;
    color_target.clear_color = SDL_FColor{
        params.clear_color[0],
        params.clear_color[1],
        params.clear_color[2],
        params.clear_color[3],
    };
    color_target.load_op = SDL_GPU_LOADOP_CLEAR;
    if (use_msaa) {
        color_target.resolve_texture = color_tex;
        color_target.store_op = SDL_GPU_STOREOP_RESOLVE;
    } else {
        color_target.store_op = SDL_GPU_STOREOP_STORE;
    }

    SDL_GPUDepthStencilTargetInfo depth_target{};
    depth_target.texture = use_msaa ? msaa_depth_tex : depth_tex;
    depth_target.clear_depth = 0.0f; // Reverse-Z: дальняя плоскость = 0.0
    depth_target.load_op = SDL_GPU_LOADOP_CLEAR;
    depth_target.store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth_target.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    depth_target.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;

    SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &color_target, 1, &depth_target);
    if (pass == nullptr) {
        return false;
    }

    SDL_GPUViewport vp_rect{};
    vp_rect.x = 0.0f;
    vp_rect.y = 0.0f;
    vp_rect.w = static_cast<float>(width);
    vp_rect.h = static_cast<float>(height);
    vp_rect.min_depth = 0.0f;
    vp_rect.max_depth = 1.0f;
    SDL_SetGPUViewport(pass, &vp_rect);

    SDL_Rect scissor{0, 0, static_cast<int>(width), static_cast<int>(height)};
    SDL_SetGPUScissor(pass, &scissor);

    // 3. Отрисовка 3D воксельных бакетов по чанкам и LOD супер-чанкам
    // (быстрый Gribb-Hartmann 6-plane Frustum Culling + Opaque -> Cutout -> back-to-front Translucent)
    scene_stats_.visible_chunks_last_frame = 0;
    if (scene_stats_.has_scene && atlas_texture_ != nullptr &&
        (!chunk_buckets_.empty() || !lod_super_buckets_.empty())) {
        // Извлекаем 6 плоскостей пирамиды видимости из матрицы VP (depth [0..1], Reverse-Z / Ortho)
        const glm::vec4 row0(vp[0][0], vp[1][0], vp[2][0], vp[3][0]);
        const glm::vec4 row1(vp[0][1], vp[1][1], vp[2][1], vp[3][1]);
        const glm::vec4 row2(vp[0][2], vp[1][2], vp[2][2], vp[3][2]);
        const glm::vec4 row3(vp[0][3], vp[1][3], vp[2][3], vp[3][3]);
        const glm::vec4 planes[6] = {
            row3 + row0, // Left:   x >= -w
            row3 - row0, // Right:  x <=  w
            row3 + row1, // Bottom: y >= -w
            row3 - row1, // Top:    y <=  w
            row2,        // Far (Reverse-Z):  z >= 0
            row3 - row2, // Near (Reverse-Z): z <= w
        };

        // Позитивный-вершинный AABB тест (6 скалярных произведений вместо 8 умножений mat4*vec4)
        auto is_chunk_in_frustum = [&](const ChunkGpuBuckets& ch) noexcept -> bool {
            if (!ch.has_bounds) {
                return true;
            }
            const float x0 = static_cast<float>(static_cast<double>(ch.bounds_min.x) - ref_origin.x) - 0.5f;
            const float y0 = static_cast<float>(static_cast<double>(ch.bounds_min.y) - ref_origin.y) - 0.5f;
            const float z0 = static_cast<float>(static_cast<double>(ch.bounds_min.z) - ref_origin.z) - 0.5f;
            const float x1 = static_cast<float>(static_cast<double>(ch.bounds_max.x + 1) - ref_origin.x) + 0.5f;
            const float y1 = static_cast<float>(static_cast<double>(ch.bounds_max.y + 1) - ref_origin.y) + 0.5f;
            const float z1 = static_cast<float>(static_cast<double>(ch.bounds_max.z + 1) - ref_origin.z) + 0.5f;

            for (const glm::vec4& pl : planes) {
                const float px = (pl.x >= 0.0f) ? x1 : x0;
                const float py = (pl.y >= 0.0f) ? y1 : y0;
                const float pz = (pl.z >= 0.0f) ? z1 : z0;
                if (pl.x * px + pl.y * py + pl.z * pz + pl.w < 0.0f) {
                    return false;
                }
            }
            return true;
        };

        vis_opaque_.clear();
        vis_cutout_.clear();
        vis_translucent_.clear();

        const world::BlockPos clip_lo{
            std::min(params.clip_min.x, params.clip_max.x),
            std::min(params.clip_min.y, params.clip_max.y),
            std::min(params.clip_min.z, params.clip_max.z),
        };
        const world::BlockPos clip_hi{
            std::max(params.clip_min.x, params.clip_max.x),
            std::max(params.clip_min.y, params.clip_max.y),
            std::max(params.clip_min.z, params.clip_max.z),
        };

        const bool is_ortho_cam = cam.is_ortho();
        const glm::dvec3 cam_fwd = cam.forward();

        auto collect_visible = [&](const std::map<world::ChunkPos, ChunkGpuBuckets>& map_ref) {
            for (const auto& [cpos, chunk] : map_ref) {
                (void)cpos;
                if (params.clip_to_box && chunk.has_bounds) {
                    if (chunk.bounds_max.x < clip_lo.x || chunk.bounds_min.x > clip_hi.x ||
                        chunk.bounds_max.y < clip_lo.y || chunk.bounds_min.y > clip_hi.y ||
                        chunk.bounds_max.z < clip_lo.z || chunk.bounds_min.z > clip_hi.z) {
                        continue;
                    }
                }
                if (!is_chunk_in_frustum(chunk)) {
                    continue;
                }
                ++scene_stats_.visible_chunks_last_frame;
                if (chunk.opaque.index_count > 0 && chunk.opaque.vertex_buffer != nullptr) {
                    vis_opaque_.push_back(&chunk);
                }
                if (chunk.cutout.index_count > 0 && chunk.cutout.vertex_buffer != nullptr) {
                    vis_cutout_.push_back(&chunk);
                }
                if (chunk.translucent.index_count > 0 && chunk.translucent.vertex_buffer != nullptr) {
                    const double cx = chunk.has_bounds
                        ? (static_cast<double>(chunk.bounds_min.x) + static_cast<double>(chunk.bounds_max.x) + 1.0) * 0.5
                        : static_cast<double>(chunk.origin.x) + 8.0;
                    const double cy = chunk.has_bounds
                        ? (static_cast<double>(chunk.bounds_min.y) + static_cast<double>(chunk.bounds_max.y) + 1.0) * 0.5
                        : static_cast<double>(chunk.origin.y) + 64.0;
                    const double cz = chunk.has_bounds
                        ? (static_cast<double>(chunk.bounds_min.z) + static_cast<double>(chunk.bounds_max.z) + 1.0) * 0.5
                        : static_cast<double>(chunk.origin.z) + 8.0;
                    const double ddx = cx - ref_origin.x;
                    const double ddy = cy - ref_origin.y;
                    const double ddz = cz - ref_origin.z;
                    // In Ortho / 2.5D Indev, sort strictly by signed projection along cam.forward()
                    // (larger dot = farther away along view direction -> back-to-front!).
                    const double sort_key = is_ortho_cam
                        ? (ddx * cam_fwd.x + ddy * cam_fwd.y + ddz * cam_fwd.z)
                        : (ddx * ddx + ddy * ddy + ddz * ddz);
                    vis_translucent_.emplace_back(sort_key, &chunk);
                }
            }
        };
        collect_visible(chunk_buckets_);
        collect_visible(lod_super_buckets_);

        // Сортируем полупрозрачные чанки от дальних к ближним (back-to-front) для правильного наложения стекла и воды
        if (vis_translucent_.size() > 1) {
            std::sort(
                vis_translucent_.begin(),
                vis_translucent_.end(),
                [](const auto& a, const auto& b) noexcept { return a.first > b.first; });
        }

        SDL_GPUSampler* active_sampler =
            (params.use_mipmaps && atlas_mip_levels_ > 1U && mipmapped_sampler_ != nullptr)
                ? mipmapped_sampler_
                : nearest_sampler_;
        SDL_GPUTextureSamplerBinding tex_binding{atlas_texture_, active_sampler};

        const float fog_enabled =
            (params.enable_fog && cam.mode() == CameraMode::Perspective) ? 1.0f : 0.0f;

        auto bind_pass_state = [&](SDL_GPUGraphicsPipeline* pipe, float alpha_cutoff, float force_opaque, float a2c_sharpen = 0.0f) {
            SDL_BindGPUGraphicsPipeline(pass, pipe);
            SDL_BindGPUFragmentSamplers(pass, 0, &tex_binding, 1);
            VoxelFragUniforms fu{};
            fu.sun_dir = glm::vec4(0.45f, 0.82f, 0.35f, alpha_cutoff);
            fu.fog_color = glm::vec4(
                params.clear_color[0],
                params.clear_color[1],
                params.clear_color[2],
                fog_enabled);
            fu.fog_params = glm::vec4(
                params.fog_start,
                std::max(params.fog_start + 32.0f, params.fog_end),
                force_opaque,
                a2c_sharpen);
            if (params.clip_to_box) {
                fu.clip_min = glm::vec4(
                    static_cast<float>(static_cast<double>(clip_lo.x) - ref_origin.x) - 0.002f,
                    static_cast<float>(static_cast<double>(clip_lo.y) - ref_origin.y) - 0.002f,
                    static_cast<float>(static_cast<double>(clip_lo.z) - ref_origin.z) - 0.002f,
                    1.0f);
                fu.clip_max = glm::vec4(
                    static_cast<float>(static_cast<double>(clip_hi.x + 1) - ref_origin.x) + 0.002f,
                    static_cast<float>(static_cast<double>(clip_hi.y + 1) - ref_origin.y) + 0.002f,
                    static_cast<float>(static_cast<double>(clip_hi.z + 1) - ref_origin.z) + 0.002f,
                    0.0f);
            } else {
                fu.clip_min = glm::vec4(0.0f);
                fu.clip_max = glm::vec4(0.0f);
            }
            SDL_PushGPUFragmentUniformData(cmd, 0, &fu, sizeof(fu));
        };

        auto draw_chunk_bucket = [&](const ChunkGpuBuckets& chunk, const GpuBucketBuffers& bucket) {
            const glm::vec3 mesh_offset(
                static_cast<float>(static_cast<double>(chunk.origin.x) - ref_origin.x),
                static_cast<float>(static_cast<double>(chunk.origin.y) - ref_origin.y),
                static_cast<float>(static_cast<double>(chunk.origin.z) - ref_origin.z));

            VoxelVertUniforms vu{};
            vu.view_proj = vp;
            vu.mesh_offset = glm::vec4(mesh_offset, 0.0f);
            SDL_PushGPUVertexUniformData(cmd, 0, &vu, sizeof(vu));

            SDL_GPUBufferBinding vb_bind{bucket.vertex_buffer, 0};
            SDL_BindGPUVertexBuffers(pass, 0, &vb_bind, 1);
            SDL_GPUBufferBinding ib_bind{bucket.index_buffer, 0};
            SDL_BindGPUIndexBuffer(pass, &ib_bind, SDL_GPU_INDEXELEMENTSIZE_32BIT);
            SDL_DrawGPUIndexedPrimitives(pass, bucket.index_count, 1, 0, 0, 0);
        };

        if (!vis_opaque_.empty()) {
            bind_pass_state(use_msaa ? pipeline_opaque_msaa_ : pipeline_opaque_, 0.0f, 1.0f, 0.0f);
            for (const ChunkGpuBuckets* chunk_ptr : vis_opaque_) {
                draw_chunk_bucket(*chunk_ptr, chunk_ptr->opaque);
            }
        }
        if (!vis_cutout_.empty()) {
            // При прозрачном фоне HD PNG (clear_color[3] < 1) отключаем Alpha-to-Coverage и используем
            // жёсткий discard + force_opaque=1.0 на pipeline_opaque_msaa_ (полная запись RGBA),
            // иначе resolved_alpha = (k/4)*out_alpha даёт яркие ореолы при unpremultiply!
            const bool transparent_bg = (params.clear_color[3] < 0.999f);
            const bool use_a2c = use_msaa && !transparent_bg;
            SDL_GPUGraphicsPipeline* cutout_pipe = use_msaa
                ? (use_a2c ? pipeline_cutout_msaa_ : pipeline_opaque_msaa_)
                : pipeline_cutout_;
            bind_pass_state(
                cutout_pipe,
                use_a2c ? 0.0f : 0.5f,
                use_a2c ? 0.0f : 1.0f,
                use_a2c ? 1.0f : 0.0f);
            for (const ChunkGpuBuckets* chunk_ptr : vis_cutout_) {
                draw_chunk_bucket(*chunk_ptr, chunk_ptr->cutout);
            }
        }
        if (!vis_translucent_.empty()) {
            bind_pass_state(use_msaa ? pipeline_translucent_msaa_ : pipeline_translucent_, 0.0f, 0.0f, 0.0f);
            for (const auto& [dist2, chunk_ptr] : vis_translucent_) {
                (void)dist2;
                draw_chunk_bucket(*chunk_ptr, chunk_ptr->translucent);
            }
        }
    }

    // 4. Отрисовка 3D-сетки, рамки выделения и курсора
    if (lines_uploaded && total_line_verts > 0 && lines_vb_ != nullptr) {
        LinesVertUniforms lu{};
        lu.view_proj = vp;
        lu.offset = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);
        SDL_PushGPUVertexUniformData(cmd, 0, &lu, sizeof(lu));

        SDL_GPUBufferBinding vb_bind{lines_vb_, 0};

        if (depth_count > 0) {
            SDL_BindGPUGraphicsPipeline(pass, use_msaa ? pipeline_lines_msaa_ : pipeline_lines_);
            SDL_BindGPUVertexBuffers(pass, 0, &vb_bind, 1);
            SDL_DrawGPUPrimitives(pass, static_cast<std::uint32_t>(depth_count), 1, 0, 0);
        }
        if (xray_count > 0) {
            SDL_BindGPUGraphicsPipeline(pass, use_msaa ? pipeline_lines_xray_msaa_ : pipeline_lines_xray_);
            SDL_BindGPUVertexBuffers(pass, 0, &vb_bind, 1);
            SDL_DrawGPUPrimitives(
                pass,
                static_cast<std::uint32_t>(xray_count),
                1,
                static_cast<std::uint32_t>(depth_count),
                0);
        }
    }

    SDL_EndGPURenderPass(pass);
    return true;
}

} // namespace mmep::render
