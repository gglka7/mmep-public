# Contributing to MMEP

Thank you for your interest in contributing to MMEP!

## Licensing & Boundaries

- **Core C++20 libraries, CLI, and desktop app (`libs/`, `apps/`, `tests/`, `cmake/`):** licensed under **MPL-2.0**. Every new source/header/CMake file must include:
  ```cpp
  // SPDX-License-Identifier: MPL-2.0
  // Copyright (c) 2026 MMEP Contributors
  ```
- **Standalone Blender companion add-on (`tools/blender/`):** licensed separately under **GPL-3.0-or-later** for compatibility with the Blender Python API (`bpy`). Keep it strictly decoupled (communication is exclusively via exported `.glb`/`.obj` files).
- **Runtime dependency policy:** Core binaries must remain free of GPL/LGPL runtime shared libraries.

## Strict Clean-Room Policy

MMEP is an independent implementation from open format specifications.
- Do **not** copy code, lookup tables, shaders, or assets from closed-source, ARR, or strong-copyleft Minecraft editors/exporters (see [docs/PROVENANCE.md](docs/PROVENANCE.md)).
- Do **not** commit Mojang files (`client.jar`, textures, mappings), `.mca`/`.dat`/`.schem`/`.glb`/`.obj` binaries, or third-party mod files.

## Developer Certificate of Origin (DCO)

All commits must include a `Signed-off-by` line certifying that you have the right to submit the work under the project's license:

```bash
git commit -s -m "feat(scope): concise description"
```

## Verification Checklist Before Opening a PR

1. Build cleanly with zero warnings (`-Wall -Wextra -Wpedantic` / `/W4`).
2. Run Catch2 unit tests (`ctest --preset linux-debug --output-on-failure`) and ASan+UBSan (`linux-asan`) when touching C++ core code.
3. Never modify user worlds in tests — generate synthetic worlds in a temporary directory and remove them afterward.
