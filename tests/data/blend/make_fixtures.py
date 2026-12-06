import bpy, sys, math
out = sys.argv[-1]; kind = sys.argv[-2]
bpy.ops.wm.read_factory_settings(use_empty=True)
if kind == 'mesh':
    bpy.ops.mesh.primitive_monkey_add(location=(0,0,0))
    m = bpy.context.active_object
    mat = bpy.data.materials.new("Red"); mat.diffuse_color=(1.0,0.0,0.0,1); m.data.materials.append(mat)
    mat2 = bpy.data.materials.new("Blue"); mat2.diffuse_color=(0.0,0.0,1.0,1); m.data.materials.append(mat2)
    for i,p in enumerate(m.data.polygons): p.material_index = 1 if p.center.x > 0 else 0
    bpy.ops.mesh.primitive_cube_add(size=2, location=(4,0,0), rotation=(0,0,math.radians(45)))
    c = bpy.context.active_object
    bpy.ops.object.empty_add(location=(0,0,10))
    e = bpy.context.active_object
    c.parent = e  # parentinv is identity here: cube ends up at z = 10
    act = bpy.data.actions.new("Walk")
else:
    bpy.ops.curve.primitive_bezier_circle_add()
bpy.ops.wm.save_as_mainfile(filepath=out, compress='--compress' in sys.argv)
print("saved", out, bpy.app.version_string)
