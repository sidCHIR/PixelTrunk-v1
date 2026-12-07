# PixelTrunk: export a .blend for Unreal Engine as FBX.
#
# PixelTrunk runs this inside the user's own Blender, with no UI, no user add-ons and auto-run scripts disabled (so
# scripts packed inside a downloaded .blend never run):
#
#   blender --background --factory-startup --disable-autoexec FILE.blend --python-exit-code 3 --python THIS.py -- JOB.json
#
# JOB.json: {"out_dir", "report", "base_name", "per_object", "prefixes", "triangulate", "apply_modifiers",
#            "animations", "embed_textures", "taken": [names already used in this batch]}
# The report (JSON) lists every file written with what is in it and anything Unreal will not like.
#
# What "Unreal-ready" means here:
#   * Size: Blender works in metres, Unreal in centimetres. "FBX Units Scale" bakes the 100x into the file, so a
#     1 m cube imports as 100 uu with a scale of 1 (not 0.01 or 100).
#   * Smoothing groups exported per face, so Unreal doesn't warn "No smoothing group information".
#   * Triangulated with Blender's own result, so the shading you see in Blender is the one Unreal gets.
#   * Modifiers applied (mirror, bevel, subdivision ...): Unreal can't evaluate them.
#   * Each object becomes its own mesh with its pivot at the object's origin (kit pieces snap correctly), unless
#     "whole file" is asked for. UCX_/UBX_/USP_/UCP_ collision shapes go with the mesh they belong to.
#   * Rigs: no leaf bones, Y-primary bones, deform bones only, armature named "Armature" so Unreal doesn't add an
#     extra root bone, every action exported as its own animation.
#   * Textures embedded in the FBX, so Unreal creates the textures and materials on import.
#   * Names follow Unreal's conventions: SM_ static meshes, SK_ skeletal meshes, no spaces or dots.

import json
import os
import re
import sys
import traceback

import bpy

COLLISION_PREFIXES = ("UCX_", "UBX_", "USP_", "UCP_")
MESHLIKE = {"MESH", "CURVE", "SURFACE", "FONT", "META"}
HIGH_POLY_TRIANGLES = 300_000

report = {"ok": False, "blender": bpy.app.version_string, "outputs": [], "warnings": [], "error": ""}


def job_from_argv():
    argv = sys.argv
    args = argv[argv.index("--") + 1:] if "--" in argv else []
    if not args:
        raise RuntimeError("No job file given")
    with open(args[0], "r", encoding="utf-8") as f:
        return json.load(f)


def unreal_name(name):
    s = re.sub(r"[^A-Za-z0-9_]+", "_", name).strip("_")
    return s or "Mesh"


def is_collision(obj):
    return obj.name.upper().startswith(COLLISION_PREFIXES)


def collision_target(obj):
    # UCX_Crate_01 -> "Crate"; UCX_Crate -> "Crate"
    rest = obj.name[4:]
    return re.sub(r"_\d+$", "", rest)


def descendants(obj):
    out = []
    for c in obj.children:
        out.append(c)
        out.extend(descendants(c))
    return out


def exportable(obj, view_objects):
    if obj.name not in view_objects:
        return False
    if obj.type not in MESHLIKE and obj.type not in {"ARMATURE", "EMPTY"}:
        return False  # cameras, lights, grease pencil ...
    return is_collision(obj) or not obj.hide_render


def fbx_kwargs(job, path, skeletal):
    triangulate = bool(job.get("triangulate", True))
    kw = dict(
        filepath=path,
        check_existing=False,
        use_selection=True,
        use_active_collection=False,
        global_scale=1.0,
        apply_unit_scale=True,
        apply_scale_options="FBX_SCALE_UNITS",
        use_space_transform=True,
        bake_space_transform=False,
        object_types={"MESH", "ARMATURE", "EMPTY", "OTHER"},
        use_mesh_modifiers=bool(job.get("apply_modifiers", True)),
        use_mesh_modifiers_render=True,
        mesh_smooth_type="FACE",
        use_subsurf=False,
        use_mesh_edges=False,
        use_tspace=triangulate,  # tangents need triangles/quads; we triangulate first
        use_triangles=triangulate,
        colors_type="SRGB",
        use_custom_props=False,
        add_leaf_bones=False,
        primary_bone_axis="Y",
        secondary_bone_axis="X",
        use_armature_deform_only=True,
        armature_nodetype="NULL",
        bake_anim=bool(skeletal and job.get("animations", True)),
        bake_anim_use_all_bones=True,
        bake_anim_use_nla_strips=False,
        bake_anim_use_all_actions=True,
        bake_anim_force_startend_keying=True,
        bake_anim_step=1.0,
        bake_anim_simplify_factor=1.0,
        path_mode="COPY" if job.get("embed_textures", True) else "AUTO",
        embed_textures=bool(job.get("embed_textures", True)),
        batch_mode="OFF",
        axis_forward="-Z",
        axis_up="Y",
    )
    # Blender versions differ in which options exist (use_triangles, colors_type ...): pass only the known ones.
    known = set(bpy.ops.export_scene.fbx.get_rna_type().properties.keys())
    return {k: v for k, v in kw.items() if k in known}, ("use_triangles" in known)


def mesh_stats(objs, depsgraph):
    tris = 0
    issues = []
    for o in objs:
        if o.type not in MESHLIKE:
            continue
        ev = o.evaluated_get(depsgraph)
        try:
            me = ev.to_mesh()
        except RuntimeError:
            continue
        if me is None:
            continue
        tris += sum(max(0, len(p.vertices) - 2) for p in me.polygons)
        if o.type == "MESH" and len(me.polygons) and not is_collision(o) and len(me.uv_layers) == 0:
            issues.append(f"{o.name}: no UV map, so textures and lightmaps won't work (Unreal can't make lightmap UVs from nothing)")
        ev.to_mesh_clear()
        if o.matrix_world.determinant() < 0:
            issues.append(f"{o.name}: mirrored with a negative scale; faces may look inside-out in Unreal (apply the scale in Blender)")
    return tris, issues


def material_issues(objs):
    issues = []
    seen = set()
    for o in objs:
        for slot in getattr(o, "material_slots", []):
            m = slot.material
            if m is None or m.name in seen:
                continue
            seen.add(m.name)
            if not getattr(m, "use_nodes", True) or m.node_tree is None:
                continue
            nodes = m.node_tree.nodes
            if not any(n.type == "BSDF_PRINCIPLED" for n in nodes):
                issues.append(f"material {m.name}: not a Principled BSDF, so it arrives as a plain material (rebuild it in Unreal)")
            for n in nodes:
                if n.type == "TEX_IMAGE" and n.image is not None:
                    img = n.image
                    if img.packed_file is None and img.source == "FILE":
                        p = bpy.path.abspath(img.filepath)
                        if p and not os.path.exists(p):
                            issues.append(f"texture {os.path.basename(p) or img.name} (material {m.name}) is missing next to the .blend")
    return issues


def unique_name(base, taken):
    name = base
    n = 2
    while name.lower() in taken:
        name = f"{base}_{n}"
        n += 1
    taken.add(name.lower())
    return name


class TempState:
    """Remembers everything the export changes in the scene and puts it back (the .blend is never saved anyway,
    but per-object exports run one after another in the same session)."""

    def __init__(self):
        self.matrices = []
        self.hidden = []
        self.names = []
        self.modifiers = []

    def move(self, obj, offset):
        self.matrices.append((obj, obj.matrix_world.copy()))
        m = obj.matrix_world.copy()
        m.translation = m.translation - offset
        obj.matrix_world = m

    def show(self, obj):
        self.hidden.append((obj, obj.hide_get(), obj.hide_select, obj.hide_viewport))
        obj.hide_viewport = False
        obj.hide_select = False
        obj.hide_set(False)

    def rename(self, obj, name):
        self.names.append((obj, obj.name))
        obj.name = name

    def triangulate(self, obj):
        mod = obj.modifiers.new("PixelTrunk_Triangulate", "TRIANGULATE")
        if hasattr(mod, "keep_custom_normals"):
            mod.keep_custom_normals = True
        if hasattr(mod, "quad_method"):
            mod.quad_method = "BEAUTY"
        self.modifiers.append((obj, mod))

    def restore(self):
        for obj, mod in reversed(self.modifiers):
            obj.modifiers.remove(mod)
        for obj, name in reversed(self.names):
            obj.name = name
        for obj, m in reversed(self.matrices):
            obj.matrix_world = m
        for obj, hidden, hide_select, hide_viewport in reversed(self.hidden):
            obj.hide_viewport = hide_viewport
            obj.hide_select = hide_select
            obj.hide_set(hidden)


def export_group(job, root, objs, base_name, taken, offset):
    depsgraph = bpy.context.evaluated_depsgraph_get()
    skeletal = any(o.type == "ARMATURE" for o in objs)
    prefixes = bool(job.get("prefixes", True))
    stem = unreal_name(base_name)
    if prefixes:
        pre = "SK_" if skeletal else "SM_"
        if not stem.upper().startswith(("SM_", "SK_", "S_")):
            stem = pre + stem
    name = unique_name(stem, taken)
    path = os.path.join(job["out_dir"], name + ".fbx")

    tris, issues = mesh_stats(objs, depsgraph)
    issues += material_issues(objs)
    if tris > HIGH_POLY_TRIANGLES:
        issues.append(f"{tris:,} triangles: consider enabling Nanite for this mesh in Unreal")

    state = TempState()
    try:
        bpy.ops.object.select_all(action="DESELECT")
        for o in objs:
            state.show(o)
        if offset is not None:
            # Pivot at the object's origin: move the asset (and loose collision shapes) to the world origin.
            state.move(root, offset)
            for o in objs:
                if o is not root and o.parent is None:
                    state.move(o, offset)
        armature = next((o for o in objs if o.type == "ARMATURE"), None)
        if armature is not None and armature.name != "Armature" and "Armature" not in bpy.data.objects:
            state.rename(armature, "Armature")  # Unreal treats a node called "Armature" as the rig, not as a bone
        kwargs, native_triangles = fbx_kwargs(job, path, skeletal)
        if job.get("triangulate", True) and not native_triangles:
            for o in objs:
                if o.type == "MESH":
                    state.triangulate(o)
        for o in objs:
            o.select_set(True)
        bpy.context.view_layer.objects.active = root
        result = bpy.ops.export_scene.fbx(**kwargs)
        if "FINISHED" not in result:
            raise RuntimeError(f"Blender's FBX exporter returned {result}")
    finally:
        state.restore()

    actions = []
    if skeletal and job.get("animations", True):
        actions = [a.name for a in bpy.data.actions if a.users > 0 or a.use_fake_user]
    report["outputs"].append({
        "path": path,
        "name": name,
        "skeletal": skeletal,
        "triangles": tris,
        "objects": [o.name for o in objs if not is_collision(o)],
        "collision": [o.name for o in objs if is_collision(o)],
        "actions": actions,
        "warnings": issues,
    })


def groups_per_object(candidates):
    loose_collision = [o for o in candidates if is_collision(o) and (o.parent is None or o.parent not in candidates)]
    roots = []
    for o in candidates:
        if is_collision(o):
            continue
        if o.parent is not None and o.parent in candidates:
            continue
        if o.type == "EMPTY" and not any(d.type in MESHLIKE or d.type == "ARMATURE" for d in descendants(o)):
            continue  # an empty with nothing under it
        roots.append(o)
    # A mesh deformed by an armature belongs with that armature, even when it isn't parented to it.
    rig_of = {}
    for o in candidates:
        if o.type == "MESH":
            for m in o.modifiers:
                if m.type == "ARMATURE" and m.object is not None and m.object in candidates:
                    rig_of[o] = m.object
    groups = []
    for r in roots:
        if r in rig_of and r.parent is None:
            continue  # exported with its armature
        objs = [r] + [d for d in descendants(r) if d in candidates]
        if r.type == "ARMATURE":
            for mesh, rig in rig_of.items():
                if rig is r and mesh not in objs:
                    objs.append(mesh)
                    objs.extend(d for d in descendants(mesh) if d in candidates and d not in objs)
        member_names = {o.name for o in objs}
        for c in loose_collision:
            if collision_target(c) in member_names and c not in objs:
                objs.append(c)
        groups.append((r, objs))
    return groups


def main():
    job = job_from_argv()
    os.makedirs(job["out_dir"], exist_ok=True)
    try:
        import addon_utils
        addon_utils.enable("io_scene_fbx", default_set=True)
    except Exception:
        pass
    if bpy.context.object is not None and bpy.context.object.mode != "OBJECT":
        bpy.ops.object.mode_set(mode="OBJECT")

    scene = bpy.context.scene
    units = scene.unit_settings
    if units.system == "METRIC" and abs(units.scale_length - 1.0) > 1e-6:
        report["warnings"].append(f"The scene's unit scale is {units.scale_length:g}; sizes were converted, but check them once in Unreal")
    elif units.system == "IMPERIAL":
        report["warnings"].append("The scene uses imperial units; sizes were converted to centimetres")

    view_objects = set(o.name for o in bpy.context.view_layer.objects)
    candidates = [o for o in scene.objects if exportable(o, view_objects)]
    if not any(o.type in MESHLIKE or o.type == "ARMATURE" for o in candidates):
        raise RuntimeError("This file has no meshes to export (or they are all hidden from rendering)")

    taken = set(n.lower() for n in job.get("taken", []))
    if job.get("per_object", True):
        for root, objs in groups_per_object(candidates):
            export_group(job, root, objs, root.name, taken, root.matrix_world.translation.copy())
    else:
        roots = [o for o in candidates if o.parent is None or o.parent not in candidates]
        export_group(job, roots[0], candidates, job.get("base_name") or "Mesh", taken, None)

    if not report["outputs"]:
        raise RuntimeError("Nothing was exported")
    report["ok"] = True


if __name__ == "__main__":
    try:
        main()
    except Exception as e:  # report it to PixelTrunk instead of only printing it
        report["error"] = str(e) or e.__class__.__name__
        report["trace"] = traceback.format_exc()
    finally:
        try:
            path = job_from_argv().get("report")
            with open(path, "w", encoding="utf-8") as f:
                json.dump(report, f, indent=1)
        except Exception:
            traceback.print_exc()
    if not report["ok"]:
        sys.exit(3)
