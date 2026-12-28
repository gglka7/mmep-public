# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

find_package(CURL CONFIG QUIET)
if(NOT CURL_FOUND)
    find_package(CURL REQUIRED)
endif()

add_library(mmep-net STATIC
    src/http_client.cpp
    src/mojang_versions.cpp
    src/modrinth_client.cpp
)
add_library(mmep::net ALIAS mmep-net)

target_include_directories(mmep-net
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(mmep-net
    PUBLIC
        mmep::io
    PRIVATE
        mmep-warnings
        CURL::libcurl
        nlohmann_json::nlohmann_json
        spdlog::spdlog
)

if(WIN32)
    target_link_libraries(mmep-net PRIVATE ws2_32)
endif()
