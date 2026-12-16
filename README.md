# MMEP

Open-source standalone 3D world editor and mod-aware 3D exporter for Minecraft: Java Edition (1.18–26.4+), written from scratch in C++20 from open format specifications with SDL3 + SDL_GPU (Vulkan / Direct3D 12) and Dear ImGui.

> **NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.**

## Key Capabilities

- **Anvil World Engine (`mmep-world`):** Lossless read/write for Java 1.18–26.4+ (`dimensions/<ns>/<name>/`, Zlib/GZip/LZ4-Java/Uncompressed, external `.mcc`, 16×16×16 and 4×4×4 biomes with `DataVersion` guards, `session.lock`, Safe World Copy Mode with zero-copy reflink/hardlink cloning, atomic `.mca` writes with one-time `.mmep.bak`, lighting/heightmap/tick/POI invalidation, proto-chunk guard, copy-on-write section Undo/Redo, non-destructive edit layers, `.mmep` metadata/history, and incremental crash-recovery autosave snapshots).
- **Interactive 2D & 3D Viewport (`mmep-render`, `mmep-desktop`):**
  - 2D interactive world map, 3D Reverse-Z perspective (fly + walk gravity/collision), Top-Down Ortho, and 2.5D Indev isometric views.
  - Spiral distance-ordered 3D chunk streaming with dynamic texture atlas, VRAM/RSS memory budgets, Nether ceiling-skip surface mode, and block visibility filters.
  - 3D voxel editing: face-draggable selection box, Cube/Sphere/Smooth/Biome brushes with masks, multithreaded unlimited-area bulk Fill/Clear/Replace/Biome operations (resilient to individual corrupt chunks).
  - **Clipboard & Sponge Schematic Stamp (`Ctrl+C/X/V`, `R`):** Copy/Cut/Paste boxes or import Sponge `.schem` v1/v2/v3 files with 90° Y-rotation and X/Z mirroring (transforming directional `BlockState` properties and `BlockEntities`).
- **Mod & Asset Pipeline (`mmep-assets`, `mmep-net`):**
  - Multi-layer VFS (`Vanilla -> Mods -> ResourcePacks`) supporting JSON models, multipart rules, Forge/NeoForge OBJ block models, `.mcmeta` animations, and biome colormaps.
  - Local PrismLauncher / PolyMC / MultiMC / ModrinthApp / `.minecraft` discovery, Prism-style Mod Manager, Modrinth API v2 browser & `.mrpack` installer, and built-in official Mojang `client.jar` downloader (SHA-1 verified).
- **Exporters & Blender Addon (`mmep-export`, `tools/blender`):**
  - **glTF 2.0 Binary (`.glb`)**, **Wavefront `.obj` + `.mtl`**, **Sponge Schematic v2 (`.schem`)**, and **offscreen HD PNG** (up to 8K, Auto-Fit 2.5D Indev / Ortho / Current View, transparent background).
  - Companion **Blender 3.6–5.x add-on** ([tools/blender/mmep_blender_import.py](tools/blender/mmep_blender_import.py), separately licensed under `GPL-3.0-or-later`) for crisp `Closest` pixel filtering, linear biome vertex colors, and voxel PBR materials.

## Building

Requires CMake 3.25+, Ninja, C++20 compiler, `vcpkg`, and `glslangValidator` (Linux Vulkan) or `dxc` (Windows Direct3D 12).

```bash
cmake --preset linux-release
cmake --build --preset linux-release -j
ctest --preset linux-release --output-on-failure
```

## CLI Examples (`mmep-cli`)

```bash
mmep-cli inspect-world /path/to/world
mmep-cli export /path/to/world --out scene.glb --min -32 60 -32 --max 32 120 32 --jar client.jar
mmep-cli schem-info house.schem
mmep-cli paste-schem /path/to/world house.schem --x 0 --y 64 --z 0 --rotate 90
mmep-cli versions --search 1.21
mmep-cli bench --chunks 16
```

## License & Contributions

- Core C++20 libraries, CLI, and desktop application are licensed under the [Mozilla Public License 2.0 (MPL-2.0)](LICENSE). The standalone Blender Python add-on (`tools/blender/`) is licensed separately under `GPL-3.0-or-later`.
- Independent implementation from scratch based on open format specifications (no Mojang or third-party GPL/ARR editor source code). See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [docs/PROVENANCE.md](docs/PROVENANCE.md).
- Contributions follow the Developer Certificate of Origin (DCO): please sign commits with `git commit -s` (`Signed-off-by`).
- MMEP does not distribute any Mojang or third-party mod assets. Users must own a legitimate copy of Minecraft: Java Edition and comply with the licenses of any third-party mods or resource packs they use.
