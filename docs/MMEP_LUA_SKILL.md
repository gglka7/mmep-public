# MMEP Sandboxed Lua 5.4 Plugin Skill & API Reference

> **Use this document as a Skill / System Prompt for AI assistants (Claude, Gemini, ChatGPT) or as a developer guide to generate external `.lua` block-codec plugins for MMEP.**

MMEP natively renders and exports standard Minecraft blockstates, Wavefront OBJ models, Fusion/Chisel/Athena CTM, Create mechanical & connected blocks, FramedBlocks, Domum Ornamentum, LittleTiles, Chisels & Bits, and Yuushya Modelling.  
For **custom Java-coded modded blocks** (connected textures, multiblock crates/cabinets, neighbor-reactive borders, or NBT-driven visuals), you can drop a single self-contained `.lua` file into MMEP's `plugins/` folder and click **Reload** in **Ресурсы → Плагины MMEP (Lua)** — no recompiling required!

---

## 1. Quick Workflow (Human + AI)

1. Inspect the target mod `.jar` using MMEP's CPU-only CLI:
   ```bash
   mmep-cli inspect-mod path/to/some_mod.jar --filter crate
   ```
   *(Pass `--json` for full machine-readable output or `--limit 200` for larger mods.)*
2. Give your AI assistant **this file (`MMEP_LUA_SKILL.md`)** + the output of `mmep-cli inspect-mod` + a short description (or screenshot) of how the blocks connect in-game.
3. Save the generated `.lua` script into MMEP's `plugins/` folder (open it via **Ресурсы → Плагины MMEP (Lua) → Открыть папку plugins/** or import via **+ Добавить плагин (.lua)...**).
4. Click **Обновить плагины** — MMEP compiles the plugin inside a strict Lua 5.4 sandbox and immediately updates both the 3D viewport and Blender GLB/OBJ exports.
5. In headless CLI exports, pass `--plugins-dir ./plugins` or `--plugin ./my_mod.lua` to `mmep-cli export`.

---

## 2. Sandbox Security & Performance Contract

MMEP runs Lua 5.4.7 in a hardened, zero-overhead sandbox:
- **Zero overhead on vanilla/unmatched blocks:** MMEP only invokes your plugin when a block ID matches your `handles` table.
- **No filesystem, network, OS, or dynamic loading:** `os`, `io`, `package`, `debug`, `coroutine`, `dofile`, `loadfile`, `load`, `collectgarbage`, and `string.dump` are removed (in fact, `os`/`io`/`package`/`debug` are not even compiled into MMEP).
- **Available standard libraries:** safe `base` (`pairs`, `ipairs`, `next`, `type`, `tostring`, `tonumber`, `select`, `pcall`, `xpcall`, `error`, `assert`, `rawget`, `rawset`, `setmetatable`, `getmetatable`, `print` [rate-limited]), `math`, `string` (without `dump`), `table`, `utf8`.
- **Hard execution limits:**
  - `100,000` VM instructions during module initialization; `50,000` instructions per `emit(ctx)` call.
  - `8 MiB` RAM cap per worker thread VM.
  - `1,024` emitted quads max per block.
  - Circuit breaker: if a script errors 16 times, MMEP safely disables it and displays the exact error in **Плагины MMEP (Lua)**.
- **Thread safety:** MMEP runs separate isolated Lua VMs per meshing worker thread — do not rely on shared mutable state across blocks.
- **Coordinate system:** Pixel coordinates `0..16` per block (`+X` East, `+Y` Up, `+Z` South). All built-in emit helpers automatically produce outward-facing CCW quads with zero mipmap bleed!

---

## 3. Plugin Structure

Every `.lua` file MUST return a table with `handles` and `emit`:

```lua
return {
    name = "My Mod Connected Blocks",      -- Required: display title in Plugins Manager
    version = "1.0.0",                     -- Optional: version string
    author = "YourName",                   -- Optional: author
    description = "Connected crates ...",  -- Optional: short description
    handles = {                            -- Required: exact block IDs or prefix globs ending with '*'
        "mymod:wooden_crate",
        "mymod:connected_*",
    },
    occluder = true,                       -- Optional: true (full opaque cube), false (non-full/transparent), or omit for auto

    emit = function(ctx)
        -- Emit quads via ctx.emit_* helpers.
        -- Return true if you handled the block; return false/nil to fall back to MMEP's built-in renderer.
        return true
    end,
}
```

---

## 4. Complete `ctx` API Reference

### Read-Only Block Context
- `ctx.block_id` (`string`): Full normalized block ID (e.g. `"mymod:wooden_crate"`).
- `ctx.x`, `ctx.y`, `ctx.z` (`integer`): World block coordinates.
- `ctx.props` (`table<string, string>`): Blockstate properties (e.g. `ctx.props.facing`, `ctx.props.axis`, `ctx.props.shape`).
- `ctx.nbt` (`table | nil`): Parsed BlockEntity NBT compound (bounded depth 6 / 256 entries), or `nil` if no BlockEntity exists.
- `ctx.neighbor(dx, dy, dz)` (`function` -> `table`): Queries a neighbor block (`dx, dy, dz` clamped to `-4..+4`). Returns:
  ```lua
  {
      id = "minecraft:air", -- full block ID
      props = { ... },      -- neighbor blockstate properties
      same_id = false,      -- true if neighbor.id == ctx.block_id
      same_state = false,   -- true if exact same runtime blockstate
      opaque = false,       -- true if full opaque neighbor cube
  }
  ```
- `ctx.has_texture(tex_id)` (`function` -> `boolean`): Checks whether texture `tex_id` (e.g. `"mymod:block/crate_sheet"`) exists in the mounted Asset VFS.

### Connected Texture Emission (Zero Mipmap Bleed!)

#### `ctx.emit_cube_ctm(opts)`
Emits all 6 faces of a cube (default `from = {0,0,0}`, `to = {16,16,16}`) with automatic opaque neighbor culling (`cull = true` by default).

```lua
ctx.emit_cube_ctm({
    mode = "rect_4x4",          -- CTM mode (see table below)
    sheet = "mymod:block/crate_connected", -- spritesheet texture ID
    texture = "mymod:block/crate",         -- base/fallback texture ID
    -- Optional connectivity override (defaults to same block ID):
    connect_to = { "mymod:crate", "mymod:crate_alt", "mymod:crate_*" },
    -- OR custom predicate function(dx, dy, dz) -> boolean:
    connect_fn = function(dx, dy, dz)
        local n = ctx.neighbor(dx, dy, dz)
        return n.same_id and n.props.facing == ctx.props.facing
    end,
    -- Optional per-face overrides (string shorthand or full options table):
    faces = {
        up = "mymod:block/crate_top",
        down = "mymod:block/crate_bottom",
        north = { mode = "rect_4x4", sheet = "mymod:block/crate_front_sheet" },
    },
    cull = true,                -- default true
    alpha = "opaque",           -- optional: "opaque" | "cutout" | "translucent"
    tint = nil,                 -- optional: "grass" | "foliage" | "water" | "#RRGGBB" | {r, g, b}
    emissive = 0,               -- optional: 0..15
    from = {0, 0, 0},           -- optional pixel bounds
    to = {16, 16, 16},
})
```

#### `ctx.emit_face_ctm(dir, opts)`
Same options as `emit_cube_ctm`, but emits a single face: `dir` is `"down"`, `"up"`, `"north"`, `"south"`, `"east"`, or `"west"`.

#### Supported `mode` Values
| `mode` | Texture Layout | Required Keys |
|---|---|---|
| `"ctm47"` / `"fusion_8x8"` | 47-tile OptiFine/Fusion 8×8 sheet (`128×128`) | `sheet` |
| `"create_8x8"` | 47-tile Create OMNIDIRECTIONAL 8×8 sheet (`128×128`) | `sheet` |
| `"rect_4x4"` / `"create_4x4"` | 4×4 rectangle sheet (`64×64`, e.g. vaults/tanks/crates) | `sheet` |
| `"create_2x2_h"` | 2×2 horizontal sheet (`32×32`) | `sheet` |
| `"create_2x2_v"` | 2×2 vertical sheet (`32×32`) | `sheet` |
| `"pieced_5x1"` | Fusion 5×1 4-quadrant pieced sheet (`80×16`) | `sheet` |
| `"ctm_2x2"` | Chisel base (`16×16`) + 2×2 `*-ctm.png` (`32×32`) | `texture`, `sheet` |
| `"athena_5"` | 5 separate textures composited per quadrant | `textures = { empty, center, horizontal, vertical, particle }` |
| `"grid"` | Explicit sub-tile `(tx, ty)` from a `(cols x rows)` sheet | `sheet`, `cols`, `rows`, `tx`, `ty` |
| `"single"` | Single texture (optional `uv = {u1,v1,u2,v2}`, `uv_rot = 0\|90\|180\|270`) | `texture` |

### Custom Geometry & Model Helpers

- **`ctx.emit_box(from, to, opts)`**: Axis-aligned box in `0..16` pixel coords.
  - `opts`: `texture`, `faces = { up=..., north=..., ... }`, `rotation_deg = deg | {rx, ry, rz}`, `origin = {ox, oy, oz}`, `uv = {u1, v1, u2, v2}`, `uv_rot`, `tint`, `alpha`, `emissive`, `cull` (default `false`).
- **`ctx.emit_quad(corners, uvs, texture, opts)`**: Custom outward-CCW quad.
  - `corners = { {x1,y1,z1}, {x2,y2,z2}, {x3,y3,z3}, {x4,y4,z4} }` in `0..16` coords.
  - `uvs = { {u1,v1}, {u2,v2}, {u3,v3}, {u4,v4} }` normalized `0..1`.
- **`ctx.emit_cylinder(center, radius, height, axis, segments, opts)`**: Watertight outward-CCW cylinder (`center = {cx,cy,cz}`, `radius`/`height` in pixels, `axis = "x"|"y"|"z"`, `segments = 4..24`, `opts.texture`, `opts.cap_texture`).
- **`ctx.emit_sloped_roof(from, to, opts)`**: Triangular prism roof rising toward `-Z` (`opts.rotation_deg` rotates around `origin`).
- **`ctx.emit_model(opts)`**: Renders the block's existing JSON model while swapping textures!
  ```lua
  ctx.emit_model({
      texture_overrides = {
          ["mymod:block/panel_single"] = "mymod:block/panel_center",
          -- ["*"] = "mymod:block/override_all",
      },
      cull = true,
  })
  ```

---

## 5. Ready-to-Use Examples

### Example 1 — Connected 2×2 Wooden Crate / Cabinet (4-Quadrant or 4×4 Sheet)
```lua
return {
    name = "Connected Storage Crates",
    version = "1.0.0",
    author = "MMEP Examples",
    description = "Connects adjacent crates seamlessly across horizontal and vertical faces",
    handles = { "examplemod:wooden_crate" },
    occluder = true,

    emit = function(ctx)
        local sheet = "examplemod:block/wooden_crate_connected"
        if not ctx.has_texture(sheet) then
            return false
        end
        ctx.emit_cube_ctm({
            mode = "rect_4x4",
            sheet = sheet,
            cull = true,
        })
        return true
    end,
}
```

### Example 2 — Directional Connected Carpet / Stepped Pad (Separate Neighbor Rules)
```lua
return {
    name = "Connected Stone Pads",
    version = "1.0.0",
    handles = { "examplemod:calcite_pad" },
    occluder = false,

    emit = function(ctx)
        ctx.emit_cube_ctm({
            mode = "athena_5",
            from = {0, 0, 0},
            to = {16, 8, 16},
            textures = {
                empty      = "examplemod:block/calcite_pad_empty",
                center     = "examplemod:block/calcite_pad_center",
                horizontal = "examplemod:block/calcite_pad_horiz",
                vertical   = "examplemod:block/calcite_pad_vert",
                particle   = "examplemod:block/calcite_pad_inner",
            },
            cull = false,
        })
        return true
    end,
}
```

### Example 3 — NBT-Driven Glowing Pedestal / Custom Variant
```lua
return {
    name = "NBT Glowing Pedestal",
    version = "1.0.0",
    handles = { "examplemod:pedestal" },
    occluder = false,

    emit = function(ctx)
        local active = ctx.nbt ~= nil and (ctx.nbt.Active == 1 or ctx.nbt.Powered == 1)
        ctx.emit_box({2, 0, 2}, {14, 4, 14}, { texture = "minecraft:block/polished_deepslate" })
        ctx.emit_cylinder({8, 10, 8}, 3.5, 12, "y", 12, {
            texture = active and "minecraft:block/sea_lantern" or "minecraft:block/deepslate_bricks",
            emissive = active and 15 or 0,
        })
        return true
    end,
}
```
