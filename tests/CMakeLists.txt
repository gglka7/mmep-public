# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

find_package(Catch2 3 CONFIG REQUIRED)

add_executable(mmep-tests
    test_smoke.cpp
    test_io.cpp
    test_nbt.cpp
    test_world.cpp
    test_world_session.cpp
    test_assets.cpp
    test_models.cpp
)

target_link_libraries(mmep-tests
    PRIVATE
        mmep-warnings
        mmep::io
        mmep::nbt
        mmep::world
        mmep::assets
        Catch2::Catch2WithMain
)

include(CTest)
include(Catch)
catch_discover_tests(mmep-tests)
