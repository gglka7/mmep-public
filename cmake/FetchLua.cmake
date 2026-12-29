# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 MMEP Contributors

if(TARGET mmep-lua54)
    return()
endif()

include(FetchContent)

# Pure ISO C99 MIT Lua 5.4.7 built statically as a strictly sandboxed core library:
# os, io, package/dlopen, debug, and coroutine libraries are intentionally NOT compiled or linked.
FetchContent_Declare(
    lua54
    URL https://github.com/lua/lua/archive/refs/tags/v5.4.7.tar.gz
    URL_HASH SHA256=5c39111b3fc4c1c9e56671008955a1730f54a15b95e1f1bd0752b868b929d8e3
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_MakeAvailable(lua54)

set(MMEP_LUA54_SOURCES
    "${lua54_SOURCE_DIR}/lapi.c"
    "${lua54_SOURCE_DIR}/lauxlib.c"
    "${lua54_SOURCE_DIR}/lbaselib.c"
    "${lua54_SOURCE_DIR}/lcode.c"
    "${lua54_SOURCE_DIR}/lctype.c"
    "${lua54_SOURCE_DIR}/ldebug.c"
    "${lua54_SOURCE_DIR}/ldo.c"
    "${lua54_SOURCE_DIR}/ldump.c"
    "${lua54_SOURCE_DIR}/lfunc.c"
    "${lua54_SOURCE_DIR}/lgc.c"
    "${lua54_SOURCE_DIR}/llex.c"
    "${lua54_SOURCE_DIR}/lmathlib.c"
    "${lua54_SOURCE_DIR}/lmem.c"
    "${lua54_SOURCE_DIR}/lobject.c"
    "${lua54_SOURCE_DIR}/lopcodes.c"
    "${lua54_SOURCE_DIR}/lparser.c"
    "${lua54_SOURCE_DIR}/lstate.c"
    "${lua54_SOURCE_DIR}/lstring.c"
    "${lua54_SOURCE_DIR}/lstrlib.c"
    "${lua54_SOURCE_DIR}/ltable.c"
    "${lua54_SOURCE_DIR}/ltablib.c"
    "${lua54_SOURCE_DIR}/ltm.c"
    "${lua54_SOURCE_DIR}/lundump.c"
    "${lua54_SOURCE_DIR}/lutf8lib.c"
    "${lua54_SOURCE_DIR}/lvm.c"
    "${lua54_SOURCE_DIR}/lzio.c"
)

add_library(mmep-lua54 STATIC ${MMEP_LUA54_SOURCES})
add_library(mmep::lua54 ALIAS mmep-lua54)

set_target_properties(mmep-lua54 PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
)

target_include_directories(mmep-lua54
    SYSTEM PUBLIC
        "${lua54_SOURCE_DIR}"
)

if(MSVC)
    target_compile_options(mmep-lua54 PRIVATE /W0)
    target_compile_definitions(mmep-lua54 PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(mmep-lua54 PRIVATE -w)
endif()

if(UNIX AND NOT APPLE)
    target_link_libraries(mmep-lua54 PUBLIC m)
endif()
