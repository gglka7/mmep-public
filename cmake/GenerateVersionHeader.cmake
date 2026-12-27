# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors
# Build-time generator for mmep_version_gen.hpp (rebuilds dependent TUs only when HEAD changes).

set(_hash "unknown")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
        WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE _out
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _rc
    )
    if(_rc EQUAL 0 AND NOT _out STREQUAL "")
        set(_hash "${_out}")
    endif()
endif()

set(_content "// Auto-generated at build time by cmake/GenerateVersionHeader.cmake\n#pragma once\n#define MMEP_GIT_COMMIT_HASH \"${_hash}\"\n")

get_filename_component(_out_dir "${OUTPUT_HEADER}" DIRECTORY)
file(MAKE_DIRECTORY "${_out_dir}")

set(_existing "")
if(EXISTS "${OUTPUT_HEADER}")
    file(READ "${OUTPUT_HEADER}" _existing)
endif()

if(NOT _existing STREQUAL _content)
    file(WRITE "${OUTPUT_HEADER}" "${_content}")
endif()
