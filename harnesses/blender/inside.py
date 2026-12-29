# Runs inside Blender: blender ... --python this -- ADDON PORT OUTDIR
# Starts the MCP addon on PORT, then answers run(), which arrives through MCP.
# run leaves in OUTDIR report.txt (first character: 1 when it worked) and
# model.stl, .blend, .glb, .obj and .mtl as asked, or view.png when there is a view.
import sys, os, io, math, time, builtins, contextlib, importlib.util, traceback
import bpy, bmesh, numpy
from mathutils import Matrix, Vector

addon, port, out = sys.argv[sys.argv.index("--") + 1:][:3]

class Stop(Exception): pass

# ---- What a script can use without importing anything ----

def _object(name, bm, at):
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    mesh = bpy.data.meshes.new(name)
    bm.to_mesh(mesh)
    bm.free()
    o = bpy.data.objects.new(name, mesh)
    o.matrix_world = Matrix.Translation(Vector(at))
    bpy.context.scene.collection.objects.link(o)
    return o
def _positive(**sizes):
    for name, v in sizes.items():
        if not v > 0: raise ValueError(f"{name} must be greater than 0, not {v}")
def box(x, y, z, at=(0, 0, 0)):
    _positive(x=x, y=y, z=z)
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1, matrix=Matrix.Translation((0, 0, z / 2)) @ Matrix.Diagonal((x, y, z, 1)))
    return _object("box", bm, at)
def cylinder(r, h, at=(0, 0, 0), r2=None, sides=96):
    top = r if r2 is None else r2
    _positive(h=h, r=max(r, top), sides=sides)
    bm = bmesh.new()
    bmesh.ops.create_cone(bm, cap_ends=True, segments=sides, radius1=r, radius2=top, depth=h, matrix=Matrix.Translation((0, 0, h / 2)))
    if min(r, top) == 0: bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5)
    return _object("cylinder", bm, at)
def sphere(r, at=(0, 0, 0), sides=64):
    _positive(r=r, sides=sides)
    bm = bmesh.new()
    bmesh.ops.create_uvsphere(bm, u_segments=sides, v_segments=max(3, sides // 2), radius=r)
    return _object("sphere", bm, at)
def torus(r, thickness, at=(0, 0, 0)):
    _positive(r=r, thickness=thickness)
    n, k = 96, 32
    bm = bmesh.new()
    v = [[bm.verts.new(((r + thickness / 2 * math.cos(b)) * math.cos(a), (r + thickness / 2 * math.cos(b)) * math.sin(a), thickness / 2 * math.sin(b)))
          for b in (2 * math.pi * j / k for j in range(k))] for a in (2 * math.pi * i / n for i in range(n))]
    for i in range(n):
        for j in range(k): bm.faces.new((v[i][j], v[(i + 1) % n][j], v[(i + 1) % n][(j + 1) % k], v[i][(j + 1) % k]))
    return _object("torus", bm, at)
def extrude(points, h, at=(0, 0, 0)):
    _positive(h=h)
    bm = bmesh.new()
    face = bm.faces.new([bm.verts.new((p[0], p[1], 0)) for p in points])
    up = bmesh.ops.extrude_face_region(bm, geom=[face])["geom"]
    bmesh.ops.translate(bm, vec=(0, 0, h), verts=[g for g in up if isinstance(g, bmesh.types.BMVert)])
    return _object("extrusion", bm, at)
def lathe(points, at=(0, 0, 0), sides=96):      # a closed outline of (r, z), turned around Z
    if min(p[0] for p in points) < 0: raise ValueError("lathe: r cannot be negative")
    bm = bmesh.new()
    turn = [(math.cos(2 * math.pi * i / sides), math.sin(2 * math.pi * i / sides)) for i in range(sides)]
    points = [p for i, p in enumerate(points) if tuple(p) != tuple(points[i - 1])]
    rings = [[bm.verts.new((0, 0, z))] * sides if r == 0 else [bm.verts.new((r * c, r * s, z)) for c, s in turn] for r, z in points]
    for a, b in zip(rings, rings[1:] + rings[:1]):
        for i in range(sides):
            k = (i + 1) % sides
            face = list(dict.fromkeys((a[i], a[k], b[k], b[i])))
            if len(face) > 2: bm.faces.new(face)
    return _object("lathe", bm, at)
def tube(points, d, smooth=True, sides=32):     # a round bar through 3D points
    _positive(d=d)
    p = [Vector(q) for q in points]
    if len(p) < 2: raise ValueError("tube needs at least 2 points")
    if smooth and len(p) > 2:
        q = [2 * p[0] - p[1]] + p + [2 * p[-1] - p[-2]]
        p = [0.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - e) * t * t + (3 * b - a - 3 * c + e) * t ** 3)
             for a, b, c, e in zip(q, q[1:], q[2:], q[3:]) for t in (i / 12 for i in range(12))] + [p[-1]]
    way = [(b - a).normalized() for a, b in zip(p, p[1:])]
    side = way[0].orthogonal().normalized()
    bm, rings = bmesh.new(), []
    for i, c in enumerate(p):
        along = way[0] if i == 0 else way[-1] if i == len(p) - 1 else (way[i - 1] + way[i]).normalized()
        if i: side = way[i - 1].rotation_difference(way[min(i, len(way) - 1)]) @ side
        u = (side - along * side.dot(along)).normalized()
        v = along.cross(u)
        rings.append([bm.verts.new(c + d / 2 * (math.cos(t) * u + math.sin(t) * v)) for t in (2 * math.pi * k / sides for k in range(sides))])
    for a, b in zip(rings, rings[1:]):
        for k in range(sides): bm.faces.new((a[k], a[(k + 1) % sides], b[(k + 1) % sides], b[k]))
    bm.faces.new(rings[0]); bm.faces.new(rings[-1])
    return _object("tube", bm, (0, 0, 0))
def _paint(o, material):
    o.data.materials.clear()
    o.data.materials.append(material)
    o.data.polygons.foreach_set("material_index", [0] * len(o.data.polygons))
def color(o, c):                                # "#RRGGBB", or red, green and blue from 0 to 1
    if isinstance(c, str):
        h = c.lstrip("#")
        try:
            if len(h) != 6: raise ValueError
            c = [int(h[i:i + 2], 16) / 255 for i in (0, 2, 4)]
        except ValueError: raise ValueError(f'color must look like "#F7D02C", not "{c}"') from None
    c = [min(1, max(0, float(v))) for v in c[:3]]
    name = "#" + "".join(f"{round(v * 255):02X}" for v in c)
    m = bpy.data.materials.get(name)
    if not m:
        m = bpy.data.materials.new(name)
        light = [v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4 for v in c] + [1]
        m.diffuse_color = light                 # the window and look
        if not m.node_tree: m.use_nodes = True
        shader = next(n for n in m.node_tree.nodes if n.type == "BSDF_PRINCIPLED") # .blend and .glb
        shader.inputs["Base Color"].default_value = light
        shader.inputs["Roughness"].default_value = 0.6
    _paint(o, m)
    return o
def _bake(o):                                   # modifiers and transform become the mesh
    bpy.context.view_layer.update()
    mesh = bpy.data.meshes.new_from_object(o.evaluated_get(bpy.context.evaluated_depsgraph_get()))
    mesh.transform(o.matrix_world)
    if o.matrix_world.determinant() < 0: mesh.flip_normals()
    o.modifiers.clear()
    o.data = mesh
    o.matrix_world = Matrix.Identity(4)
    return o
def _clean(mesh):                                # booleans can leave slivers far too small to print
    bm = bmesh.new()
    bm.from_mesh(mesh)
    if any(not e.is_manifold for e in bm.edges):
        bmesh.ops.dissolve_degenerate(bm, dist=1e-4, edges=bm.edges)
        bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-4)
        bm.to_mesh(mesh)
    bm.free()
def _closed(mesh):
    bm = bmesh.new()
    bm.from_mesh(mesh)
    closed = all(e.is_manifold for e in bm.edges)
    bm.free()
    return closed
def _boolean(a, others, kind):
    for b in others:
        for o in (a, b):
            if not isinstance(o, bpy.types.Object): raise TypeError(f"expected an object, not {type(o).__name__}")
        _bake(a); _bake(b)
        if any(a.data.materials) or any(b.data.materials): # a part without a color must not take the other's
            if not any(a.data.materials): color(a, "#B8BCC4")
            if not any(b.data.materials): _paint(b, a.data.materials[0]) if kind != "UNION" else color(b, "#B8BCC4")
        m = a.modifiers.new("boolean", "BOOLEAN")
        # EXACT loses the whole solid when it touches itself, as a tube does in a tight bend; MANIFOLD needs closed ones
        solvers = [s.identifier for s in m.bl_rna.properties["solver"].enum_items]
        m.solver = "MANIFOLD" if "MANIFOLD" in solvers and _closed(a.data) and _closed(b.data) else "EXACT"
        m.operation, m.object, m.material_mode = kind, b, "TRANSFER"
        _clean(_bake(a).data)
        bpy.data.objects.remove(b)
    return a
def cut(a, *others): return _boolean(a, others, "DIFFERENCE")
def join(a, *others): return _boolean(a, others, "UNION")
def common(a, *others): return _boolean(a, others, "INTERSECT")
def round_edges(o, r, angle=30):
    _positive(r=r)
    m = o.modifiers.new("round", "BEVEL")
    m.width, m.segments, m.limit_method, m.angle_limit = r, 5, "ANGLE", math.radians(angle)
    return _bake(o)
def move(o, x=0, y=0, z=0):
    bpy.context.view_layer.update()
    o.matrix_world = Matrix.Translation((x, y, z)) @ o.matrix_world
    return o
def rotate(o, x=0, y=0, z=0):
    bpy.context.view_layer.update()
    for axis, deg in (("X", x), ("Y", y), ("Z", z)): o.matrix_world = Matrix.Rotation(math.radians(deg), 4, axis) @ o.matrix_world
    return o
def copy(o):
    c = o.copy()
    c.data = o.data.copy()
    bpy.context.scene.collection.objects.link(c)
    return c

# ---- Build ----

READY = dict(bpy=bpy, bmesh=bmesh, math=math, Vector=Vector, Matrix=Matrix)
for f in (box, cylinder, sphere, torus, extrude, lathe, tube, cut, join, common, round_edges, color, move, rotate, copy): READY[f.__name__] = f

def clear():
    if bpy.context.object and bpy.context.object.mode != "OBJECT": bpy.ops.object.mode_set(mode="OBJECT")
    for group in (bpy.data.objects, bpy.data.meshes, bpy.data.curves, bpy.data.materials, bpy.data.collections, bpy.data.cameras, bpy.data.lights):
        for x in list(group): group.remove(x)
    unit = bpy.context.scene.unit_settings
    unit.scale_length, unit.length_unit = 0.001, "MILLIMETERS"

def build(script, said):
    clear()
    folder = os.path.dirname(script)
    sys.path[:] = [folder] + [p for p in sys.path if p != folder]
    for name, m in list(sys.modules.items()):  # helpers of the project may have changed
        if (getattr(m, "__file__", None) or "").startswith(folder + "/"): del sys.modules[name]
    try:
        with open(script, encoding="utf-8") as f: code = compile(f.read(), script, "exec")
        with contextlib.redirect_stdout(said): exec(code, dict(READY, __name__="__main__", __file__=script))
    except BaseException as e:
        if not (isinstance(e, SystemExit) and not e.code):
            lines = [f"  line {t.lineno}: {t.line}" for t in traceback.extract_tb(e.__traceback__) if t.filename == script]
            if isinstance(e, SyntaxError) and e.filename == script: lines = [f"  line {e.lineno}: {(e.text or '').strip()}"]
            raise Stop("The script failed: " + type(e).__name__ + ": " + (e.msg if isinstance(e, SyntaxError) else str(e)) + "\n" + "\n".join(lines[-4:])
                       + ("\nIt printed:\n" + said.getvalue()[-2000:] if said.getvalue() else "")) from None
    if bpy.context.object and bpy.context.object.mode != "OBJECT": bpy.ops.object.mode_set(mode="OBJECT")
    bpy.context.view_layer.update()
    graph = bpy.context.evaluated_depsgraph_get()
    parts = []
    for o in list(bpy.context.scene.objects):
        if o.type not in ("MESH", "CURVE", "SURFACE", "FONT", "META") or o.hide_render or not o.visible_get(): continue
        mesh = bpy.data.meshes.new_from_object(o.evaluated_get(graph), depsgraph=graph)
        mesh.transform(o.matrix_world)
        if o.matrix_world.determinant() < 0: mesh.flip_normals()
        if mesh.polygons: parts.append((o.name, mesh))
    if not parts: raise Stop("The script ran but made no visible solid.")
    return parts

def corners(mesh):
    p = numpy.empty(len(mesh.vertices) * 3, dtype=numpy.float32)
    mesh.vertices.foreach_get("co", p)
    return p.reshape(-1, 3)
def bounds(meshes):
    p = numpy.concatenate([corners(m) for m in meshes])
    return p.min(0), p.max(0)

# ---- Measure ----

def measure(parts, said, solid):                 # solid: to print, so one closed piece on the bed
    size = lambda lo, hi: " x ".join(f"{d:.1f}" for d in hi - lo)
    low, high = bounds([m for _, m in parts])
    lines, wrong, faces = [], [], 0
    for name, mesh in parts:
        bm = bmesh.new()
        bm.from_mesh(mesh)
        lo, hi = bounds([mesh])
        bad = sum(not e.is_manifold for e in bm.edges)
        volume = bm.calc_volume(signed=True)
        seen, pieces = set(), 0
        faces += sum(len(f.verts) - 2 for f in bm.faces)
        for v in bm.verts if solid else ():
            if v in seen: continue
            pieces += 1
            todo = [v]
            while todo:
                w = todo.pop()
                if w in seen: continue
                seen.add(w)
                todo += [e.other_vert(w) for e in w.link_edges]
        bm.free()
        lines.append(f"- {name}: {size(lo, hi)} mm, z from {lo[2]:.1f} to {hi[2]:.1f}, volume {abs(volume) / 1000:.2f} cm3")
        if bad and not solid: pass
        elif bad: wrong.append(f"{name} is not a closed solid: {bad} bad edges")
        elif volume < 0: wrong.append(f"{name} is inside out")
        if pieces > 1: wrong.append(f"{name} is made of {pieces} separate surfaces: parts that do not touch, or a closed hole inside")
    if not solid: pass
    elif len(parts) > 1: wrong.append(f"there are {len(parts)} objects: use join() for one solid, and delete helpers left over; fine only if separate parts are wanted")
    if not solid: pass
    elif low[2] < -0.05: wrong.append(f"it goes below the bed: lowest z is {low[2]:.1f}")
    elif low[2] > 0.05: wrong.append(f"it floats above the bed: lowest z is {low[2]:.1f}")
    report = f"Size {size(low, high)} mm (X x Y x Z)\n" + "\n".join(lines[:30])
    report += "\nTo check:\n" + "\n".join("- " + w for w in wrong[:20]) if wrong else "\nClosed solid, standing on the bed." if solid else ""
    if not solid: report += f"\n{len(parts)} objects, {faces} triangles"
    if not solid and faces > 200000: report += ": heavy for the web, use fewer sides"
    if said.getvalue(): report += "\nThe script printed:\n" + said.getvalue()[-2000:]
    return report

def save_stl(parts, path):
    with open(path, "wb") as f:
        total = [len(m.loop_triangles) for _, m in parts if m.calc_loop_triangles() is None]
        f.write(b"ds4-gui, millimeters".ljust(80) + numpy.uint32(sum(total)).tobytes())
        for (_, m), n in zip(parts, total):
            which = numpy.empty(n * 3, dtype=numpy.int32)
            m.loop_triangles.foreach_get("vertices", which)
            t = numpy.zeros(n, dtype=[("n", "<f4", 3), ("p", "<f4", (3, 3)), ("a", "<u2")])
            t["p"] = corners(m)[which].reshape(-1, 3, 3)
            t["n"] = numpy.cross(t["p"][:, 1] - t["p"][:, 0], t["p"][:, 2] - t["p"][:, 0])
            t["n"] /= numpy.maximum(numpy.linalg.norm(t["n"], axis=1, keepdims=True), 1e-12)
            f.write(t.tobytes())

def save_files(parts, script, formats):
    path = lambda kind: os.path.join(out, "model." + kind)
    if "stl" in formats: save_stl(parts, path("stl"))
    if "blend" in formats: bpy.ops.wm.save_as_mainfile(filepath=path("blend"), copy=True, compress=True, check_existing=False)
    if not {"glb", "obj"} & set(formats): return
    old = bpy.context.window.scene if bpy.context.window else bpy.context.scene
    pack = bpy.data.scenes.new("pack")          # what was built, without modifiers or helpers
    pack.unit_settings.scale_length = 0.001
    things = []
    for name, mesh in parts:
        m = mesh.copy()
        m.polygons.foreach_set("use_smooth", [True] * len(m.polygons))
        m.set_sharp_from_angle(angle=math.radians(30))
        o = bpy.data.objects.new(name, m)
        pack.collection.objects.link(o)
        things.append((name, o))
    names = []
    for name, o in things:                      # the file gets the plain names, the scene gets them back
        twin = bpy.data.objects.get(name)
        if twin and twin != o: names.append((twin, name)); twin.name = "_" + name; o.name = name
    try:
        if bpy.context.window: bpy.context.window.scene = pack
        with bpy.context.temp_override(scene=pack, view_layer=pack.view_layers[0]):
            if "obj" in formats:
                bpy.ops.wm.obj_export(filepath=path("obj"), check_existing=False, export_materials=True, export_selected_objects=False)
                with open(path("obj"), encoding="utf-8") as f: text = f.read()
                with open(path("obj"), "w", encoding="utf-8") as f: f.write(text.replace("mtllib model.mtl", "mtllib " + os.path.basename(script)[:-3] + ".mtl", 1))
            if "glb" in formats:                # in meters, as glTF wants
                for _, o in things: o.data.transform(Matrix.Scale(0.001, 4))
                bpy.ops.export_scene.gltf(filepath=path("glb"), export_format="GLB", use_active_scene=True, export_apply=False, export_animations=False)
    finally:
        if bpy.context.window: bpy.context.window.scene = old
        for _, o in things:
            m = o.data
            bpy.data.objects.remove(o)
            bpy.data.meshes.remove(m)
        for o, name in names: o.name = name
        bpy.data.scenes.remove(pack)

# ---- Look ----

SIDES = {"front": (0, 0), "right": (90, 0), "back": (180, 0), "left": (-90, 0), "top": (0, 70), "bottom": (0, -70), "corner": (35, 32)}

def directions(view):                           # degrees around Z from the front, and above the horizon
    if view == "all": return [("corner", SIDES["corner"]), ("front", SIDES["front"]), ("right", SIDES["right"]), ("top", SIDES["top"])]
    if view in SIDES: return [(view, SIDES[view])]
    try:
        turn, up = (float(x) for x in view.split(","))
        return [(view, (turn, max(-89, min(89, up))))]
    except ValueError: raise Stop("view must be all, " + ", ".join(SIDES) + ', or "turn,up" in degrees such as "30,20"') from None

def beside(sheet, reference):                    # the reference on the left, as tall as the sheet
    try: image = bpy.data.images.load(reference, check_existing=False)
    except RuntimeError: raise Stop("reference must be a picture") from None
    full = len(sheet)
    try:
        w, h = image.size
        if not w or not h: raise Stop("reference must be a picture")
        k = full / max(w, h)
        w, h = max(1, round(w * k)), max(1, round(h * k))
        image.scale(w, h)
        px = numpy.array(image.pixels[:], dtype=numpy.float32).reshape(h, w, -1)
    finally: bpy.data.images.remove(image)
    if px.shape[2] < 3: px = numpy.repeat(px[:, :, :1], 3, axis=2)
    a = px[:, :, 3:4] if px.shape[2] > 3 else 1
    left = numpy.full((full, full, 4), 0.96, dtype=numpy.float32)
    left[:, :, 3] = 1
    y, x = (full - h) // 2, (full - w) // 2
    left[y:y + h, x:x + w, :3] = px[:, :, :3] * a + 0.96 * (1 - a)
    return numpy.concatenate((left, sheet), axis=1)
def picture(parts, views, path, reference):
    low, high = bounds([m for _, m in parts])
    center = (low + high) / 2
    points = numpy.concatenate([corners(m) for _, m in parts]) - center
    studio = bpy.data.scenes.new("studio")      # apart from what the user is looking at
    camera = bpy.data.cameras.new("studio")
    camera.type = "ORTHO"
    eye = bpy.data.objects.new("studio", camera)
    things = [bpy.data.objects.new("studio", m) for _, m in parts]
    for o in things + [eye]: studio.collection.objects.link(o)
    studio.camera = eye
    side = 320 if len(views) > 1 else 512
    r = studio.render
    r.engine = "BLENDER_WORKBENCH"
    r.resolution_x = r.resolution_y = side
    r.resolution_percentage = 100
    r.film_transparent = True
    r.image_settings.file_format = "PNG"
    studio.view_settings.view_transform = "Standard"
    s = studio.display.shading
    painted = any(any(m.materials) for _, m in parts)
    s.light, s.color_type, s.single_color, s.show_cavity, s.show_object_outline = "STUDIO", "MATERIAL" if painted else "SINGLE", (0.55, 0.65, 0.8), True, True
    full = side * (2 if len(views) > 1 else 1)
    sheet = numpy.ones((full, full, 4), dtype=numpy.float32)
    try:
        for i, (_, (turn, up)) in enumerate(views):
            a, b = math.radians(turn), math.radians(up)
            way = Vector((math.sin(a) * math.cos(b), -math.cos(a) * math.cos(b), math.sin(b)))
            across = Vector((math.cos(a), math.sin(a), 0))
            axes = Matrix((across, way.cross(across), way)) # right, up, towards the eye
            flat = numpy.abs(points @ numpy.array(axes, dtype=numpy.float32).T).max(0)
            deep = float(flat[2])
            camera.ortho_scale = max(float(flat[:2].max()) * 2.15, 0.01)
            camera.clip_start, camera.clip_end = 0.01, deep * 4 + 10
            eye.matrix_world = Matrix.Translation(Vector(center) + way * (deep * 2 + 5)) @ axes.transposed().to_4x4()
            r.filepath = os.path.join(out, "one.png")
            bpy.ops.render.render(write_still=True, scene=studio.name)
            image = bpy.data.images.load(r.filepath, check_existing=False)
            px = numpy.array(image.pixels[:], dtype=numpy.float32).reshape(side, side, 4)
            bpy.data.images.remove(image)
            if painted: px[:, :, :3] = numpy.minimum(1, px[:, :, :3] * 1.4) # the studio light darkens: yellow would look olive
            px[:, :, :3] = px[:, :, :3] * px[:, :, 3:] + 0.96 * (1 - px[:, :, 3:])
            px[:, :, 3] = 1
            if len(views) > 1: px[0, :, :3] = px[-1, :, :3] = px[:, 0, :3] = px[:, -1, :3] = 0.8
            x, y = (i % 2) * side, (0 if i > 1 or len(views) == 1 else side)
            sheet[y:y + side, x:x + side] = px
        if reference: sheet = beside(sheet, reference)
        done = bpy.data.images.new("sheet", sheet.shape[1], full)
        done.pixels = sheet.ravel()
        done.filepath_raw, done.file_format = path, "PNG"
        done.save()
        bpy.data.images.remove(done)
    finally:
        for o in things + [eye]: bpy.data.objects.remove(o)
        bpy.data.cameras.remove(camera)
        bpy.data.scenes.remove(studio)

# ---- Answer ----

def window():                                   # the 3D view, or nothing in the background
    for w in bpy.context.window_manager.windows:
        for a in w.screen.areas:
            if a.type == "VIEW_3D": return dict(window=w, area=a, region=next(r for r in a.regions if r.type == "WINDOW"))
    return {}
def show():                                     # frame the model for the user
    place = window()
    if not place: return
    v = place["area"].spaces.active
    v.clip_start, v.clip_end = 0.1, 100000
    v.overlay.grid_scale = 0.001
    with bpy.context.temp_override(**place): bpy.ops.view3d.view_all()

made_for = {}                                   # script: formats of its last model, so look judges it the same way
def run(script, view="", formats="stl", reference=""):
    said, good, parts = io.StringIO(), "1", []
    try:
        with bpy.context.temp_override(**window()):
            views = directions(view) if view else []
            parts = build(script, said)
            if not view: made_for[script] = formats.split(",")
            kinds = made_for.get(script, ["stl"])
            text = measure(parts, said, "stl" in kinds)
            if view:
                picture(parts, views, os.path.join(out, "view.png"), reference)
                text = ("Four views: top left from a corner, top right front, bottom left from the right, bottom right from above.\n" if len(views) > 1 else f"View: {view}.\n") + text
            else:
                save_files(parts, script, kinds)
                if kinds == ["stl"] and any(any(m.materials) for _, m in parts): text += "\nThe .stl has no colors: only the other formats keep them."
        show()
    except Stop as e: good, text = "0", str(e)
    except Exception: good, text = "0", "Something went wrong in Blender:\n" + traceback.format_exc()[-1500:]
    for _, m in parts: bpy.data.meshes.remove(m)
    with open(os.path.join(out, "report.txt"), "w") as f: f.write(good + text)

# ---- Start ----

for name, value in READY.items(): setattr(builtins, name, value) # also for code sent through MCP
builtins.ds4_run = run
sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location("blender_mcp_addon", addon)
mcp = importlib.util.module_from_spec(spec)
sys.modules["blender_mcp_addon"] = mcp
spec.loader.exec_module(mcp)
mcp._user_stopped_server = True                 # its own start would use the usual port
mcp.register()
clear()
server = bpy.types.blendermcp_server = mcp.BlenderMCPServer(host="127.0.0.1", port=int(port))
if bpy.app.background:                          # tests: the addon only starts with a window
    import socket, threading
    server.socket = socket.create_server(("127.0.0.1", int(port)))
    server.running = True
    threading.Thread(target=server._server_loop, daemon=True).start()
else: server.start()
if server.running: open(os.path.join(out, "ready"), "w").close()
while bpy.app.background:                       # and nobody else runs its queue
    server._drain_command_queue()
    time.sleep(0.01)
