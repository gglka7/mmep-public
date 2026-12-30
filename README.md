# MMEP

Open-source standalone 3D world editor and mod-aware 3D exporter for **Minecraft: Java Edition (1.2–26.4+)**, written independently from scratch in C++20 from open format specifications with **SDL3 + SDL_GPU (Vulkan / Direct3D 12 / Apple Metal)** and **Dear ImGui**.

> **NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.**

## Key Capabilities

- **Anvil World Engine (`mmep-world`):**
  - Lossless read/write across **Minecraft 1.2–26.4+** (Pre-Flattening `1.2–1.12.2` with expanded reverse-flattening mappings, full Forge FML `ID>=256` round-trip, and quiet pre-1.13 door half synchronization without marking unmodified worlds dirty; `1.13–1.17.1`; `1.18–26.4+` including `dimensions/<ns>/<name>/`, MC `26.1+` `players/data/`, `data/minecraft/scoreboard.dat`, and Paper/Spigot sibling dimensions; Zlib/GZip/LZ4-Java/Uncompressed; external `.mcc`; 16×16×16 and 4×4×4 biomes with `DataVersion` guards).
  - Modded legacy support: 1.12.2 Forge `FML/Registries/minecraft:blocks/ids`, 1.7.10–1.11.2 `FML/ItemData`, JEID `Palette`-first chunks, and explicit diagnostics for unsupported `.linear` region files.
  - World safety & SSD hygiene: OpenJDK-compatible `session.lock` (Linux `F_OFD_SETLK` + Windows `LockFileEx` + macOS `flock` + UTF-8 `"☃"`), **Safe World Copy Mode** with CoW `reflink` cloning on Btrfs/XFS and APFS `clonefile` on macOS (and isolated independent copies on ext4/NTFS — never hardlinking mutable `.mca` files in the desktop editor), atomic `.mca`/`.mcc`/`.mmep.bak` writes, lighting/heightmap/tick/POI invalidation, proto-chunk guard, oversized NBT / book-ban read-only protection, copy-on-write section Undo/Redo (properly bumping `edit_revision` for incremental autosaves), non-destructive edit layers, `.mmep` project sessions, and incremental crash-recovery autosave snapshots (saving `.mmepbak` session state even in Read-Only mode without causing false unsaved-changes prompts).
  - **Mega-world & server-aware player scanner (tested up to 2,000+ players):** background-threaded scanner supporting both `playerdata/*.dat` and MC `26.1+` `players/data/*.dat` with `.dat_old` corruption fallback, smart deduplication (prioritizing licensed Mojang v4 accounts over newer offline v3 `.dat` files while preserving the Singleplayer flag and showing dual `[Singleplayer] [Online]` badges), clear account badges (**Online / License**, **Offline / Pirate**, **Bedrock / Floodgate**, **Singleplayer**), UI search & account-type filters, local name resolution via `usercache.json`, `ops.json`, `whitelist.json`, `banned-players.json`, EssentialsX userdata, SkinsRestorer (`.skin`/`.json`), and `scoreboard.dat`, plus optional **Mojang Sessionserver API** primary lookup (IPv4-forced, 14-day cache) with **PlayerDB** as automatic fallback.
  - **Large structure workspaces:** open `.litematic`, `.schem` (v1/v2/v3), and `.nbt` structures—including multi-region builds wider than 512 blocks—directly as isolated temporary workspaces.
  - **Entities (`entities/r.X.Z.mca` & legacy `Level/Entities`):** currently **read-only** (loaded for authentic 3D viewport rendering and GLB/OBJ export, including `minecraft:block_display` / `minecraft:item_display` with TRS/matrix transforms and recursive `Passengers`).
- **Interactive 2D, 3D & 2.5D Studio (`mmep-render`, `mmep-desktop`):**
  - Dedicated workspaces: **Overview** (pure inspection + 3D visibility filters + World Border & players), **Editing** (3D brushes, handle/edge selection face-dragging without obstructing interior block inspection, multithreaded Fill/Clear/Replace/Biome, Clipboard & `.schem`/`.litematic`/`.nbt` stamp tool, non-destructive layers), **Resources**, and **Export Studio**.
  - High-speed multi-threaded **2D world map** using cached per-region `RegionFileReader` handles + dirty-chunk overlay (renders 40,000+ chunks in <1s even with unsaved edits, with localized radius mode for megaworlds), 3D Reverse-Z perspective (fly + optional walk gravity/collision with optional pass-through doors/gates/trapdoors), Top-Down Ortho, and 2.5D Indev isometric views (ground-plane coordinate sync on mode switch & `/tp`).
  - Spiral distance-ordered 3D chunk streaming with 4×4 GPU super-chunk batching, 256-bit partial-block face occlusion culling, **bidirectional distant LOD** in dynamic camera-follow mode (auto-upgrading near chunks and downgrading distant chunks to enforce strict VRAM budgets while keeping static mode full-detail), solid cutaway boundary walls on bounded selections, isolated-shelf `4096×4096` dynamic mipmapped texture atlas with 8 px gutter, sub-texel UV inset for strict sub-tile 3D resource-pack faces, 2× anisotropic filtering (Vulkan/Metal) + Castaño coverage-preserving alpha mipmaps, optional MSAA 4× / Alpha-to-Coverage, emissive blocks, hardware-adapted VRAM/RAM budgets, Nether ceiling-skip surface mode, and visual GUI block visibility filters (including bright magenta missing-block highlight & Display Entity toggle).
  - Quality-of-life & navigation: toggleable interactive **3D corner minimap (`M`)** with click-to-teleport, auto-fitting flicker-free telemetry HUD with compass heading and VRAM readout, stable-width World Open Options modal, nearest-64 overlap-suppressed player labels, per-world **camera bookmarks** and open profiles saved in `settings.json`, sharp 16×16 nearest-neighbor block icons, debounced window resize, and auto-fading export / bug-report toasts.
  - Authentic vanilla block-entity & entity 3D models: single/double/trapped/ender/copper chests (with isolated half end-caps for Debug Worlds), item frames & glow item frames with 3D extruded items, `block_display` & `item_display` (with `Passengers`), boats/chest boats/bamboo rafts, armor stands, minecarts with cargo, axis-aligned beds (with isolated half end-caps), CPU-composited tilted opaque banners, shulker boxes (17 colors, 6 facings), standing/wall/hanging signs with crossed chains & V-chains (`attached=true`) and rendered text (`≤1.19.4` / `1.20–1.21.4` JSON / `1.21.5–26.4+` SNBT + Cyrillic & glowing ink), custom `player_head` & mob skull skins (4 NBT formats incl. `1.21.9+ profile.texture` + offline skin cache with hat overlay), lit-by-default redstone torches & campfires, conduit, bell, decorated pots (`sherds` NBT with clean corner/neck UVs), pre-1.13 dynamic fence/pane/wall connections, and barrier overlays.
  - Diagnostics & stability: portable `<exe_dir>/logs/mmep-desktop.log` rotating log (3×5 MiB) with build-time git commit hash, crash dumps (`crash.log` + Windows `crash.dmp`), Windows helper launchers (`mmep-desktop-d3d12.exe`, `mmep-desktop-vulkan.exe`, `mmep-desktop-safe-mode.exe`, `mmep-desktop-gpu-debug.exe`), Start Screen crash-recovery banner, one-click sanitized unified uncompressed (STORE) **bug-report `.zip`** bundling `diagnostics.txt` and all logs, **`--safe-mode`**, and **`--gpu-debug`** diagnostics.
- **Mod & Asset Pipeline (`mmep-assets`, `mmep-mod-codecs`, `mmep-net`):**
  - Multi-layer VFS (`Vanilla -> Programmer Art -> Jar-in-Jar -> Mods -> World datapacks/resourcepacks & Server resources.zip -> ResourcePacks`) supporting JSON block/item models, multipart rules, `uvlock`, Euler rotations, `forge:composite` / `neoforge:composite`, `forge:separate_transforms`, Wavefront OBJ (`.mtl`/`map_Kd`), `.mcmeta` animations, chromatic-safe modded foliage tinting, and biome colormaps.
  - **9 Built-in Clean-Room Mod Codecs (`libs/mmep-mod-codecs/`):** `LittleTiles` (sub-voxel grids `2..256`), `Chisels & Bits` (`16×16×16` greedy-meshed bits), `Yuushya Modelling` (`showblock`), `Create` (kinetic shafts/cogwheels/water wheels/crushing wheels, fluid pipes, pumps, 19-shape train tracks, belts, copycats, plus connected 8×8/4×4/2×2 casings/windows, multi-block Item Vaults & Fluid Tanks), `FramedBlocks` & Supplementaries `Mimic` frames, `Domum Ornamentum`, **Athena CTM** (`athena:ctm`/`pillar`/`giant`/`pane`), **Fusion & Chisel CTM** (47-tile 8×8, 4-quadrant 5×1 & 2×2, pillar, proxy, BuildersDelight panes), and **Declarative Modding API v2.1** (`mmep_adapter.json` `box`/`cylinder`/`sloped_roof`/`sign_board`, per-face textures, sortable in-app inspector in both **Resources** and **MMEP Settings**, & missing-block template generator — see [docs/MODDING_API.md](docs/MODDING_API.md)).
  - **Sandboxed Lua 5.4 Plugin Engine & MMEP Plugins Manager (`plugins/*.lua`):** drop external `.lua` block codecs into `plugins/` and manage them directly in **Resources → Плагины MMEP (Lua)** or **MMEP Settings** (enable/disable, import, generate starter templates, hot-reload). Strictly sandboxed (zero `os`/`io`/`package`/`debug`/`loadfile`, 50K op/block hook, 8 MiB RAM cap, 0% overhead on unmatched blocks) with built-in CTM & geometry helpers, paired with `mmep-cli inspect-mod` and **embedded in-binary AI skill & API docs** ([docs/MMEP_LUA_SKILL.md](docs/MMEP_LUA_SKILL.md) & [docs/MODDING_API.md](docs/MODDING_API.md) — right-click to copy for AI, save `.md`, or open even without an external `docs/` folder).
  - **Per-world-session isolation & hybrid datapack detection:** attach mods, resource packs, `client.jar` (auto-matching local launcher release & snapshot JARs such as `20w14infinite` or `26.3`), or a launcher instance directly to an active world tab without affecting other tabs or global defaults; auto-mount `<world>/resources.zip`, `<world>/datapacks/` (hybrid datapacks containing `assets/`), `<world>/resourcepacks/`, and cached server resource packs; filter 0-block datapacks from palette-missing client mods; and bulk-download missing mods from Modrinth.
  - Automatic launcher discovery (PrismLauncher / PolyMC / MultiMC / ModrinthApp / `.minecraft` / CurseForge / ATLauncher / GDLauncher / Legacy variants) plus user-defined custom launcher directories, **Prism-style 2-pane Modrinth API v2 catalog** with async project icons, summary details, & `.mrpack` installer, and official Mojang `client.jar` & Programmer Art downloader (SHA-1 verified).
- **Export Studio & Blender Add-on (`mmep-export`, `tools/blender`):**
  - **glTF 2.0 Binary (`.glb`)** with 16-bit normalized linear `COLOR_0` vertex colors, **Wavefront `.obj` + `.mtl`** (Blender 5.x-compatible RGBA `_alpha.png` masks with `R=G=B=A`, plus `textures/` conflict protection dialog supporting separate texture subdirectories, shared atlas, or overwrite), **Sponge Schematic v2 (`.schem`)** (with Mine-imator vanilla-only note for modded selections), and **offscreen HD PNG** (up to 8K, headless-safe, deterministic Auto-Fit 2.5D Indev / Ortho / Current View, optional SelectionBox GPU clipping & auto-Y, transparent background). Save dialogs default to Desktop/Documents and automatically append `.glb`/`.obj`/`.schem` extensions.
  - **Zero-Z-fighting 3D Geometry Export:** dedicated export double-sided face deduplication (enabled by default independently from 3D viewport backface culling), **CPU coplanar `Opaque + Cutout/Translucent` overlay compositing** (merging vanilla & modded grass-block overlays into a single cached Opaque texture and quad — eliminating Z-fighting at any distance even in Blender's stock glTF importer while cutting grass-side triangles by 50%), generalized coplanar sub-element micro-stratification, floor decal lift (`y=0`), and cross-species adjacent leaf micro-inset.
  - **Mineways-style 3D Export Controls (GLB, OBJ & CLI):** geometry splitting (`Monolithic`, `Split by Material`, `Split by Block Type`), texture modes (`Atlas`, `Individual PNGs`, `Solid Colors`), `Y-up`/`Z-up` axis orientation, `0°/90°/180°/270°` Y-rotation, and configurable atlas gutter.
  - Granular scene control: **unknown/missing block mode** (`Include` / `Separate` into `MMEP_Missing_Blocks` / `Exclude` with neighbor faces preserved + optional bright magenta highlight), **Display Entities separation** (`MMEP_DisplayEntities`), animatable block splitting with authentic pivots (doors, trapdoors, chests, fence gates, levers, pistons, signs, banners, heads, bells), and seamlessly aligned **split-tile exports** (`4/8/16/32` chunks per tile with global coordinates).
  - Crisp interactive `2D | 3D | 2.5D` preview (auto-loading 2D preview) and live triangle/file-size estimator.
  - Companion **Blender 3.6–5.x add-on `v0.9.0`** ([tools/blender/mmep_blender_import.py](tools/blender/mmep_blender_import.py), separately licensed under `GPL-3.0-or-later`) for crisp `Closest` pixel filtering, safe two-pass `COLOR_0` material wiring, opaque backface culling, EEVEE shadow pool sizing, `DITHERED` cutout alpha with `use_transparency_overlap = False` (Blender 4.2/5.x), anti-Z-fighting viewport clip tuning (`clip_start >= 0.1 m`), clean multi-object selection handling, and automatic `MMEP_Animatable/<Category>`, `MMEP_Missing_Blocks`, and `MMEP_DisplayEntities` collections.

## Building

Requires CMake 3.25+, Ninja, a C++20 compiler, `vcpkg`, and `glslangValidator` (Linux Vulkan), `dxc` (Windows Direct3D 12; optional `glslangValidator` embeds Vulkan SPIR-V alongside DXIL), or Apple Metal MSL shaders (embedded automatically on macOS).

```bash
# Linux x64 / ARM64 (Vulkan)
cmake --preset linux-release          # or linux-arm64-release on aarch64
cmake --build --preset linux-release -j
ctest --preset linux-release --output-on-failure

# Windows x64 / ARM64 (Direct3D 12 + optional Vulkan)
cmake --preset windows-release        # or windows-arm64-release (x64->ARM64 cross-compile via VCPKG_HOST_TRIPLET=x64-windows)
cmake --build --preset windows-release
ctest --preset windows-release --output-on-failure

# macOS Apple Silicon ARM64 (Native Metal)
cmake --preset macos-arm64-release
cmake --build --preset macos-arm64-release -j
ctest --preset macos-arm64-release --output-on-failure
```

## CLI Examples (`mmep-desktop` & `mmep-cli`)

```bash
# Desktop editor launch options
mmep-desktop --safe-mode
mmep-desktop --backend=d3d12   # or --backend=vulkan / --backend=auto
mmep-desktop --world /path/to/world --read-only --view=3d

# Headless CPU-only CLI utility (zero GPU/SDL dependencies)
mmep-cli inspect-world /path/to/world
mmep-cli inspect-mod /path/to/mod.jar --filter crate
mmep-cli check-mods /path/to/world --mods-dir /path/to/mods --jar client.jar
mmep-cli render-map /path/to/world --out map.png --jar client.jar
mmep-cli export /path/to/world --out scene.glb --min -32 60 -32 --max 32 120 32 --jar client.jar --split block --up-axis z --rotate 90 --plugins-dir ./plugins
mmep-cli schem-info house.schem
mmep-cli paste-schem /path/to/world house.schem --x 0 --y 64 --z 0 --rotate 90
mmep-cli gen-bench-world /tmp/mmep-demo --preset standard --chunks 32
mmep-cli versions --search 1.21
mmep-cli bench --chunks 32
```

## Documentation

- [docs/MODDING_API.md](docs/MODDING_API.md) — declarative `mmep_adapter.json` v1/v2 specification & VFS layering.
- [docs/MMEP_LUA_SKILL.md](docs/MMEP_LUA_SKILL.md) — sandboxed Lua 5.4 plugin API & AI skill guide for custom modded blocks / CTM.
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
