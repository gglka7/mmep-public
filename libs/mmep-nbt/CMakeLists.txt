# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

add_library(mmep-nbt STATIC
    src/nbt_smoke.cpp
)
add_library(mmep::nbt ALIAS mmep-nbt)

target_include_directories(mmep-nbt
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(mmep-nbt
    PUBLIC
        mmep::io
    PRIVATE
        mmep-warnings
)
