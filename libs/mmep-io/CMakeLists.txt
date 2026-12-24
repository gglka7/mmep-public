# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

add_library(mmep-io STATIC
    src/atomic_file.cpp
    src/hash.cpp
    src/compression.cpp
    src/path_utf8.cpp
    src/zip_archive.cpp
    src/jar_classifier.cpp
)
add_library(mmep::io ALIAS mmep-io)

target_include_directories(mmep-io
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(mmep-io
    PRIVATE
        mmep-warnings
        $<IF:$<TARGET_EXISTS:libdeflate::libdeflate_shared>,libdeflate::libdeflate_shared,libdeflate::libdeflate_static>
        lz4::lz4
        miniz::miniz
        nlohmann_json::nlohmann_json
        spdlog::spdlog
)

if(WIN32)
    target_link_libraries(mmep-io PRIVATE shell32)
endif()
