# The MCP server of the Vector Drawing harness. Its only tool, look, turns an SVG
# of the project into a picture, also next to a reference, and says what is wrong
# in the file. It only reads, and only inside the project, the current folder.
import base64, io, json, os, re, sys
import xml.etree.ElementTree as ET
import resvg_py
from PIL import Image, ImageOps

ROOT = os.path.realpath(os.getcwd())
SIDE, BESIDE = 1024, 768                        # pixels of the longest side, alone and next to a reference
SVG_MAX, PICTURE_MAX, ZOOM_MAX = 8 << 20, 64 << 20, 8192
IGNORED = ("foreignObject", "script", "animate", "animateTransform", "animateMotion", "set")
SHAPES = ("path", "rect", "circle", "ellipse", "line", "polyline", "polygon", "text", "use", "image")

class Stop(Exception): pass

TOOLS = [
    dict(name="look", description="See an SVG file as a picture, and what is wrong in it.",
         inputSchema=dict(type="object", required=["path"], properties=dict(
             path=dict(type="string", description="The .svg file."),
             part=dict(type="string", description="Only a part, larger: x,y,width,height in the units of the viewBox. Leave it out to see everything."),
             reference=dict(type="string", description="Puts a picture next to it to compare: attached for the last one from the user, or an image file of the project.")))),
]

def slurp(path, most, what):
    real = os.path.realpath(os.path.join(ROOT, path))
    if os.path.commonpath([ROOT, real]) != ROOT: raise Stop("path outside the project folder")
    if not os.path.isfile(real): raise Stop(f"{path}: there is no such {what}")
    if os.path.getsize(real) > most: raise Stop(f"{path} is too large")
    with open(real, "rb") as f: return f.read()

def numbers(text):
    try: found = [float(n) for n in re.split(r"[\s,]+", text.strip())]
    except ValueError: return None
    return found if len(found) == 4 and found[2] > 0 and found[3] > 0 and all(abs(n) < 1e9 for n in found) else None

def check(data):                                # the canvas, and lines for the model
    try: root = ET.fromstring(data)
    except ET.ParseError as e: raise Stop(f"The file is not valid XML: {e}") from None
    if root.tag != "{http://www.w3.org/2000/svg}svg": raise Stop('The file must start with <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 W H">')
    names, used, ignored, shapes, wrong = set(), {}, set(), 0, []
    for e in root.iter():
        if not isinstance(e.tag, str): continue
        tag = e.tag.split("}")[-1]
        shapes += tag in SHAPES
        if tag in IGNORED: ignored.add(tag)
        if "id" in e.attrib:
            if e.attrib["id"] in names: wrong.append(f'id "{e.attrib["id"]}" is used twice')
            names.add(e.attrib["id"])
        for key, value in e.attrib.items():
            for name in re.findall(r"url\(\s*['\"]?#([^)'\"]+)", value): used[name.strip()] = tag
            if key.split("}")[-1] != "href" or tag == "a": continue
            if value.startswith("#"): used[value[1:]] = tag
            elif not value.startswith("data:"): raise Stop(f"<{tag}> uses {value[:80]}, another file. The drawing must have everything inside: draw it")
        if tag == "style":
            for name in re.findall(r"url\(\s*['\"]?#([^)'\"]+)", e.text or ""): used[name.strip()] = tag
    wrong += [f'<{tag}> uses "#{name}", which does not exist' for name, tag in used.items() if name not in names]
    if ignored: wrong.append("not drawn, and not by every program: " + ", ".join(sorted(ignored)))
    box = numbers(root.get("viewBox", ""))
    if not box:
        try: box = [0.0, 0.0] + [float(re.fullmatch(r"\s*([\d.]+)\s*(px)?\s*", root.get(k, "")).group(1)) for k in ("width", "height")]
        except (AttributeError, ValueError): box = None
        if not box or min(box[2:]) <= 0: raise Stop('The <svg> needs a viewBox="0 0 W H"')
        wrong.append("no viewBox: the drawing cannot be resized")
    return box, shapes, wrong

def draw(data, box, part, side):
    x, y, w, h = part or box
    scale = min(side / max(w, h), ZOOM_MAX / max(box[2:]))
    wide = max(1, round(box[2] * scale))
    try: image = Image.open(io.BytesIO(resvg_py.svg_to_bytes(svg_string=data.decode("utf-8-sig"), width=wide))).convert("RGBA")
    except (ValueError, UnicodeDecodeError) as e: raise Stop(f"The file cannot be drawn: {e}") from None
    if part:
        scale = image.width / box[2]
        corner = [(x - box[0]) * scale, (y - box[1]) * scale]
        image = image.crop([round(v) for v in (*corner, corner[0] + max(1, w * scale), corner[1] + max(1, h * scale))])
        image = image.resize([max(1, round(v * side / max(image.size))) for v in image.size], Image.LANCZOS)
    return image

def flat(image):                                # on white, or on gray when it would not be seen
    for paper in ("#FFFFFF", "#606060"):
        sheet = Image.new("RGBA", image.size, paper)
        sheet.alpha_composite(image)
        sheet = sheet.convert("RGB")
        if min(low for low, _ in sheet.getextrema()) < 235: break
    return sheet, paper

def look(args, attached):
    path, part, reference = (args.get(k) or "" for k in ("path", "part", "reference"))
    if not path.lower().endswith(".svg"): raise Stop("path must be an .svg file")
    if isinstance(part, list): part = ",".join(map(str, part)) # some models send a list
    data = slurp(path, SVG_MAX, "file")
    if reference == "attached":
        if not attached: raise Stop("the user attached no picture")
        reference = attached
    elif reference: reference = slurp(reference, PICTURE_MAX, "picture")
    box, shapes, wrong = check(data)
    if part:
        part = numbers(part)
        if not part: raise Stop("part must be x,y,width,height in the units of the viewBox")
        if part[0] >= box[0] + box[2] or part[1] >= box[1] + box[3] or part[0] + part[2] <= box[0] or part[1] + part[3] <= box[1]: raise Stop("part is outside the drawing")
    image = draw(data, box, part, BESIDE if reference else SIDE)
    lines = ["viewBox " + " ".join(f"{v:g}" for v in box) + f", {shapes} shapes." + (" Only the part " + ",".join(f"{v:g}" for v in part) + "." if part else "")]
    low, high = image.getchannel("A").getextrema()
    sheet, paper = flat(image)
    if not high: wrong.append("nothing is visible" + (" in this part" if part else ""))
    elif not low: lines.append("The background is transparent, shown here on " + ("white." if paper == "#FFFFFF" else "gray: on white the drawing would not be seen."))
    if reference:
        try: other = ImageOps.exif_transpose(Image.open(io.BytesIO(reference))).convert("RGBA")
        except (OSError, ValueError, SyntaxError, Image.DecompressionBombError): raise Stop("reference must be a picture") from None
        tall = sheet.height
        wide = min(2 * BESIDE, max(1, round(other.width * tall / other.height)))
        other = flat(other.resize((wide, tall), Image.LANCZOS))[0]
        both = Image.new("RGB", (wide + 16 + sheet.width, tall), "#808080")
        both.paste(other, (0, 0))
        both.paste(sheet, (wide + 16, 0))
        sheet = both
        lines.insert(0, "Left: the reference. Right: your drawing.")
    if wrong: lines.append("To check:\n" + "\n".join("- " + w for w in wrong[:20]))
    out = io.BytesIO()
    sheet.save(out, "PNG")
    return [dict(type="text", text="\n".join(lines)), dict(type="image", data=base64.b64encode(out.getvalue()).decode(), mimeType="image/png")]

def answer(method, params):
    if method == "initialize":
        return dict(protocolVersion=params.get("protocolVersion", "2025-06-18"), capabilities=dict(tools={}), serverInfo=dict(name="ds4-gui-vector-drawing", version="1"))
    if method == "ping": return {}
    if method == "tools/list": return dict(tools=TOOLS)
    if method != "tools/call" or params.get("name") != "look": raise LookupError
    given = (params.get("_meta") or {}).get("ds4-gui/picture") # the app sends it because of "pictures" in harness.json
    try: return dict(content=look(params.get("arguments") or {}, base64.b64decode(given["data"]) if given else None))
    except (Stop, OSError) as e: return dict(content=[dict(type="text", text=str(e))], isError=True)

for line in sys.stdin.buffer:
    try: j = json.loads(line)
    except ValueError: continue
    if "method" not in j or "id" not in j: continue
    try: reply = dict(result=answer(j["method"], j.get("params") or {}))
    except LookupError: reply = dict(error=dict(code=-32601, message="not supported"))
    except Exception as e: reply = dict(error=dict(code=-32000, message=str(e) or type(e).__name__))
    sys.stdout.write(json.dumps(dict(jsonrpc="2.0", id=j["id"], **reply)) + "\n")
    sys.stdout.flush()
