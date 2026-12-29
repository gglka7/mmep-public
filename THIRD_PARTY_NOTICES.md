# Third-Party Software Notices

MMEP's C++20 core, CLI, and desktop application (`MPL-2.0`) use the following permissive open-source application dependencies (excluding standard OS system libraries such as `glibc`/`libstdc++` on Linux or Windows system DLLs):

- **libdeflate** — MIT License (https://github.com/ebiggers/libdeflate)
- **lz4** (`lib/` library only; GPL CLI utilities in `programs/` are NOT built or shipped) — BSD-2-Clause License (https://github.com/lz4/lz4)
- **miniz** — MIT License (https://github.com/richgel999/miniz)
- **nlohmann/json** — MIT License (https://github.com/nlohmann/json)
- **spdlog** — MIT License (https://github.com/gabime/spdlog)
- **stb** (`stb_image`, `stb_image_write`) — MIT / Public Domain (https://github.com/nothings/stb)
- **libwebp** (`webpdecoder`, built with `"default-features": false` for Modrinth WebP project icons) — BSD-3-Clause License (https://chromium.googlesource.com/webm/libwebp)
- **libcurl** (built with `"default-features": false, "features": ["ssl"]` to avoid transitive LGPL/GPL IDN/TLS backends) — curl License (MIT-like, https://curl.se/)
- **OpenSSL 3** (TLS backend via vcpkg) — Apache License 2.0 (https://www.openssl.org/)
- **SDL3** — zlib License (https://www.libsdl.org/)
- **Dear ImGui** (docking + SDL3/SDL_GPU3 backends) — MIT License (https://github.com/ocornut/imgui)
- **glm** — **MIT License** explicitly chosen from dual `Happy Bunny OR MIT` licensing (https://github.com/g-truc/glm)
- **Lua 5.4.7** (sandboxed core VM + safe base/math/string/table/utf8 libraries only; `os`/`io`/`package`/`debug` excluded) — MIT License (https://www.lua.org/)
- **Catch2** (test binaries only, not shipped in release builds) — Boost Software License 1.0 (https://github.com/catchorg/Catch2)

## Standalone Companion Add-on

- **`tools/blender/mmep_blender_import.py`** — licensed separately under **GNU GPL-3.0-or-later** for compliance with the Blender Python API (`bpy`) and `extensions.blender.org`. It communicates with MMEP exclusively via exported `.glb`/`.obj` files.

Full copyright notices and license texts are preserved with the respective dependencies.
