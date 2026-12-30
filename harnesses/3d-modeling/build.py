# Builds the solids of a script without Blender: build.py SCRIPT FORMATS
# The script was written by a model, so it runs in a second process, locked in a
# sandbox (of macOS, or bubblewrap on Linux), that can only leave its files in a temporary folder. This one
# checks them and puts them next to the script.
import ctypes, io, json, math, os, shutil, stat, subprocess, sys, tempfile, traceback

KINDS = ("stl", "glb", "obj", "mtl")
FILE_MAX = 200 << 20
TIMEOUT = 170

class Stop(Exception): pass

# ---- What a script can use without importing anything. The Blender harness has the same functions. ----

GRAY = "#B8BCC4"
made = []                                       # every object still there, in order

class Solid:
    def __init__(self, name, shape, at=(0, 0, 0)):
        self.name, self.shape = name, shape.translate([float(v) for v in at])
        self.colors = {}                        # the part it came from: its color
        made.append(self)
    def __getattr__(self, name):
        raise AttributeError(f"an object has only a name here: .{name} needs Blender")

def _positive(**sizes):
    for name, v in sizes.items():
        if not v > 0: raise ValueError(f"{name} must be greater than 0, not {v}")
def _outline(points):
    s = CrossSection.non_zero([(float(p[0]), float(p[1])) for p in points])
    if s.is_empty(): raise ValueError("the outline encloses nothing")
    return s
def _circle(r, sides, start=0.0):
    return [(r * math.cos(start + 2 * math.pi * i / sides), r * math.sin(start + 2 * math.pi * i / sides)) for i in range(sides)]
def box(x, y, z, at=(0, 0, 0)):
    _positive(x=x, y=y, z=z)
    return Solid("box", Manifold.cube([x, y, z]).translate([-x / 2, -y / 2, 0]), at)
def cylinder(r, h, at=(0, 0, 0), r2=None, sides=96):
    top = r if r2 is None else r2
    _positive(h=h, r=max(r, top), sides=sides)
    if min(r, top) < 0: raise ValueError("a radius cannot be negative")
    big = _outline(_circle(max(r, top), sides, math.pi / 2)) # a corner on +Y, as in Blender
    m = Manifold.extrude(big, h, scale_top=[min(r, top) / max(r, top)] * 2)
    if top > r: m = m.mirror([0, 0, 1]).translate([0, 0, h])
    return Solid("cylinder", m, at)
def sphere(r, at=(0, 0, 0), sides=64):
    _positive(r=r, sides=sides)
    n = max(3, sides // 2)
    half = [(0, -r)] + [(r * math.sin(math.pi * i / n), -r * math.cos(math.pi * i / n)) for i in range(1, n)] + [(0, r)]
    return Solid("sphere", Manifold.revolve(_outline(half), sides), at)
def torus(r, thickness, at=(0, 0, 0)):
    _positive(r=r, thickness=thickness)
    return Solid("torus", Manifold.revolve(_outline([(r + x, z) for x, z in _circle(thickness / 2, 32)]), 96), at)
def extrude(points, h, at=(0, 0, 0)):
    _positive(h=h)
    return Solid("extrusion", Manifold.extrude(_outline(points), h), at)
def lathe(points, at=(0, 0, 0), sides=96):      # a closed outline of (r, z), turned around Z
    if min(p[0] for p in points) < 0: raise ValueError("lathe: r cannot be negative")
    return Solid("lathe", Manifold.revolve(_outline(points), sides), at)
def tube(points, d, smooth=True, sides=32):     # a round bar through 3D points
    _positive(d=d)
    p = [numpy.array(q, dtype=float) for q in points]
    p = [q for i, q in enumerate(p) if not i or numpy.linalg.norm(q - p[i - 1]) > 1e-9]
    if len(p) < 2: raise ValueError("tube needs at least 2 points")
    if smooth and len(p) > 2:
        q = [2 * p[0] - p[1]] + p + [2 * p[-1] - p[-2]]
        p = [0.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - e) * t * t + (3 * b - a - 3 * c + e) * t ** 3)
             for a, b, c, e in zip(q, q[1:], q[2:], q[3:]) for t in (i / 12 for i in range(12))] + [p[-1]]
    unit = lambda v: v / max(numpy.linalg.norm(v), 1e-12)
    way = [unit(b - a) for a, b in zip(p, p[1:])]
    side, rings = unit(numpy.cross(way[0], numpy.eye(3)[numpy.argmin(numpy.abs(way[0]))])), []
    for i, c in enumerate(p):
        old, new = way[max(i - 1, 0)], way[min(i, len(way) - 1)]
        along = unit(old + new) if numpy.linalg.norm(old + new) > 1e-6 else new
        axis, cos = numpy.cross(old, new), float(old @ new)
        if cos > -0.999999: side = side * cos + numpy.cross(axis, side) + axis * (axis @ side) / (1 + cos)
        u = unit(side - along * (side @ along))
        v = numpy.cross(along, u)
        rings += [c + d / 2 * (x * u + y * v) for x, y in _circle(1, sides)]
    n, last = sides, (len(p) - 1) * sides
    faces = [(0, k + 1, k) for k in range(1, n - 1)] + [(last, last + k, last + k + 1) for k in range(1, n - 1)]
    for a in range(0, last, n):
        for k in range(n):
            j = (k + 1) % n
            faces += [(a + k, a + j, a + n + j), (a + k, a + n + j, a + n + k)]
    m = Manifold(Mesh(numpy.array(rings, dtype=numpy.float32), numpy.array(faces, dtype=numpy.uint32)))
    if m.is_empty(): raise ValueError("tube: these points do not make a solid")
    return Solid("tube", m)
def color(o, c):                                # "#RRGGBB", or red, green and blue from 0 to 1
    _check(o)
    if isinstance(c, str):
        h = c.lstrip("#")
        try:
            if len(h) != 6: raise ValueError
            c = [int(h[i:i + 2], 16) / 255 for i in (0, 2, 4)]
        except ValueError: raise ValueError(f'color must look like "#F7D02C", not "{c}"') from None
    o.shape = o.shape.as_original()
    o.colors = {o.shape.original_id(): "#" + "".join(f"{round(min(1, max(0, float(v))) * 255):02X}" for v in c[:3])}
    return o
def _check(*all):
    for o in all:
        if not isinstance(o, Solid): raise TypeError(f"expected an object, not {type(o).__name__}")
        if not any(o is m for m in made): raise ValueError(f"{o.name} was already used up by cut, join or common: use copy() first")
def _boolean(a, others, kind):
    for b in others:
        _check(a, b)
        if a is b: raise ValueError("an object cannot be combined with itself: use copy()")
        if a.colors or b.colors:                # a part without a color must not take the other's
            if not a.colors: color(a, GRAY)
            if not b.colors: color(b, GRAY if kind == OpType.Add else next(iter(a.colors.values())))
        a.shape = Manifold.batch_boolean([a.shape, b.shape], kind)
        a.colors = {**a.colors, **b.colors}
        made[:] = [m for m in made if m is not b]
    return a
def cut(a, *others): return _boolean(a, others, OpType.Subtract)
def join(a, *others): return _boolean(a, others, OpType.Add)
def common(a, *others): return _boolean(a, others, OpType.Intersect)
def round_edges(o, r, angle=30):                # a ball of radius r rolls inside: only outer edges get round
    _check(o)
    _positive(r=r)
    if len(set(o.colors.values())) > 1: raise ValueError("round_edges: round the parts before joining different colors")
    if o.shape.num_tri() > 20000: raise ValueError("round_edges: the shape is too detailed, round it before cutting and joining")
    ball = Manifold.sphere(r, 20)
    inner = o.shape.minkowski_difference(ball)
    if inner.is_empty(): raise ValueError(f"round_edges: {r} is too much for the thickness of {o.name}")
    before, parts = o.shape.volume(), len(o.shape.decompose())
    o.shape = inner.minkowski_sum(ball).simplify(0.001)
    if o.shape.volume() < before / 2 or len(o.shape.decompose()) != parts: raise ValueError(f"round_edges: {r} is too much for the thickness of {o.name}")
    if o.colors: color(o, next(iter(o.colors.values())))
    return o
def move(o, x=0, y=0, z=0):
    _check(o)
    o.shape = o.shape.translate([x, y, z])
    return o
def rotate(o, x=0, y=0, z=0):
    _check(o)
    o.shape = o.shape.rotate([x, y, z])
    return o
def copy(o):
    _check(o)
    c = Solid(o.name, o.shape)
    c.colors = dict(o.colors)
    return c

# ---- Build and measure ----

def build(script, said):
    import contextlib, importlib.machinery
    folder = os.path.dirname(script)
    sys.path.insert(0, folder)
    ready = dict(math=math)
    for f in (box, cylinder, sphere, torus, extrude, lathe, tube, cut, join, common, round_edges, color, move, rotate, copy): ready[f.__name__] = f
    import builtins
    for name, f in ready.items(): setattr(builtins, name, f) # also for the helpers it imports
    try:
        with open(script, encoding="utf-8") as f: code = compile(f.read(), script, "exec")
        with contextlib.redirect_stdout(said): exec(code, dict(ready, __name__="__main__", __file__=script))
    except BaseException as e:
        if not (isinstance(e, SystemExit) and not e.code):
            lines = [f"  line {t.lineno}: {t.line}" for t in traceback.extract_tb(e.__traceback__) if t.filename == script]
            if isinstance(e, SyntaxError) and e.filename == script: lines = [f"  line {e.lineno}: {(e.text or '').strip()}"]
            why = "\nThere is no Blender here: use the ready-made functions." if any(w in str(e) for w in ("bpy", "bmesh", "mathutils", "Vector", "Matrix")) else ""
            raise Stop("The script failed: " + type(e).__name__ + ": " + (e.msg if isinstance(e, SyntaxError) else str(e)) + "\n" + "\n".join(lines[-4:]) + why
                       + ("\nIt printed:\n" + said.getvalue()[-2000:] if said.getvalue() else "")) from None
    parts, names = [], set()
    for o in made:
        if o.shape.is_empty(): continue
        name, n = str(o.name), 1
        while name in names: name, n = f"{o.name}.{n:03d}", n + 1
        names.add(name)
        parts.append((name, o.shape, o.colors))
    if not parts: raise Stop("The script ran but made no visible solid.")
    return parts

def measure(parts, said, solid):                 # solid: to print, so one closed piece on the bed
    size = lambda b: " x ".join(f"{b[i + 3] - b[i]:.1f}" for i in range(3))
    boxes = [m.bounding_box() for _, m, _ in parts]
    whole = [min(b[i] for b in boxes) for i in range(3)] + [max(b[i] for b in boxes) for i in range(3, 6)]
    lines, wrong = [], []
    for (name, m, _), b in zip(parts, boxes):
        lines.append(f"- {name}: {size(b)} mm, z from {b[2]:.1f} to {b[5]:.1f}, volume {m.volume() / 1000:.2f} cm3")
        pieces = len(m.decompose()) if solid else 1
        if pieces > 1: wrong.append(f"{name} is made of {pieces} separate surfaces: parts that do not touch, or a closed hole inside")
    if solid and len(parts) > 1: wrong.append(f"there are {len(parts)} objects: use join() for one solid; fine only if separate parts are wanted")
    if solid and whole[2] < -0.05: wrong.append(f"it goes below the bed: lowest z is {whole[2]:.1f}")
    if solid and whole[2] > 0.05: wrong.append(f"it floats above the bed: lowest z is {whole[2]:.1f}")
    report = f"Size {size(whole)} mm (X x Y x Z)\n" + "\n".join(lines[:30])
    report += "\nTo check:\n" + "\n".join("- " + w for w in wrong[:20]) if wrong else "\nClosed solid, standing on the bed." if solid else ""
    if not solid:
        faces = sum(m.num_tri() for _, m, _ in parts)
        report += f"\n{len(parts)} objects, {faces} triangles" + (": heavy for the web, use fewer sides" if faces > 200000 else "")
    if said.getvalue(): report += "\nThe script printed:\n" + said.getvalue()[-2000:]
    return report

# ---- Files ----

def pieces(shape, colors):                      # one for each color: name, points, normals, triangles
    mesh = shape.calculate_normals(30).to_mesh()
    p, t = numpy.asarray(mesh.vert_properties), numpy.asarray(mesh.tri_verts)
    starts, ids = list(mesh.run_index), list(mesh.run_original_id)
    by = {}
    for i, k in enumerate(ids):
        if starts[i + 1] > starts[i]: by.setdefault(colors.get(k), []).append(t[starts[i] // 3:starts[i + 1] // 3])
    for c, runs in by.items():
        used, index = numpy.unique(numpy.concatenate(runs), return_inverse=True)
        yield c, p[used, :3], p[used, 3:6], index.reshape(-1, 3)
def upright(v): return numpy.stack([v[:, 0], v[:, 2], -v[:, 1]], axis=1).astype("<f4") # Y is up in .glb and .obj
def rgb(c): return [int(c[i:i + 2], 16) / 255 for i in (1, 3, 5)]

def save_stl(parts, path):
    with open(path, "wb") as f:
        meshes = [m.to_mesh() for _, m, _ in parts]
        f.write(b"ds4-gui, millimeters".ljust(80) + numpy.uint32(sum(len(m.tri_verts) for m in meshes)).tobytes())
        for m in meshes:
            t = numpy.zeros(len(m.tri_verts), dtype=[("n", "<f4", 3), ("p", "<f4", (3, 3)), ("a", "<u2")])
            t["p"] = numpy.asarray(m.vert_properties)[:, :3][numpy.asarray(m.tri_verts)]
            t["n"] = numpy.cross(t["p"][:, 1] - t["p"][:, 0], t["p"][:, 2] - t["p"][:, 0])
            t["n"] /= numpy.maximum(numpy.linalg.norm(t["n"], axis=1, keepdims=True), 1e-12)
            f.write(t.tobytes())

def save_obj(parts, path, name):
    seen, n = [], 1
    with open(path + ".obj", "w", encoding="utf-8") as f:
        f.write(f"# ds4-gui, millimeters, Y up\nmtllib {name}.mtl\n")
        for part, m, colors in parts:
            f.write(f"o {part}\n")
            for c, p, normal, t in pieces(m, colors):
                c = c or GRAY
                if c not in seen: seen.append(c)
                f.write("".join(f"v {x:.5f} {y:.5f} {z:.5f}\n" for x, y, z in upright(p)) + "".join(f"vn {x:.4f} {y:.4f} {z:.4f}\n" for x, y, z in upright(normal)))
                f.write(f"usemtl {c}\n" + "".join(f"f {a}//{a} {b}//{b} {d}//{d}\n" for a, b, d in t + n))
                n += len(p)
    with open(path + ".mtl", "w") as f:
        for c in seen: f.write(f"newmtl {c}\nKd " + " ".join(f"{v:.4f}" for v in rgb(c)) + "\n\n")

def save_glb(parts, path):                      # in meters, as glTF wants
    data, views, access, meshes, materials = b"", [], [], [], []
    def put(a, target, **about):
        nonlocal data
        raw = a.tobytes()
        views.append(dict(buffer=0, byteOffset=len(data), byteLength=len(raw), target=target))
        data += raw + b"\0" * (-len(raw) % 4)
        access.append(dict(bufferView=len(views) - 1, count=len(a), **about))
        return len(access) - 1
    for name, m, colors in parts:
        surfaces = []
        for c, p, normal, t in pieces(m, colors):
            c, p = c or GRAY, upright(p) * numpy.float32(0.001)
            if c not in materials: materials.append(c)
            surfaces.append(dict(material=materials.index(c), attributes=dict(
                POSITION=put(p, 34962, componentType=5126, type="VEC3", min=p.min(0).tolist(), max=p.max(0).tolist()),
                NORMAL=put(upright(normal), 34962, componentType=5126, type="VEC3")),
                indices=put(t.astype("<u4").ravel(), 34963, componentType=5125, type="SCALAR")))
        meshes.append(dict(name=name, primitives=surfaces))
    light = lambda v: v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4
    text = json.dumps(dict(asset=dict(version="2.0", generator="ds4-gui"), scene=0, scenes=[dict(nodes=list(range(len(meshes))))],
        nodes=[dict(name=m["name"], mesh=i) for i, m in enumerate(meshes)], meshes=meshes, accessors=access, bufferViews=views, buffers=[dict(byteLength=len(data))],
        materials=[dict(name=c, pbrMetallicRoughness=dict(baseColorFactor=[light(v) for v in rgb(c)] + [1], metallicFactor=0, roughnessFactor=0.6)) for c in materials]),
        separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    word = lambda n: n.to_bytes(4, "little")
    with open(path, "wb") as f:
        f.write(b"glTF" + word(2) + word(28 + len(text) + len(data)) + word(len(text)) + b"JSON" + text + word(len(data)) + b"BIN\0" + data)

def inside(script, formats, out):               # runs in the sandbox
    global numpy, Manifold, Mesh, CrossSection, OpType
    import numpy
    from manifold3d import Manifold, Mesh, CrossSection, OpType
    sys.dont_write_bytecode = True
    said = io.StringIO()
    try:
        parts = build(script, said)
        text = measure(parts, said, "stl" in formats)
        base = os.path.join(out, "model")
        if "stl" in formats: save_stl(parts, base + ".stl")
        if "glb" in formats: save_glb(parts, base + ".glb")
        if "obj" in formats: save_obj(parts, base, os.path.basename(script)[:-3])
        if formats == ["stl"] and any(c for _, _, c in parts): text += "\nThe .stl has no colors: only the other formats keep them."
    except Stop as e:
        print(e)
        return 1
    print(text)
    return 0

# ---- Outside the sandbox ----

JAIL = """(version 1)(allow default)(deny network*)(deny appleevent-send)(deny lsopen)(deny process-fork)
(deny process-exec*)(allow process-exec* (literal (param "PYTHON")) (literal (param "REAL")))
(deny file-read-data (subpath (param "HOME")))
(allow file-read-data (subpath (param "ROOT")) (subpath (param "OUT")) (literal (param "SELF")) %s)
(deny file-write*)(allow file-write* (subpath (param "OUT")) (literal "/dev/null"))"""

def linux_jail(params, reads):                  # everything read only, the home and /tmp hidden, no network
    bwrap = shutil.which("bwrap")
    if not bwrap: raise Stop("3D Modeling needs bubblewrap. Tell the user to install the package called bubblewrap")
    argv = [bwrap, "--unshare-all", "--die-with-parent", "--new-session", "--ro-bind", "/", "/", "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp", "--tmpfs", params["HOME"]]
    for p in sorted(set(reads) | {params["ROOT"], params["SELF"]}): argv += ["--ro-bind", p, p]
    return argv + ["--bind", params["OUT"], params["OUT"], "--chdir", params["OUT"]]

LINUX = sys.platform == "linux"
libc = ctypes.CDLL(None, use_errno=True)
MARK = b"ds4-gui.saved"                         # the same mark core/tools.c leaves, so both know each other's files
def stamp(path):
    s = os.stat(path)
    return f"{s.st_size} {s.st_mtime_ns // 10**9}.{s.st_mtime_ns % 10**9:09d}".encode()
def ours(path):
    if not os.path.lexists(path): return True
    was = ctypes.create_string_buffer(64)
    if LINUX:
        try: return os.getxattr(path, b"user." + MARK, follow_symlinks=False) == stamp(path)
        except OSError: return False
    n = libc.getxattr(os.fsencode(path), MARK, was, ctypes.c_size_t(63), ctypes.c_uint32(0), 1)
    return n > 0 and was.value == stamp(path)
def save(path, data):
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path), prefix=".ds4-")
    with os.fdopen(fd, "wb") as f: f.write(data)
    os.chmod(tmp, 0o644)
    os.replace(tmp, path)
    m = stamp(path)
    if LINUX:
        try: os.setxattr(path, b"user." + MARK, m, follow_symlinks=False)
        except OSError: pass                    # a disk without them: the file counts as the user's
        return
    libc.setxattr(os.fsencode(path), MARK, m, ctypes.c_size_t(len(m)), ctypes.c_uint32(0), 1)
def slurp(path):                                # what the script left may be a link to somewhere else
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as f:
        s = os.fstat(fd)
        if not stat.S_ISREG(s.st_mode) or s.st_size > FILE_MAX: raise Stop("The script left something that is not a model.")
        return f.read()

def main(path, wanted):
    root = os.path.realpath(os.getcwd())
    script = os.path.realpath(path)
    if not path.endswith(".py") or not script.endswith(".py"): raise Stop("path must be a .py script")
    if os.path.commonpath([root, script]) != root: raise Stop("path outside the project folder")
    if not os.path.isfile(script): raise Stop(f"{path}: there is no such file")
    formats = [f.strip(' .[]"\'').lower() for f in wanted.replace(",", " ").split()]
    if "blend" in formats: raise Stop("blend needs Blender: the user can start a chat with the Blender harness. Here use glb or obj, which Blender opens too")
    if not formats or not set(formats) <= {"stl", "glb", "obj"}: raise Stop("formats must be one or more of stl, glb, obj. If the user has not said what the model is for, use ask first")
    kinds = [k for k in KINDS if k in formats or (k == "mtl" and "obj" in formats)]
    to = {k: script[:-3] + "." + k for k in kinds}
    for k in kinds:
        if k != "stl" and not ours(to[k]):
            raise Stop(f"{os.path.relpath(to[k], root)} was made or changed by the user, so it is not replaced. Save the script under another name and build that one.")
    with tempfile.TemporaryDirectory(prefix="ds4-gui.") as out:
        out = os.path.realpath(out)
        me, python = os.path.realpath(__file__), sys.executable
        reads = sorted({os.path.realpath(p) for p in sys.path + [sys.prefix, sys.base_prefix] if p and os.path.exists(p) and os.path.realpath(p) != os.path.dirname(me)} | {sys.prefix})
        # uv links its packages, so where they really are must be readable too
        import importlib.util
        for name in ("numpy", "manifold3d"):
            where = importlib.util.find_spec(name).origin
            reads.append(os.path.dirname(os.path.realpath(where)))
        params = dict(PYTHON=python, REAL=os.path.realpath(python), HOME=os.path.realpath(os.path.expanduser("~")), ROOT=root, OUT=out, SELF=me)
        jail = linux_jail(params, reads + [sys.prefix, sys.base_prefix]) if LINUX else None
        params.update({f"R{i}": p for i, p in enumerate(reads)})
        rules = JAIL % " ".join(f'(subpath (param "R{i}"))' for i in range(len(reads)))
        argv = (jail or ["/usr/bin/sandbox-exec"] + [x for k, v in params.items() for x in ("-D", f"{k}={v}")] + ["-p", rules]) + [python, "-I", "-B", me, "--inside", script, ",".join(formats), out]
        try: r = subprocess.run(argv, cwd=out, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=TIMEOUT,
                                env=dict(PATH="/usr/bin:/bin", HOME=params["HOME"], TMPDIR=out, LANG="en_US.UTF-8", OPENBLAS_NUM_THREADS="1"))
        except subprocess.TimeoutExpired: raise Stop(f"The script did not finish in {TIMEOUT} seconds.") from None
        text = r.stdout.decode("utf-8", "replace").strip()
        if r.returncode: raise Stop(text[-6000:] or f"The script was stopped (code {r.returncode}).")
        files = {k: slurp(os.path.join(out, "model." + k)) for k in kinds}
    for k in kinds: save(to[k], files[k])
    print(text + "\nSaved " + ", ".join(os.path.relpath(to[k], root) for k in kinds))

if __name__ == "__main__":
    if sys.argv[1:2] == ["--inside"]: sys.exit(inside(sys.argv[2], sys.argv[3].split(","), sys.argv[4]))
    try: main(sys.argv[1], sys.argv[2])
    except (Stop, OSError) as e:
        print(f"error: {e}")
        sys.exit(1)
