# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

add_executable(mmep-cli
    src/main.cpp
    src/cmd_export.cpp
)

target_link_libraries(mmep-cli
    PRIVATE
        mmep-warnings
        mmep::io
        mmep::nbt
        mmep::world
        mmep::assets
        mmep::mesher
        mmep::export
        nlohmann_json::nlohmann_json
        spdlog::spdlog
)
