# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

find_package(glm CONFIG REQUIRED)

# 1. GPU-API-независимая математика камеры, упаковка текстурного атласа, DDA-рейкаст и 2D-карта мира (тестируется headless в Catch2)
add_library(mmep-render-math STATIC
    include/mmep/render/camera.hpp
    include/mmep/render/texture_atlas.hpp
    include/mmep/render/voxel_raycast.hpp
    include/mmep/render/world_map_2d.hpp
    src/camera.cpp
    src/texture_atlas.cpp
    src/voxel_raycast.cpp
    src/world_map_2d.cpp
)
add_library(mmep::render-math ALIAS mmep-render-math)

target_include_directories(mmep-render-math
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(mmep-render-math
    PUBLIC
        mmep::io
        mmep::world
        mmep::assets
        mmep::mesher
        glm::glm
    PRIVATE
        mmep-warnings
)

# 2. Живой SDL_GPU рендерер (Vulkan SPIR-V и Direct3D 12 DXIL)
if(MMEP_BUILD_DESKTOP)
    set(MMEP_SHADER_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
    set(MMEP_SHADER_BIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_shaders")
    file(MAKE_DIRECTORY "${MMEP_SHADER_BIN_DIR}")

    set(MMEP_GLSLANG_HINTS)
    if(DEFINED ENV{VULKAN_SDK})
        file(TO_CMAKE_PATH "$ENV{VULKAN_SDK}" _mmep_vk_sdk_glsl)
        list(APPEND MMEP_GLSLANG_HINTS "${_mmep_vk_sdk_glsl}/Bin")
    endif()
    find_program(MMEP_GLSLANG_VALIDATOR NAMES glslangValidator glslang HINTS ${MMEP_GLSLANG_HINTS})
    set(MMEP_DXC_HINTS)
    if(DEFINED ENV{WindowsSdkDir} AND DEFINED ENV{WindowsSDKVersion})
        file(TO_CMAKE_PATH "$ENV{WindowsSdkDir}" _mmep_win_sdk_dir)
        file(TO_CMAKE_PATH "$ENV{WindowsSDKVersion}" _mmep_win_sdk_ver)
        string(REGEX REPLACE "/+$" "" _mmep_win_sdk_dir "${_mmep_win_sdk_dir}")
        string(REGEX REPLACE "/+$" "" _mmep_win_sdk_ver "${_mmep_win_sdk_ver}")
        list(APPEND MMEP_DXC_HINTS
            "${_mmep_win_sdk_dir}/bin/${_mmep_win_sdk_ver}/x64"
            "${_mmep_win_sdk_dir}/bin/${_mmep_win_sdk_ver}/arm64")
    endif()
    if(DEFINED ENV{VULKAN_SDK})
        file(TO_CMAKE_PATH "$ENV{VULKAN_SDK}" _mmep_vk_sdk)
        list(APPEND MMEP_DXC_HINTS "${_mmep_vk_sdk}/Bin")
    endif()
    find_program(MMEP_DXC NAMES dxc dxc.exe HINTS ${MMEP_DXC_HINTS})

    set(MMEP_HAS_METAL_SHADERS OFF)
    if(EXISTS "${MMEP_SHADER_SRC_DIR}/voxel.vert.metal" AND
       EXISTS "${MMEP_SHADER_SRC_DIR}/voxel.frag.metal" AND
       EXISTS "${MMEP_SHADER_SRC_DIR}/lines.vert.metal" AND
       EXISTS "${MMEP_SHADER_SRC_DIR}/lines.frag.metal")
        set(MMEP_HAS_METAL_SHADERS ON)
    endif()

    if(NOT MMEP_GLSLANG_VALIDATOR AND NOT MMEP_DXC AND NOT (APPLE AND MMEP_HAS_METAL_SHADERS))
        message(FATAL_ERROR
            "mmep-render requires glslangValidator (Linux/Vulkan: install glslang-tools), "
            "dxc (Windows SDK), or Apple Metal MSL shaders (macOS) to build GPU shaders.")
    endif()

    set(MMEP_SHADER_DEPS)
    set(MMEP_EMBED_ARGS)

    if(MMEP_GLSLANG_VALIDATOR)
        message(STATUS "mmep-render: compiling Vulkan SPIR-V shaders via ${MMEP_GLSLANG_VALIDATOR}")

        macro(mmep_compile_spv OUT_VAR SRC_FILE STAGE OUT_NAME)
            set(${OUT_VAR} "${MMEP_SHADER_BIN_DIR}/${OUT_NAME}")
            add_custom_command(
                OUTPUT "${${OUT_VAR}}"
                COMMAND "${MMEP_GLSLANG_VALIDATOR}"
                    -V -S "${STAGE}" --target-env vulkan1.1
                    -o "${${OUT_VAR}}"
                    "${MMEP_SHADER_SRC_DIR}/${SRC_FILE}"
                DEPENDS "${MMEP_SHADER_SRC_DIR}/${SRC_FILE}"
                COMMENT "Compiling SPIR-V shader ${SRC_FILE}"
                VERBATIM
            )
            list(APPEND MMEP_SHADER_DEPS "${${OUT_VAR}}")
        endmacro()

        mmep_compile_spv(VOXEL_VERT_SPV "voxel.vert.glsl" "vert" "voxel.vert.spv")
        mmep_compile_spv(VOXEL_FRAG_SPV "voxel.frag.glsl" "frag" "voxel.frag.spv")
        mmep_compile_spv(LINES_VERT_SPV "lines.vert.glsl" "vert" "lines.vert.spv")
        mmep_compile_spv(LINES_FRAG_SPV "lines.frag.glsl" "frag" "lines.frag.spv")

        list(APPEND MMEP_EMBED_ARGS
            "-DVOXEL_VERT_SPV=${VOXEL_VERT_SPV}"
            "-DVOXEL_FRAG_SPV=${VOXEL_FRAG_SPV}"
            "-DLINES_VERT_SPV=${LINES_VERT_SPV}"
            "-DLINES_FRAG_SPV=${LINES_FRAG_SPV}"
        )
    endif()

    if(MMEP_DXC)
        message(STATUS "mmep-render: compiling Direct3D 12 DXIL shaders via ${MMEP_DXC}")

        macro(mmep_compile_dxil OUT_VAR SRC_FILE PROFILE OUT_NAME)
            set(${OUT_VAR} "${MMEP_SHADER_BIN_DIR}/${OUT_NAME}")
            add_custom_command(
                OUTPUT "${${OUT_VAR}}"
                COMMAND "${MMEP_DXC}"
                    -T "${PROFILE}" -E main -O3
                    -Fo "${${OUT_VAR}}"
                    "${MMEP_SHADER_SRC_DIR}/${SRC_FILE}"
                DEPENDS "${MMEP_SHADER_SRC_DIR}/${SRC_FILE}"
                COMMENT "Compiling DXIL shader ${SRC_FILE}"
                VERBATIM
            )
            list(APPEND MMEP_SHADER_DEPS "${${OUT_VAR}}")
        endmacro()

        mmep_compile_dxil(VOXEL_VERT_DXIL "voxel.vert.hlsl" "vs_6_0" "voxel.vert.dxil")
        mmep_compile_dxil(VOXEL_FRAG_DXIL "voxel.frag.hlsl" "ps_6_0" "voxel.frag.dxil")
        mmep_compile_dxil(LINES_VERT_DXIL "lines.vert.hlsl" "vs_6_0" "lines.vert.dxil")
        mmep_compile_dxil(LINES_FRAG_DXIL "lines.frag.hlsl" "ps_6_0" "lines.frag.dxil")

        list(APPEND MMEP_EMBED_ARGS
            "-DVOXEL_VERT_DXIL=${VOXEL_VERT_DXIL}"
            "-DVOXEL_FRAG_DXIL=${VOXEL_FRAG_DXIL}"
            "-DLINES_VERT_DXIL=${LINES_VERT_DXIL}"
            "-DLINES_FRAG_DXIL=${LINES_FRAG_DXIL}"
        )
    endif()

    if(MMEP_HAS_METAL_SHADERS)
        message(STATUS "mmep-render: embedding native Apple Metal MSL shaders")
        list(APPEND MMEP_SHADER_DEPS
            "${MMEP_SHADER_SRC_DIR}/voxel.vert.metal"
            "${MMEP_SHADER_SRC_DIR}/voxel.frag.metal"
            "${MMEP_SHADER_SRC_DIR}/lines.vert.metal"
            "${MMEP_SHADER_SRC_DIR}/lines.frag.metal"
        )
        list(APPEND MMEP_EMBED_ARGS
            "-DVOXEL_VERT_MSL=${MMEP_SHADER_SRC_DIR}/voxel.vert.metal"
            "-DVOXEL_FRAG_MSL=${MMEP_SHADER_SRC_DIR}/voxel.frag.metal"
            "-DLINES_VERT_MSL=${MMEP_SHADER_SRC_DIR}/lines.vert.metal"
            "-DLINES_FRAG_MSL=${MMEP_SHADER_SRC_DIR}/lines.frag.metal"
        )
    endif()

    set(MMEP_EMBEDDED_SHADERS_HDR "${MMEP_SHADER_BIN_DIR}/mmep_render_shaders.hpp")
    add_custom_command(
        OUTPUT "${MMEP_EMBEDDED_SHADERS_HDR}"
        COMMAND "${CMAKE_COMMAND}"
            "-DOUTPUT_HEADER=${MMEP_EMBEDDED_SHADERS_HDR}"
            ${MMEP_EMBED_ARGS}
            -P "${CMAKE_SOURCE_DIR}/cmake/EmbedShaders.cmake"
        DEPENDS
            "${CMAKE_SOURCE_DIR}/cmake/EmbedShaders.cmake"
            ${MMEP_SHADER_DEPS}
        COMMENT "Embedding compiled GPU shaders into mmep_render_shaders.hpp"
        VERBATIM
    )

    add_library(mmep-render STATIC
        include/mmep/render/voxel_renderer.hpp
        src/voxel_renderer.cpp
        "${MMEP_EMBEDDED_SHADERS_HDR}"
    )
    add_library(mmep::render ALIAS mmep-render)

    target_include_directories(mmep-render
        PUBLIC
            "${CMAKE_CURRENT_SOURCE_DIR}/include"
        PRIVATE
            "${MMEP_SHADER_BIN_DIR}"
    )

    target_link_libraries(mmep-render
        PUBLIC
            mmep::render-math
            SDL3::SDL3-static
        PRIVATE
            mmep-warnings
    )
endif()
