# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 MMEP Contributors
#
# Independent Blender 3.6 - 5.x importer & material tuner for MMEP exports (.glb / .obj).
# Licensed separately under GPL-3.0-or-later for full compatibility with Blender Python API (bpy)
# and extensions.blender.org. Communicates with MMEP strictly via exported .glb / .obj files.
# NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.

bl_info = {
    "name": "MMEP World Importer (Minecraft GLB / OBJ)",
    "author": "MMEP Contributors",
    "version": (0, 9, 0),
    "blender": (3, 6, 0),
    "location": "File > Import > MMEP World (.glb / .obj) & 3D View > N-Panel > MMEP",
    "description": (
        "Imports MMEP .glb/.obj Minecraft world exports with crisp Closest pixel filtering, "
        "linear biome vertex tinting, opaque backface culling, anti-Z-fighting viewport clip tuning, "
        "EEVEE shadow pool tuning, alpha-clipped foliage, matte/water PBR shading, and auto-organized collections."
    ),
    "category": "Import-Export",
}

import os
import re
import bpy
from bpy.props import BoolProperty, CollectionProperty, EnumProperty, FloatProperty, StringProperty
from bpy_extras.io_utils import ImportHelper


def _set_input_if_exists(node, names, value):
    for name in names:
        sock = node.inputs.get(name)
        if sock is not None and not sock.is_linked:
            sock.default_value = value
            return True
    return False


def _mesh_color_attribute_name(obj):
    if obj.type != "MESH" or obj.data is None:
        return None
    mesh = obj.data
    if hasattr(mesh, "color_attributes") and len(mesh.color_attributes) > 0:
        for attr in mesh.color_attributes:
            if attr.name in ("COLOR_0", "Color", "Col"):
                return attr.name
        return mesh.color_attributes[0].name
    if hasattr(mesh, "vertex_colors") and len(mesh.vertex_colors) > 0:
        return mesh.vertex_colors[0].name
    return None


def _has_vertex_color_node(node_tree):
    if node_tree is None:
        return False
    for node in node_tree.nodes:
        if node.type in ("VERTEX_COLOR", "ATTRIBUTE"):
            return True
    return False


def _ensure_vertex_color_multiply(mat, color_attr_name):
    nt = mat.node_tree
    if nt is None or not color_attr_name or _has_vertex_color_node(nt):
        return

    bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
    if bsdf is None:
        return

    base_input = bsdf.inputs.get("Base Color")
    if base_input is None or not base_input.is_linked:
        return

    orig_link = base_input.links[0]
    from_socket = orig_link.from_socket
    nt.links.remove(orig_link)

    vcol = nt.nodes.new("ShaderNodeVertexColor")
    vcol.layer_name = color_attr_name
    vcol.location = (bsdf.location.x - 420.0, bsdf.location.y - 160.0)

    if bpy.app.version >= (3, 4, 0):
        mix = nt.nodes.new("ShaderNodeMix")
        mix.data_type = "RGBA"
        mix.blend_type = "MULTIPLY"
        mix.clamp_factor = True
        mix.inputs[0].default_value = 1.0  # Factor
        mix.location = (bsdf.location.x - 210.0, bsdf.location.y + 40.0)
        nt.links.new(from_socket, mix.inputs[6])  # A
        nt.links.new(vcol.outputs["Color"], mix.inputs[7])  # B
        nt.links.new(mix.outputs[2], base_input)  # Result
    else:
        mix = nt.nodes.new("ShaderNodeMixRGB")
        mix.blend_type = "MULTIPLY"
        mix.inputs["Fac"].default_value = 1.0
        mix.location = (bsdf.location.x - 210.0, bsdf.location.y + 40.0)
        nt.links.new(from_socket, mix.inputs["Color1"])
        nt.links.new(vcol.outputs["Color"], mix.inputs["Color2"])
        nt.links.new(mix.outputs["Color"], base_input)


def _classify_material(mat_name_lower):
    # 1. Explicit MMEP bucket suffix tags ALWAYS win over block-name substrings
    #    (strip optional _tRRGGBB tint, _tinted, _hXXXXXXXX collision hash, and Blender .001 suffix)
    base = re.sub(r"(_h[0-9a-f]{8})?(\.\d+)?$", "", mat_name_lower)
    base = re.sub(r"_tinted$", "", base)
    base = re.sub(r"_t[0-9a-f]{6}$", "", base)
    if base.endswith(("_opaque", "mmep_opaque")):
        return "opaque"
    if base.endswith(("_cutout", "mmep_cutout")):
        return "cutout"
    if base.endswith(("_blend", "_translucent", "mmep_translucent")):
        return "translucent"

    # 2. Explicit opaque exceptions whose names contain translucent/cutout substrings
    if any(k in mat_name_lower for k in (
        "packed_ice", "blue_ice", "honeycomb", "end_portal_frame", "grass_block", "glass_cutout",
        "tinted_glass_cutout", "glazed_terracotta", "slime_block_opaque"
    )):
        return "opaque"

    # 3. Fallback block-name heuristics for third-party / legacy OBJ exports
    tokens = set(re.split(r"[^a-z0-9]+", mat_name_lower))
    if ("ice" in tokens) or any(k in mat_name_lower for k in ("water", "stained_glass", "tinted_glass", "slime", "honey_block", "nether_portal", "end_portal")):
        return "translucent"
    if any(k in mat_name_lower for k in (
        "cutout", "leaves", "short_grass", "tall_grass", "seagrass", "flower", "vine",
        "sapling", "fern", "crop", "rail", "torch", "ladder", "bars", "glass"
    )):
        return "cutout"
    return "opaque"


def _ensure_use_nodes(id_block):
    if bpy.app.version < (5, 0, 0) and hasattr(id_block, "use_nodes"):
        id_block.use_nodes = True


def tune_mmep_objects(
    objects,
    matte_roughness=0.90,
    specular_level=0.12,
    apply_water_glass_pbr=True,
    wire_vertex_colors=True,
):
    tuned_materials = set()
    tuned_images = set()

    # Pass 1: discover COLOR_0 across ALL scene meshes sharing a material AND track materials
    # used by ANY mesh WITHOUT COLOR_0 (including unselected scene objects so partial selection
    # never blackens an unselected untinted mesh!).
    mat_color_attr = {}
    mat_used_without_color = set()
    if wire_vertex_colors:
        all_scan_objs = list(bpy.data.objects) if hasattr(bpy, "data") else list(objects)
        for obj in all_scan_objs:
            if obj.type != "MESH" or obj.data is None:
                continue
            ca = _mesh_color_attribute_name(obj)
            for slot in obj.material_slots:
                if slot.material is None:
                    continue
                if ca:
                    if slot.material.name not in mat_color_attr:
                        mat_color_attr[slot.material.name] = ca
                else:
                    mat_used_without_color.add(slot.material.name)

    cloned_tinted_by_name = {}
    for obj in objects:
        if obj.type != "MESH" or obj.data is None:
            continue

        obj_ca = _mesh_color_attribute_name(obj) if wire_vertex_colors else None
        for slot in obj.material_slots:
            mat = slot.material
            if mat is None:
                continue
            _ensure_use_nodes(mat)
            # Check explicit MMEP untinted slots BEFORE cloning!
            # Strip both MMEP _hXXXXXXXX collision hash and Blender .001 numeric suffixes.
            mat_name_l = mat.name.lower()
            mat_base_l = re.sub(r"(_h[0-9a-f]{8})?(\.\d+)?$", "", mat_name_l)
            is_mmep_untinted_slot = (
                mat_base_l in ("mmep_opaque", "mmep_cutout", "mmep_translucent", "mmep_atlas_translucent")
                or (
                    "_tinted" not in mat_base_l
                    and mat_base_l.endswith(("_opaque", "_cutout", "_blend", "_translucent"))
                )
            )
            # If this tinted mesh shares a non-untinted material also used by untinted meshes, duplicate
            # once per original material and reuse the clone across all tinted objects!
            if (not is_mmep_untinted_slot and obj_ca and mat.name in mat_used_without_color
                    and not _has_vertex_color_node(mat.node_tree)):
                orig_name = mat.name
                cloned = cloned_tinted_by_name.get(orig_name)
                if cloned is None:
                    cloned = mat.copy()
                    cloned.name = f"{orig_name}_Tinted"
                    cloned_tinted_by_name[orig_name] = cloned
                slot.material = cloned
                mat = cloned
                mat_color_attr[mat.name] = obj_ca
            if mat.name in tuned_materials:
                continue
            tuned_materials.add(mat.name)

            _ensure_use_nodes(mat)
            nt = mat.node_tree
            if nt is None:
                continue

            # 1. Crisp Minecraft pixel art: force Closest (Nearest) texture interpolation
            tex_nodes = [n for n in nt.nodes if n.type == "TEX_IMAGE"]
            for tex in tex_nodes:
                tex.interpolation = "Closest"
                if tex.image is not None and tex.image.name not in tuned_images:
                    tuned_images.add(tex.image.name)

            bsdf = next((n for n in nt.nodes if n.type == "BSDF_PRINCIPLED"), None)
            if bsdf is None:
                continue

            # 2. Ensure biome vertex tint (COLOR_0) multiplies Base Color ONLY when no untinted mesh shares this material
            #    and (for GLB multi-primitive meshes) ONLY on materials marked tinted or exclusively tinted.
            color_attr = (
                mat_color_attr.get(mat.name)
                if (mat.name not in mat_used_without_color and not is_mmep_untinted_slot)
                else None
            )
            if color_attr:
                _ensure_vertex_color_multiply(mat, color_attr)

            # 3. Configure alpha & roughness per voxel material bucket
            kind = _classify_material(mat.name.lower())
            is_blender_42_plus = bpy.app.version >= (4, 2, 0)
            if kind == "cutout":
                _set_input_if_exists(bsdf, ("Roughness",), matte_roughness)
                _set_input_if_exists(bsdf, ("Specular IOR Level", "Specular"), specular_level)
                mat.use_backface_culling = False
                if is_blender_42_plus:
                    if hasattr(mat, "surface_render_method"):
                        mat.surface_render_method = "DITHERED"
                else:
                    if hasattr(mat, "blend_method"):
                        mat.blend_method = "CLIP"
                    if hasattr(mat, "shadow_method"):
                        mat.shadow_method = "CLIP"
                if hasattr(mat, "alpha_threshold"):
                    mat.alpha_threshold = 0.5
                alpha_in = bsdf.inputs.get("Alpha")
                if alpha_in is not None:
                    # Legacy OBJ exports pointed map_d at the colored diffuse PNG, linking Color -> Alpha.
                    # Rewire to the diffuse texture's Alpha output for crisp cutout foliage in EEVEE/Cycles.
                    if alpha_in.is_linked:
                        lnk = alpha_in.links[0]
                        src_node = lnk.from_node
                        if src_node.type == "TEX_IMAGE" and src_node.image is not None:
                            img_name = src_node.image.name.lower()
                            if "_alpha" not in img_name and lnk.from_socket.name != "Alpha":
                                nt.links.remove(lnk)
                                nt.links.new(src_node.outputs["Alpha"], alpha_in)
                    elif tex_nodes:
                        alpha_tex = next(
                            (t for t in tex_nodes if t.image is not None and "_alpha" in t.image.name.lower()),
                            None,
                        )
                        if alpha_tex is not None:
                            nt.links.new(alpha_tex.outputs["Color"], alpha_in)
                        else:
                            nt.links.new(tex_nodes[0].outputs["Alpha"], alpha_in)

            elif kind == "translucent":
                mat.use_backface_culling = False
                if apply_water_glass_pbr:
                    _set_input_if_exists(bsdf, ("Roughness",), 0.08)
                    _set_input_if_exists(bsdf, ("Specular IOR Level", "Specular"), 0.50)
                    _set_input_if_exists(bsdf, ("IOR",), 1.333)
                else:
                    _set_input_if_exists(bsdf, ("Roughness",), 0.25)
                if is_blender_42_plus:
                    if hasattr(mat, "surface_render_method"):
                        mat.surface_render_method = "BLENDED"
                    if hasattr(mat, "use_transparency_overlap"):
                        mat.use_transparency_overlap = False
                else:
                    if hasattr(mat, "blend_method"):
                        mat.blend_method = "BLEND"
                    if hasattr(mat, "shadow_method"):
                        mat.shadow_method = "HASHED"
                if tex_nodes and bsdf.inputs.get("Alpha") is not None and not bsdf.inputs["Alpha"].is_linked:
                    nt.links.new(tex_nodes[0].outputs["Alpha"], bsdf.inputs["Alpha"])

            else:
                mat.use_backface_culling = True
                if not is_blender_42_plus and hasattr(mat, "blend_method"):
                    mat.blend_method = "OPAQUE"
                _set_input_if_exists(bsdf, ("Roughness",), matte_roughness)
                _set_input_if_exists(bsdf, ("Specular IOR Level", "Specular"), specular_level)
                _set_input_if_exists(bsdf, ("Transmission Weight", "Transmission"), 0.0)
                alpha_in = bsdf.inputs.get("Alpha")
                if alpha_in is not None:
                    if alpha_in.is_linked:
                        for lnk in list(alpha_in.links):
                            nt.links.remove(lnk)
                    alpha_in.default_value = 1.0

    return len(tuned_materials), len(tuned_images)


def _ensure_child_collection(parent_col, name):
    # Look up strictly inside parent_col (current scene) to avoid pulling collections from unrelated scenes!
    col = parent_col.children.get(name)
    if col is None:
        col = bpy.data.collections.new(name)
        parent_col.children.link(col)
    return col


def _move_object_to_collection(obj, target_col):
    if obj.name not in target_col.objects:
        target_col.objects.link(obj)
    for old_col in list(obj.users_collection):
        if old_col != target_col:
            old_col.objects.unlink(obj)


def organize_animatable_collections(context, objects):
    """Group MMEP animatable, missing-block, and display-entity objects into clean Blender collections."""
    root_scene_col = context.scene.collection
    moved = 0

    anim_objs = []
    missing_objs = []
    display_objs = []
    for o in objects:
        if o.type != "MESH":
            continue
        cat = str(o.get("mmep_category", ""))
        if o.get("mmep_missing_blocks") or cat == "MissingBlocks" or o.name.startswith("MMEP_Missing"):
            missing_objs.append(o)
        elif o.get("mmep_display_entities") or cat == "DisplayEntities" or o.name.startswith("MMEP_DisplayEntities"):
            display_objs.append(o)
        elif o.get("mmep_animatable") or o.name.startswith("MMEP_Anim_"):
            anim_objs.append(o)

    if missing_objs:
        miss_col = _ensure_child_collection(root_scene_col, "MMEP_Missing_Blocks")
        for obj in missing_objs:
            _move_object_to_collection(obj, miss_col)
            moved += 1

    if display_objs:
        disp_col = _ensure_child_collection(root_scene_col, "MMEP_DisplayEntities")
        for obj in display_objs:
            _move_object_to_collection(obj, disp_col)
            moved += 1

    if anim_objs:
        root_anim_col = _ensure_child_collection(root_scene_col, "MMEP_Animatable")
        cat_cols = {}
        for obj in anim_objs:
            cat = str(obj.get("mmep_category", ""))
            if not cat:
                parts = obj.name.split("_")
                cat = parts[2] if len(parts) >= 3 else "Other"
            col_name = f"MMEP_{cat}"
            sub_col = cat_cols.get(col_name)
            if sub_col is None:
                sub_col = _ensure_child_collection(root_anim_col, col_name)
                cat_cols[col_name] = sub_col
            _move_object_to_collection(obj, sub_col)
            moved += 1

    return moved


def configure_eevee_shadow_pool(context, target_mb_str):
    if target_mb_str == "KEEP":
        return None
    scene = context.scene
    eevee = getattr(scene, "eevee", None)
    if eevee is None or not hasattr(eevee, "shadow_pool_size"):
        return None
    prop = eevee.bl_rna.properties.get("shadow_pool_size")
    if prop is None:
        return None
    try:
        target_mb = int(target_mb_str)
    except ValueError:
        return None
    if prop.type == "ENUM":
        numeric_items = []
        for item in prop.enum_items:
            digits = "".join(ch for ch in item.identifier if ch.isdigit())
            if digits:
                numeric_items.append((int(digits), item.identifier))
        if not numeric_items:
            return None
        numeric_items.sort(key=lambda pair: pair[0])
        chosen = numeric_items[-1][1]
        for val, ident in numeric_items:
            if val >= target_mb:
                chosen = ident
                break
        eevee.shadow_pool_size = chosen
        return chosen
    if prop.type == "INT":
        clamped = max(prop.hard_min, min(prop.hard_max, target_mb))
        eevee.shadow_pool_size = clamped
        return str(clamped)
    return None


def configure_viewport_clip_anti_zfight(context):
    """Raise 3D Viewport clip_start to 0.1m (10x better depth precision) and clip_end for large worlds."""
    tuned_views = 0
    screen = getattr(context, "screen", None)
    if screen is None:
        return 0
    for area in screen.areas:
        if area.type != "VIEW_3D":
            continue
        for space in area.spaces:
            if space.type != "VIEW_3D":
                continue
            changed = False
            if getattr(space, "clip_start", 0.1) < 0.1:
                space.clip_start = 0.1
                changed = True
            if getattr(space, "clip_end", 1000.0) < 2500.0:
                space.clip_end = 2500.0
                changed = True
            if changed:
                tuned_views += 1
    return tuned_views


def setup_mmep_daylight_sky(context):
    scene = context.scene
    if scene.world is None:
        scene.world = bpy.data.worlds.new("MMEP_World")
    world = scene.world
    _ensure_use_nodes(world)
    nt = world.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputWorld")
    out.location = (300.0, 0.0)

    bg = nt.nodes.new("ShaderNodeBackground")
    bg.location = (80.0, 0.0)

    sky = nt.nodes.new("ShaderNodeTexSky")
    sky.location = (-180.0, 0.0)
    avail_sky_types = {i.identifier for i in sky.bl_rna.properties["sky_type"].enum_items}
    chosen_sky = None
    for candidate in ("MULTIPLE_SCATTERING", "NISHITA", "SINGLE_SCATTERING", "PREETHAM"):
        if candidate in avail_sky_types:
            sky.sky_type = candidate
            chosen_sky = candidate
            break
    if hasattr(sky, "sun_elevation"):
        sky.sun_elevation = 0.72  # ~41 degrees
    if hasattr(sky, "sun_rotation"):
        sky.sun_rotation = 0.65

    # Physical sky models (Nishita / Multiple / Single Scattering) output real-world luminance,
    # so a lower background strength yields balanced exposure under AgX/Filmic without clipping.
    if chosen_sky in ("MULTIPLE_SCATTERING", "NISHITA", "SINGLE_SCATTERING"):
        bg.inputs["Strength"].default_value = 0.14
    else:
        bg.inputs["Strength"].default_value = 0.65

    nt.links.new(sky.outputs["Color"], bg.inputs["Color"])
    nt.links.new(bg.outputs["Background"], out.inputs["Surface"])


class MMEP_OT_import_world(bpy.types.Operator, ImportHelper):
    """Import an MMEP .glb or .obj Minecraft world with crisp voxel shading"""

    bl_idname = "mmep.import_world"
    bl_label = "Import MMEP World (.glb / .obj)"
    bl_options = {"REGISTER", "UNDO"}

    filter_glob: StringProperty(
        default="*.glb;*.gltf;*.obj",
        options={"HIDDEN"},
    )
    directory: StringProperty(
        subtype="DIR_PATH",
        options={"HIDDEN"},
    )
    files: CollectionProperty(
        name="Files",
        type=bpy.types.OperatorFileListElement,
        options={"HIDDEN", "SKIP_SAVE"},
    )
    matte_roughness: FloatProperty(
        name="Voxel Roughness",
        description="Roughness for solid and cutout Minecraft blocks",
        default=0.90,
        min=0.0,
        max=1.0,
    )
    specular_level: FloatProperty(
        name="Voxel Specular",
        description="Specular intensity for matte blocks",
        default=0.12,
        min=0.0,
        max=1.0,
    )
    apply_water_glass_pbr: BoolProperty(
        name="Glossy Water & Glass",
        description="Set low roughness and IOR 1.333 for translucent water/glass materials",
        default=True,
    )
    wire_vertex_colors: BoolProperty(
        name="Ensure Biome Vertex Colors",
        description="Ensure COLOR_0 biome tint multiplies Base Color when present",
        default=True,
    )
    organize_animatable: BoolProperty(
        name="Organize Animatable Collections",
        description="Sort separated animatable blocks (MMEP_Anim_*) into MMEP_Animatable/<Category> collections",
        default=True,
    )
    setup_sky: BoolProperty(
        name="Setup Daylight Sky",
        description="Configure a clean procedural daylight sky world shader",
        default=False,
    )
    tune_viewport_clip: BoolProperty(
        name="Anti-Z-Fighting Clip Range",
        description="Set 3D View Clip Start >= 0.1m and Clip End >= 2500m to maximize depth-buffer precision",
        default=True,
    )
    eevee_shadow_pool: EnumProperty(
        name="EEVEE Shadow Pool",
        description="Raise Blender 4.2/5.x EEVEE virtual shadow pool to avoid shadow flicker on large worlds",
        items=(
            ("KEEP", "Keep Current", "Do not modify scene EEVEE shadow pool size"),
            ("1024", "1 GB (1024 MB)", "Set EEVEE shadow pool to 1024 MB (or max supported)"),
            ("1536", "1.5 GB (1536 MB)", "Set EEVEE shadow pool to 1536 MB (or max supported)"),
            ("2048", "2 GB (2048 MB)", "Set EEVEE shadow pool to 2048 MB (or max supported)"),
        ),
        default="1536",
    )

    def execute(self, context):
        paths = []
        if self.files and self.directory:
            for f in self.files:
                if f.name:
                    paths.append(os.path.join(self.directory, f.name))
        if not paths and self.filepath:
            paths.append(self.filepath)
        if not paths:
            self.report({"ERROR"}, "No files selected for MMEP import.")
            return {"CANCELLED"}

        before = set(bpy.data.objects)
        imported_files = 0
        for path in paths:
            ext = os.path.splitext(path)[1].lower()
            if ext in (".glb", ".gltf"):
                bpy.ops.import_scene.gltf(filepath=path)
                imported_files += 1
            elif ext == ".obj":
                # Detect MMEP Z-up OBJ exports so Blender does not apply a second +90 deg X rotation
                is_obj_z_up = False
                try:
                    with open(path, "rb") as fh:
                        head = fh.read(512).decode("utf-8", errors="ignore")
                        if "# Up-Axis: Z-up" in head:
                            is_obj_z_up = True
                except OSError:
                    pass
                if hasattr(bpy.ops.wm, "obj_import"):
                    if is_obj_z_up:
                        bpy.ops.wm.obj_import(filepath=path, forward_axis="Y", up_axis="Z")
                    else:
                        bpy.ops.wm.obj_import(filepath=path)
                else:
                    if is_obj_z_up:
                        bpy.ops.import_scene.obj(filepath=path, axis_forward="Y", axis_up="Z")
                    else:
                        bpy.ops.import_scene.obj(filepath=path)
                imported_files += 1
            else:
                self.report({"WARNING"}, f"Skipped unsupported file: {os.path.basename(path)}")

        if imported_files == 0:
            self.report({"ERROR"}, "No supported .glb/.gltf/.obj files were imported.")
            return {"CANCELLED"}

        imported = [obj for obj in bpy.data.objects if obj not in before]
        mat_count, img_count = tune_mmep_objects(
            imported,
            matte_roughness=self.matte_roughness,
            specular_level=self.specular_level,
            apply_water_glass_pbr=self.apply_water_glass_pbr,
            wire_vertex_colors=self.wire_vertex_colors,
        )

        anim_count = organize_animatable_collections(context, imported) if self.organize_animatable else 0

        if self.setup_sky:
            setup_mmep_daylight_sky(context)

        if self.tune_viewport_clip:
            configure_viewport_clip_anti_zfight(context)

        # Clean up noisy multi-hundred object orange outline selection after SplitByMaterial import
        if len(imported) > 8:
            for obj in imported:
                try:
                    obj.select_set(False)
                except RuntimeError:
                    pass
            root_empty = next((o for o in imported if o.type == "EMPTY" and o.parent is None), None)
            if root_empty is not None:
                try:
                    root_empty.select_set(True)
                    context.view_layer.objects.active = root_empty
                except RuntimeError:
                    pass

        pool_applied = configure_eevee_shadow_pool(context, self.eevee_shadow_pool)
        pool_note = f", EEVEE shadow pool={pool_applied}" if pool_applied else ""
        anim_note = f", {anim_count} animatable object(s)" if anim_count > 0 else ""
        tile_note = f" from {imported_files} tile(s)" if imported_files > 1 else ""

        self.report(
            {"INFO"},
            f"MMEP imported {len(imported)} object(s){tile_note}: tuned {mat_count} material(s), {img_count} pixel texture(s){anim_note}{pool_note}.",
        )
        return {"FINISHED"}


class MMEP_OT_tune_selected_materials(bpy.types.Operator):
    """Apply MMEP pixel-art Closest filtering and matte voxel PBR to selected meshes"""

    bl_idname = "mmep.tune_selected_materials"
    bl_label = "Tune Selected MMEP Materials"
    bl_options = {"REGISTER", "UNDO"}

    def execute(self, context):
        objs = list(context.selected_objects)
        if not objs:
            self.report({"WARNING"}, "Select one or more imported MMEP mesh objects first.")
            return {"CANCELLED"}
        mat_count, img_count = tune_mmep_objects(objs)
        self.report({"INFO"}, f"Tuned {mat_count} material(s) and {img_count} texture(s) to Closest pixel filtering.")
        return {"FINISHED"}


class MMEP_PT_viewport_panel(bpy.types.Panel):
    bl_label = "MMEP World Tools"
    bl_idname = "MMEP_PT_viewport_panel"
    bl_space_type = "VIEW_3D"
    bl_region_type = "UI"
    bl_category = "MMEP"

    def draw(self, context):
        layout = self.layout
        layout.operator(MMEP_OT_import_world.bl_idname, icon="IMPORT")
        layout.operator(MMEP_OT_tune_selected_materials.bl_idname, icon="SHADING_RENDERED")


def _menu_func_import(self, context):
    self.layout.operator(MMEP_OT_import_world.bl_idname, text="MMEP World (.glb / .obj)")


_CLASSES = (
    MMEP_OT_import_world,
    MMEP_OT_tune_selected_materials,
    MMEP_PT_viewport_panel,
)


def register():
    for cls in _CLASSES:
        bpy.utils.register_class(cls)
    bpy.types.TOPBAR_MT_file_import.append(_menu_func_import)


def unregister():
    bpy.types.TOPBAR_MT_file_import.remove(_menu_func_import)
    for cls in reversed(_CLASSES):
        bpy.utils.unregister_class(cls)


if __name__ == "__main__":
    register()
