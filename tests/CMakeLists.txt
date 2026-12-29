# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

find_package(Catch2 3 CONFIG REQUIRED)
find_path(MMEP_STB_INCLUDE_DIR "stb_image_write.h" REQUIRED)

add_executable(mmep-tests
    test_smoke.cpp
    test_io.cpp
    test_nbt.cpp
    test_world.cpp
    test_world_session.cpp
    test_clipboard.cpp
    test_core_hardening.cpp
    test_legacy_and_structures.cpp
    test_assets.cpp
    test_models.cpp
    test_textures_biomes.cpp
    test_mesher.cpp
    test_export.cpp
    test_net.cpp
    test_render_math.cpp
    test_step_r_features.cpp
    test_step_s_fixes.cpp
    test_step_t_features.cpp
    test_step_x_features.cpp
    test_step_y_v001t3.cpp
    test_step_z_adapters_ux.cpp
    test_batch11_regressions.cpp
    test_egm_audit_p0.cpp
    test_egm_audit_p1.cpp
    test_egm_audit_p2.cpp
    test_egm_audit_p3.cpp
    test_mod_codecs.cpp
    test_wave4_ctm_lua.cpp
    test_cli_commands.cpp
)

target_include_directories(mmep-tests
    PRIVATE
        "${MMEP_STB_INCLUDE_DIR}"
)

target_link_libraries(mmep-tests
    PRIVATE
        mmep-warnings
        mmep::io
        mmep::nbt
        mmep::world
        mmep::assets
        mmep::mesher
        mmep::export
        mmep::net
        mmep::render-math
        mmep::cli-lib
        nlohmann_json::nlohmann_json
        Catch2::Catch2WithMain
)

include(CTest)
include(Catch)
catch_discover_tests(mmep-tests DISCOVERY_MODE PRE_TEST)
