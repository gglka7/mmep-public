# MMEP Modding & Asset Adapter API (v1 & v2)

MMEP renders and exports Minecraft Java Edition worlds (`1.2–26.4+`) **without running a JVM**.
Standard vanilla and modded JSON blockstates, models, multipart rules, `forge:composite`,
`neoforge:composite`, `forge:separate_transforms`, `forge:obj` / `neoforge:obj`, `fusion:model`,
`buildersdelight:connectedblockloader` / `connectedpaneloader`, `ctm` / `fusion` spritesheets,
and nested **Jar-in-Jar** assets (`META-INF/jars/*.jar`, `META-INF/jarjar/metadata.json`) work automatically.

For modded blocks that rely on **runtime code** (custom `BlockEntityRenderer`, dynamic tinting,
invisible helper blocks, virtual blockstate aliases, or custom parametric 3D shapes), MMEP provides:
1. **Modular built-in clean-room C++ codecs** (`libs/mmep-mod-codecs/`) for major building ecosystems.
2. **Declarative JSON Adapter API v1 & v2** (`mmep_adapter.json`) requiring zero recompilation.

---

## 1. Built-in Modular Mod Codecs (`mmep-mod-codecs`)

MMEP ships 8 stateless, thread-safe, clean-room (`MPL-2.0`) codecs evaluated in priority order:

| Priority | Codec | Supported Mod Ecosystems |
|----------|-------|--------------------------|
| `100` | `littletiles` | **LittleTiles** (`littletiles:tiles`): sub-voxel grids (`2..256`), ARGB tint, nested `children`, flush internal face culling. |
| `100` | `chisels_and_bits` | **Chisels & Bits** (`chiselsandbits:chiseled*`): 16×16×16 padded/spanning bit storage + 2D greedy per-slice meshing. |
| `95` | `yuushya_modelling` | **Yuushya Modelling** (`yuushya:showblock`): multi-entry `Blocks[]` with `ShowPos`, `ShowRotation`, `ShowScales`, `isShown`. |
| `92` | `create_mechanical` | **Create** & **Copycats+**: `create:belt` (all slopes + pulley + andesite/brass casing), `create:shaft`, `cogwheel`/`large_cogwheel`, `water_wheel`/`large_water_wheel`, `crushing_wheel`, `fluid_pipe`/`glass_fluid_pipe`, `mechanical_pump`, `create:track` (19 shapes), `copycat_panel`/`step`, `copycats:*` `Material` camouflage. |
| `90` | `framedblocks` | **FramedBlocks** (`framedblocks:*`) & **Supplementaries** (`Mimic` timber/daub frames): dynamic `camo` / `camo_two` / `Mimic` BlockEntity material camouflage. |
| `85` | `domum_ornamentum` | **Domum Ornamentum** (`domum_ornamentum:*`): `textureData` per-slot material re-texturing on shingled roofs, timber frames, doors & pillars. |
| `80` | `parametric_adapter_v2` | **Modding API v2** declarative `geometry_templates` (`box`, `cylinder`, `sloped_roof`, `sign_board` with `rotation_deg` and per-face `faces`) loaded from `mmep_adapter.json`. |
| `50` | `connected_textures` | **Fusion / Chisel CTM / Continuity / BuildersDelight**: 8-neighbor 4-quadrant compositing (`pieced` 5×1 & `*-ctm.png` 2×2), full 47-tile `full` (8×8), `pillar` (`-ctmv`), `simple` (4×4), `horizontal`/`vertical`, `pattern` NxM, `random`, `ctm.proxy` chains, and connected glass panes. |

In addition, modded foliage blocks inheriting `minecraft:block/leaves` (`tintindex: 0`) automatically inspect
texture chroma (`DecodedTexture::is_grayscale`) so pre-colored autumn/blossom leaves keep their true colors while
grayscale leaves still receive smooth biome tinting.

---

## 2. Where to place `mmep_adapter.json`

MMEP discovers adapters in deterministic order (later sources override earlier entries):

1. Built-in MMEP defaults (`builtin:defaults`).
2. Inside any mounted mod JAR or resource pack in the Asset VFS:
   - `mmep_adapter.json` (pack root)
   - `assets/<modid>/mmep_adapter.json` (recommended for mod authors)
3. Next to the portable executable: `<exe_dir>/adapters/*.json`
4. User configuration directory:
   - Linux: `~/.config/mmep/adapters/*.json`
   - Windows: `%APPDATA%\mmep\adapters\*.json`
   - macOS: `~/Library/Application Support/mmep/adapters/*.json`

No compilation, no DLLs, and zero sandbox risk: invalid JSON files are skipped safely.

---

## 3. Schema v1 & v2 (`mmep_adapter.json`)

```json
{
  "schema_version": 2,
  "hidden_technical_blocks": [
    "mymod:invisible_light_source",
    "mymod:multiblock_hitbox"
  ],
  "block_aliases": {
    "mymod:dynamic_copycat": {
      "target": "minecraft:smooth_stone",
      "properties": {
        "axis": "y"
      },
      "tint": "#C8D0DC"
    },
    "mymod:simple_proxy": "minecraft:oak_planks"
  },
  "texture_aliases": {
    "mymod:block/generated_top": "mymod:block/real_top"
  },
  "block_tints": {
    "mymod:biome_grass": "grass",
    "mymod:custom_leaves": "foliage",
    "mymod:spring_water": "water",
    "mymod:neon_panel": "#38BDF8"
  },
  "alpha_overrides": {
    "mymod:thick_ice": "translucent",
    "mymod:lattice": "cutout",
    "mymod:solid_hedge": "opaque"
  },
  "geometry_templates": {
    "mymod:copper_pipe": {
      "facing_rotate": false,
      "full_opaque": false,
      "primitives": [
        {
          "type": "cylinder",
          "center": [8, 8, 8],
          "radius": 3.5,
          "height": 16,
          "axis": "y",
          "segments": 12,
          "texture": "minecraft:block/copper_block"
        },
        {
          "type": "box",
          "from": [3, 0, 3],
          "to": [13, 3, 13],
          "texture": "minecraft:block/copper_block"
        }
      ]
    },
    "mymod:slate_roof": {
      "facing_rotate": true,
      "full_opaque": false,
      "rotation_deg": [0, 0, 0],
      "primitives": [
        {
          "type": "sloped_roof",
          "from": [0, 0, 0],
          "to": [16, 16, 16],
          "texture": "minecraft:block/deepslate_tiles",
          "faces": {
            "up": "minecraft:block/deepslate_tiles",
            "down": "minecraft:block/oak_planks",
            "north": "minecraft:block/stone_bricks",
            "east": "minecraft:block/stone_bricks",
            "west": "minecraft:block/stone_bricks"
          }
        }
      ]
    },
    "mymod:road_sign": {
      "facing_rotate": true,
      "full_opaque": false,
      "primitives": [
        {
          "type": "sign_board",
          "mount": "standing",
          "post": true,
          "post_width": 1.5,
          "post_texture": "minecraft:block/iron_block",
          "texture": "minecraft:block/iron_block",
          "rotation_deg": [0, 15, 0],
          "origin": [8, 8, 8],
          "faces": {
            "north": "mymod:block/stop_sign_front",
            "south": "minecraft:block/iron_block"
          }
        }
      ]
    }
  }
}
```

### Fields

| Field | Schema | Type | Description |
|-------|--------|------|-------------|
| `schema_version` | v1–v2 | `int` | `1` or `2` (backward compatible). |
| `hidden_technical_blocks` | v1+ | `string[]` | Block IDs skipped cleanly during meshing and export (no missing-cube placeholders). |
| `block_aliases` | v1+ | `object` | Maps a block ID to a replacement target block ID (string shortcut or `{ target, properties?, tint? }`). |
| `texture_aliases` | v1+ | `object` | Remaps a virtual texture resource location to a real texture resource location. |
| `block_tints` | v1+ | `object` | Biome colormap tint (`"grass"`, `"foliage"`, `"water"`) or fixed sRGB hex color (`"#RRGGBB"`). |
| `alpha_overrides` | v1+ | `object` | Overrides detected alpha bucket: `"opaque"`, `"cutout"` (MASK), or `"translucent"` (BLEND). |
| `geometry_templates` | **v2** | `object` | Maps a block ID to `{ facing_rotate?, full_opaque?, rotation_deg?, primitives: [...] }` (up to 64 primitives/block). `facing_rotate: true` rotates by blockstate `facing` (`north`/`east`/`south`/`west`) or standing `rotation` (`0..15`, 22.5° steps). |

### Parametric Primitive Types (`geometry_templates.<id>.primitives[]`)

All coordinates are in Minecraft `0..16` pixel units (clamped safely to `[-32..48]`).

**Common optional fields on every primitive:**
- `texture`: default texture resource ID for faces not overridden in `faces` (also resolved via `texture_aliases`).
- `faces`: per-face texture map `{ "up"?, "down"?, "north"?, "south"?, "east"?, "west"? }` (each value may be a string texture ID or `{ "texture": "..." }`). Missing faces fall back to `texture`.
- `rotation_deg`: local rotation in degrees — either a single number (Y-axis CW degrees) or a 3-element Euler array `[rx, ry, rz]` (`-360..360`). Also supported at the template rule level (`geometry_templates.<id>.rotation_deg`).
- `origin`: `[ox, oy, oz]` local rotation pivot in `0..16` pixel units (default `[8, 8, 8]`, block center).
- `tint`: `"grass"`, `"foliage"`, `"water"`, `"none"`, or `"#RRGGBB"`.
- `alpha`: `"opaque"`, `"cutout"`, or `"translucent"`.
- `emissive`: integer `0..15`.

| `type` | Parameters |
|--------|------------|
| `"box"` | `from: [x,y,z]`, `to: [x,y,z]` (+ common fields). Degenerate zero-area sliver faces are skipped automatically. |
| `"cylinder"` | `center: [x,y,z]`, `radius` (`0.05..32`), `height` (`0.05..48`), `axis` (`"x"\|"y"\|"z"`), `segments` (`4..24`) (+ common fields; `faces` maps `+axis`/`-axis` caps and dominant cardinal side directions). |
| `"sloped_roof"` | `from: [x,y,z]`, `to: [x,y,z]` (triangular prism rising toward `-Z` north; `faces.up` or `faces.south` textures the slope, `down` the soffit, `north`/`east`/`west` the vertical walls). |
| `"sign_board"` | `mount` (`"standing"` default \| `"wall"` \| `"hanging"`), optional `from`/`to` (auto-sized from `mount` when omitted), `post` (`bool`, default `true` for standing without custom bounds, `false` for wall/hanging), `post_width` (`0.25..8.0` px, default `1.34`), `post_texture` (optional), plus common fields (`north`/`south` front/back faces use full `[0..1]×[0..1]` UVs for crisp sign graphics). |

All IDs are normalized to lowercase and default to the `minecraft:` namespace when omitted.

---

## 4. Asset VFS Layering Priority

From lowest to highest precedence:
1. Vanilla `client.jar` (`VanillaBase`, order `0`)
2. Official `Programmer Art` (`VanillaBase`, order `10`, when enabled)
3. Nested **Jar-in-Jar** libraries inside a mod (`Mod`, mounted directly below parent mod)
4. Mounted mod JARs (`Mod`, user order)
5. Resource packs (`ResourcePack`, top pack wins)

---

## 5. Packaging in a Mod JAR (Fabric / NeoForge / Forge)

Place your adapter at:

```text
my-mod-1.0.0.jar
└── assets/
    └── mymod/
        └── mmep_adapter.json
```

MMEP automatically picks it up whenever a user mounts your JAR or opens a launcher instance
containing your mod.
