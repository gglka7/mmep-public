# MMEP

Open-source standalone 3D world editor and mod-aware 3D exporter for **Minecraft: Java Edition (1.2–26.4+)**, written independently from scratch in C++20 from open format specifications with **SDL3 + SDL_GPU (Vulkan / Direct3D 12)** and **Dear ImGui**.

> **NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.**

## Key Capabilities

- **Anvil World Engine (`mmep-world`):**
  - Lossless read/write across **Minecraft 1.2–26.4+** (Pre-Flattening `1.2–1.12.2` with full Forge FML `ID>=256` reverse-map round-trip and pre-1.13 door half synchronization, `1.13–1.17.1`, `1.18–26.4+` including `dimensions/<ns>/<name>/` and Paper/Spigot sibling dimensions, Zlib/GZip/LZ4-Java/Uncompressed, external `.mcc`, 16×16×16 and 4×4×4 biomes with `DataVersion` guards).
  - Modded legacy support: 1.12.2 Forge `FML/Registries/minecraft:blocks/ids`, 1.7.10–1.11.2 `FML/ItemData`, JEID `Palette`-first chunks, and explicit diagnostics for unsupported `.linear` region files.
  - World safety & SSD hygiene: OpenJDK-compatible `session.lock` (Linux `F_OFD_SETLK` + Windows `LockFileEx` + UTF-8 `"☃"`), **Safe World Copy Mode** with CoW `reflink` cloning on Btrfs/XFS (and isolated independent copies on ext4/NTFS — never hardlinking mutable `.mca` files in the desktop editor), atomic `.mca`/`.mcc`/`.mmep.bak` writes, lighting/heightmap/tick/POI invalidation, proto-chunk guard, oversized NBT / book-ban read-only protection, copy-on-write section Undo/Redo, non-destructive edit layers, `.mmep` project sessions, and incremental crash-recovery autosave snapshots (saving `.mmep` session state even without block edits or in Read-Only mode).
  - Server-aware player scanner: isolates multiplayer worlds from local launcher accounts and orphaned singleplayer `Data/Player`, resolves offline UUID v3 names via `usercache.json`, `ops.json`, `whitelist.json`, `banned-players.json`, EssentialsX userdata, and `data/scoreboard.dat`, with optional opt-in PlayerDB lookup (disk-cached) for UUID v4.
  - **Entities (`entities/r.X.Z.mca` & legacy `Level/Entities`):** currently **read-only** (loaded for authentic 3D viewport rendering and GLB/OBJ export; entity editing/persistence is not yet implemented).
- **Interactive 2D, 3D & 2.5D Studio (`mmep-render`, `mmep-desktop`):**
  - Dedicated workspaces: **Overview** (pure inspection + 3D visibility filters + World Border & players), **Editing** (3D brushes, selection face-dragging, multithreaded Fill/Clear/Replace/Biome, Clipboard & `.schem`/`.litematic`/`.nbt` stamp tool, non-destructive layers), **Resources**, and **Export Studio**.
  - Interactive 2D world map (with localized radius mode for megaworlds), 3D Reverse-Z perspective (fly + optional walk gravity/collision with optional pass-through doors/gates/trapdoors), Top-Down Ortho, and 2.5D Indev isometric views.
  - Spiral distance-ordered 3D chunk streaming with 4×4 GPU super-chunk batching, 256-bit partial-block face occlusion culling (slabs, carpets, stairs), distant LOD with near-camera auto-upgrade, dynamic mipmapped texture atlas with RGB dilation + Castaño coverage-preserving alpha mipmaps, optional MSAA 4× / Alpha-to-Coverage, emissive blocks (lava/glowstone/torches), hardware-adapted VRAM/RAM budgets, Nether ceiling-skip surface mode, and visual GUI block visibility filters.
  - Quality-of-life & navigation: toggleable interactive **3D corner minimap (`M`)** with click-to-teleport, compass heading in HUD, per-world **camera bookmarks** and per-world open profiles saved in `settings.json`, sharp 16×16 nearest-neighbor block icons, and auto-fading export / bug-report toasts.
  - Authentic vanilla block-entity & entity 3D models: single/double/trapped/ender/copper chests, item frames & glow item frames with 3D extruded items, boats/chest boats/bamboo rafts, armor stands, minecarts with cargo, axis-aligned beds, CPU-composited tilted opaque banners, shulker boxes (17 colors, 6 facings), standing/wall/hanging signs with rendered text (`≤1.19.4` / `1.20–1.21.4` JSON / `1.21.5–26.4+` SNBT + Cyrillic & glowing ink), custom `player_head` skins (4 NBT formats incl. `1.21.9+ profile.texture` + offline skin cache with hat overlay), conduit, bell, decorated pots (`sherds` NBT), pre-1.13 dynamic fence/pane/wall connections, and barrier overlays.
  - Diagnostics & stability: portable `<exe_dir>/logs/mmep-desktop.log` logging with build-time git commit hash, crash dumps (`crash.log` + Windows `crash.dmp`), Start Screen crash-recovery banner, one-click sanitized **bug-report `.zip`**, **`--safe-mode`**, and **`--gpu-debug`** diagnostics.
- **Mod & Asset Pipeline (`mmep-assets`, `mmep-net`):**
  - Multi-layer VFS (`Vanilla -> Programmer Art -> Jar-in-Jar -> Mods -> World/Server resources.zip -> ResourcePacks`) supporting JSON block/item models, multipart rules, `uvlock`, Euler rotations, `forge:composite` / `neoforge:composite`, `forge:separate_transforms`, Forge/NeoForge OBJ models, `.mcmeta` animations, and biome colormaps.
  - **Declarative JSON Mod Adapter API (`mmep_adapter.json` v1):** hide technical blocks, alias virtual blocks/textures, and override tints/alpha buckets without compiling code — see [docs/MODDING_API.md](docs/MODDING_API.md).
  - **Per-world-session isolation:** attach mods, resource packs, `client.jar`, or a launcher instance directly to an active world tab without affecting other open tabs or global defaults, auto-mount `<world>/resources.zip` and cached server resource packs, filter 0-block datapacks from palette-missing client mods, and bulk-download selected missing mods from Modrinth.
  - Automatic launcher discovery (PrismLauncher / PolyMC / MultiMC / ModrinthApp / `.minecraft` / CurseForge / ATLauncher / GDLauncher / Legacy variants) plus user-defined custom launcher directories, Modrinth API v2 browser & `.mrpack` installer, and official Mojang `client.jar` & Programmer Art downloader (SHA-1 verified).
- **Export Studio & Blender Add-on (`mmep-export`, `tools/blender`):**
  - **glTF 2.0 Binary (`.glb`)** with 16-bit normalized linear `COLOR_0` vertex colors, **Wavefront `.obj` + `.mtl`** (Blender 5.x-compatible RGBA `_alpha.png` masks with `R=G=B=A`), **Sponge Schematic v2 (`.schem`)** (with Mine-imator vanilla-only note for modded selections), and **offscreen HD PNG** (up to 8K, deterministic Auto-Fit 2.5D Indev / Ortho / Current View, optional SelectionBox GPU clipping & auto-Y, transparent background).
  - Crisp interactive `2D | 3D | 2.5D` preview, triangle/file-size estimator, huge-world tile splitting (`4/8/16/32` chunks per tile), Cycles double-sided face deduplication, Y-rotation, and Z-up transforms.
  - Companion **Blender 3.6–5.x add-on** ([tools/blender/mmep_blender_import.py](tools/blender/mmep_blender_import.py), separately licensed under `GPL-3.0-or-later`) for crisp `Closest` pixel filtering, opaque backface culling, EEVEE shadow pool sizing, `DITHERED` cutout alpha, linear biome vertex colors, and voxel PBR materials.

## Building

Requires CMake 3.25+, Ninja, a C++20 compiler, `vcpkg`, and `glslangValidator` (Linux Vulkan) or `dxc` (Windows Direct3D 12; optional `glslangValidator` embeds Vulkan SPIR-V alongside DXIL).

```bash
# Linux (Vulkan)
cmake --preset linux-release
cmake --build --preset linux-release -j
ctest --preset linux-release --output-on-failure

# Windows (Direct3D 12 + optional Vulkan)
cmake --preset windows-release
cmake --build --preset windows-release
ctest --preset windows-release --output-on-failure
```

## CLI Examples (`mmep-desktop` & `mmep-cli`)

```bash
# Desktop editor launch options
mmep-desktop --safe-mode
mmep-desktop --backend=d3d12   # or --backend=vulkan / --backend=auto
mmep-desktop --world /path/to/world --read-only --view=3d

# Headless CLI utility
mmep-cli inspect-world /path/to/world
mmep-cli export /path/to/world --out scene.glb --min -32 60 -32 --max 32 120 32 --jar client.jar
mmep-cli schem-info house.schem
mmep-cli paste-schem /path/to/world house.schem --x 0 --y 64 --z 0 --rotate 90
mmep-cli gen-bench-world /tmp/mmep-demo --preset standard --chunks 32
mmep-cli versions --search 1.21
mmep-cli bench --chunks 32
```

## Documentation

- [docs/MODDING_API.md](docs/MODDING_API.md) — declarative `mmep_adapter.json` v1 specification & VFS layering.
- [tools/blender/README.md](tools/blender/README.md) — Blender 3.6–5.x companion add-on guide.
- [CONTRIBUTING.md](CONTRIBUTING.md) — clean-room rules, SPDX/DCO policy, verification checklist.
- [SECURITY.md](SECURITY.md) — world-integrity & vulnerability reporting policy.
- [docs/PROVENANCE.md](docs/PROVENANCE.md) & [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) — provenance & third-party licenses.

## License & Contributions

- Core C++20 libraries, CLI, and desktop application are licensed under the [Mozilla Public License 2.0 (MPL-2.0)](LICENSE).
- The standalone Blender Python add-on (`tools/blender/`) is licensed separately under `GPL-3.0-or-later`.
- Independent clean-room implementation from open format specifications (no Mojang or third-party GPL/ARR editor source code).
- Contributions follow the Developer Certificate of Origin (DCO) — see [CONTRIBUTING.md](CONTRIBUTING.md).
- MMEP does not distribute any Mojang or third-party mod assets. Users must own a legitimate copy of Minecraft: Java Edition and comply with the licenses of any third-party mods or resource packs they use.
