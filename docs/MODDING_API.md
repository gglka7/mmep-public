# MMEP Modding & Asset Adapter API (v1)

MMEP renders and exports Minecraft Java Edition worlds (`1.2–26.4+`) **without running a JVM**.
Standard vanilla and modded JSON blockstates, models, multipart rules, `forge:composite`,
`neoforge:composite`, `forge:separate_transforms`, `forge:obj` / `neoforge:obj`, and nested
**Jar-in-Jar** assets (`META-INF/jars/*.jar`, `META-INF/jarjar/metadata.json`) work automatically.

For modded blocks that rely on **runtime code** (custom `BlockEntityRenderer`, dynamic tinting,
invisible helper blocks, or virtual blockstate aliases), MMEP provides a lightweight, safe,
declarative JSON adapter API: **`mmep_adapter.json`**.

---

## 1. Where to place `mmep_adapter.json`

MMEP discovers adapters in deterministic order (later sources override earlier entries):

1. Built-in MMEP defaults (`builtin:defaults`).
2. Inside any mounted mod JAR or resource pack in the Asset VFS:
   - `mmep_adapter.json` (pack root)
   - `assets/<modid>/mmep_adapter.json` (recommended for mod authors)
3. Next to the portable executable: `<exe_dir>/adapters/*.json`
4. User configuration directory:
   - Linux: `~/.config/mmep/adapters/*.json`
   - Windows: `%APPDATA%\mmep\adapters\*.json`

No compilation, no DLLs, and zero sandbox risk: invalid JSON files are skipped safely.

---

## 2. Schema v1 (`mmep_adapter.json`)

```json
{
  "schema_version": 1,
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
  }
}
```

### Fields

| Field | Type | Description |
|-------|------|-------------|
| `schema_version` | `int` | Currently `1`. |
| `hidden_technical_blocks` | `string[]` | Block IDs skipped cleanly during meshing and export (no missing-cube placeholders). |
| `block_aliases` | `object` | Maps a block ID to a replacement target block ID (string shortcut or `{ target, properties?, tint? }`). |
| `texture_aliases` | `object` | Remaps a virtual texture resource location to a real texture resource location. |
| `block_tints` | `object` | Biome colormap tint (`"grass"`, `"foliage"`, `"water"`) or fixed sRGB hex color (`"#RRGGBB"`). |
| `alpha_overrides` | `object` | Overrides detected alpha bucket: `"opaque"`, `"cutout"` (MASK), or `"translucent"` (BLEND). |

All IDs are normalized to lowercase and default to the `minecraft:` namespace when omitted.

---

## 3. Asset VFS Layering Priority

From lowest to highest precedence:
1. Vanilla `client.jar` (`VanillaBase`, order `0`)
2. Official `Programmer Art` (`VanillaBase`, order `10`, when enabled)
3. Nested **Jar-in-Jar** libraries inside a mod (`Mod`, mounted directly below parent mod)
4. Mounted mod JARs (`Mod`, user order)
5. Resource packs (`ResourcePack`, top pack wins)

---

## 4. Packaging in a Mod JAR (Fabric / NeoForge / Forge)

Place your adapter at:

```text
my-mod-1.0.0.jar
└── assets/
    └── mymod/
        └── mmep_adapter.json
```

MMEP automatically picks it up whenever a user mounts your JAR or opens a launcher instance
containing your mod.

---

## 5. Planned v2 Roadmap

- Parametric procedural geometry templates (`box`, `cylinder`, `sloped_roof`, `sign_board`).
- Per-modpack adapter export & sharing button directly inside MMEP Studio.
- Optional sandboxed scripting / C-ABI plugin interface after core 1.0 stabilizes.
