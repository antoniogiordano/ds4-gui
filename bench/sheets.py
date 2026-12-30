# Pictures of what the models made, side by side as A and B in an order drawn by
# lot, so that they can be judged without knowing whose they are.
#   uv run --no-project --with pillow python bench/sheets.py OUT MODEL1 MODEL2
# Writes OUT/sheets/TASK.png, and OUT/sheets/key.json to open after judging.
import glob, io, json, os, random, subprocess, sys, base64
sys.dont_write_bytecode = True
from tasks import TASKS, HERE, find
from PIL import Image, ImageDraw, ImageOps

REPO = os.path.dirname(HERE)
def ask(harness, folder, tool, args):           # the same tool the model looks with
    home = f"{REPO}/harnesses/{harness}"
    p = subprocess.Popen(["bash", home + "/server.sh"], cwd=folder, env=dict(os.environ, HARNESS=home, DS4_BLENDER_HIDDEN="1"), stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    p.stdin.write(json.dumps(dict(jsonrpc="2.0", id=1, method="tools/call", params=dict(name=tool, arguments=args))).encode() + b"\n")
    p.stdin.flush()                             # closing it now would stop the call
    r = p.stdout.readline()
    p.stdin.close()
    p.wait(30)
    try: content = json.loads(r)["result"]["content"]
    except (ValueError, KeyError): return []
    return [Image.open(io.BytesIO(base64.b64decode(c["data"]))).convert("RGB") for c in content if c["type"] == "image"]

def pictures(id, folder):
    h = TASKS[id]["harness"]
    def last(e): return os.path.relpath((find(folder, e) or [folder + "/none"])[-1], folder)
    if h in ("blender", "3d-modeling"):
        made = last(".glb" if h == "blender" else ".stl")
        script = made.rsplit(".", 1)[0] + ".py"
        return ask("blender", folder, "look", dict(path=script, view="corner")) + ask("blender", folder, "look", dict(path=script, view="all"))
    if h == "vector-drawing": return ask(h, folder, "look", dict(path=last(".svg")))
    if h == "web-page": return ask(h, folder, "look", dict(path=last(".html"))) + ask(h, folder, "look", dict(path=last(".html"), width="390"))
    if h == "documents":
        made = last({"documents-slides": ".pptx", "documents-report": ".docx", "documents-budget": ".xlsx"}[id])
        return [i for p in ([""] if made.endswith(".pptx") else ["1", "2"]) for i in ask(h, folder, "look", dict(path=made, page=p))]
    return []

def main():
    out, names = os.path.realpath(sys.argv[1]), sys.argv[2:4]
    only = sys.argv[4].split(",") if len(sys.argv) > 4 else TASKS
    os.makedirs(out + "/sheets", exist_ok=True)
    try: key = json.load(open(out + "/sheets/key.json"))
    except (OSError, ValueError): key = {}
    for id in only:
        if TASKS[id]["harness"] in ("files", "code", "python"): continue
        key[id] = order = random.sample(names, 2)
        sheet = Image.new("RGB", (1640, 1500), "#404040")
        for i, name in enumerate(order):
            y = 30
            ImageDraw.Draw(sheet).text((i * 820 + 10, 8), "AB"[i], fill="white")
            for p in pictures(id, f"{out}/{name}/{id}/project"):
                p = ImageOps.contain(p, (800, min(900, 1480 - y))) if 1480 - y > 80 else None
                if p: sheet.paste(p, (i * 820 + 10, y)); y += p.height + 10
        sheet.save(f"{out}/sheets/{id}.png")
        with open(out + "/sheets/key.json", "w") as f: json.dump(key, f)
        print(id, flush=True)
main()
