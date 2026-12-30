# The MCP server of the Documents harness: make runs a script that writes
# documents, look shows them. The script runs in a macOS sandbox, on a copy of the
# files of the project, and only documents come back. The pictures are made by
# Quick Look and by Chrome without a window. The project is the current folder.
import base64, glob, importlib.util, io, json, os, plistlib, re, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.realpath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "3d-modeling"))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "web-page"))
from build import Stop, ours, save, slurp      # what can be replaced in the project is decided there
from page import shoot
from PIL import Image

ROOT = os.path.realpath(os.getcwd())
KINDS = (".pptx", ".docx", ".xlsx")
COPIED = KINDS + (".csv", ".tsv", ".txt", ".md", ".json", ".png", ".jpg", ".jpeg", ".py")
TIMEOUT, COPY_MAX = 60, 32 << 20

JAIL = """(version 1)(allow default)(deny network*)(deny appleevent-send)(deny lsopen)(deny process-fork)
(deny process-exec*)(allow process-exec* (literal (param "PYTHON")) (literal (param "REAL")))
(deny file-read-data (subpath (param "HOME")))
(allow file-read-data (subpath (param "OUT")) %s)
(deny file-write*)(allow file-write* (subpath (param "OUT")) (literal "/dev/null"))"""

TOOLS = [
    dict(name="make", description="Run a script that writes documents, and save them in the project.",
         inputSchema=dict(type="object", required=["path"], properties=dict(path=dict(type="string", description="The .py script.")))),
    dict(name="look", description="See a document as a picture, with what looks wrong in it.",
         inputSchema=dict(type="object", required=["path"], properties=dict(
             path=dict(type="string", description="The .pptx, .docx or .xlsx file."),
             page=dict(type="string", description="The slide, the part of the document or the sheet, from 1. Leave it out to see all the slides together, or the first part.")))),
]

def inside(path, kinds):
    real = os.path.realpath(os.path.join(ROOT, path))
    if os.path.commonpath([ROOT, real]) != ROOT: raise Stop("path outside the project folder")
    if not real.lower().endswith(kinds): raise Stop("path must end in " + ", ".join(kinds))
    if not os.path.isfile(real): raise Stop(f"{path}: there is no such file")
    return real

def make(args):
    script = inside(args.get("path") or "", (".py",))
    where = os.path.dirname(script)
    with tempfile.TemporaryDirectory(prefix="ds4-gui.docs.") as out:
        out, total, before = os.path.realpath(out), 0, {}
        for name in sorted(os.listdir(where)):
            p = os.path.join(where, name)
            if name.startswith(".") or not name.lower().endswith(COPIED) or os.path.islink(p) or not os.path.isfile(p): continue
            total += os.path.getsize(p)
            if total > COPY_MAX: break
            shutil.copyfile(p, os.path.join(out, name))
            before[name] = os.stat(os.path.join(out, name)).st_mtime_ns
        reads = {os.path.realpath(p) for p in sys.path + [sys.prefix, sys.base_prefix] if p and os.path.exists(p)} | {sys.prefix}
        reads |= {os.path.dirname(os.path.realpath(importlib.util.find_spec(n).origin)) for n in ("pptx", "docx", "openpyxl", "lxml", "PIL")}
        params = dict(PYTHON=sys.executable, REAL=os.path.realpath(sys.executable), HOME=os.path.realpath(os.path.expanduser("~")), OUT=out)
        params.update({f"R{i}": p for i, p in enumerate(sorted(reads))})
        rules = JAIL % " ".join(f'(subpath (param "R{i}"))' for i in range(len(reads)))
        start = "import runpy, sys; sys.path.insert(0, '.'); runpy.run_path(sys.argv[1], run_name='__main__')"
        argv = ["/usr/bin/sandbox-exec"] + [x for k, v in params.items() for x in ("-D", f"{k}={v}")] + ["-p", rules, sys.executable, "-I", "-B", "-c", start, os.path.basename(script)]
        try: r = subprocess.run(argv, cwd=out, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=TIMEOUT,
                                env=dict(PATH="/usr/bin:/bin", HOME=params["HOME"], TMPDIR=out, LANG="en_US.UTF-8"))
        except subprocess.TimeoutExpired: raise Stop(f"The script did not finish in {TIMEOUT} seconds.") from None
        said = r.stdout.decode("utf-8", "replace").strip()
        if r.returncode: raise Stop(said[-3000:] or f"The script was stopped (code {r.returncode}).")
        new = {n: slurp(os.path.join(out, n)) for n in sorted(os.listdir(out))
               if n.lower().endswith(KINDS) and os.stat(os.path.join(out, n)).st_mtime_ns != before.get(n)}
    if not new: raise Stop((said[-1500:] + "\n" if said else "") + "The script saved no .pptx, .docx or .xlsx file.")
    for n in new:
        if not ours(os.path.join(where, n)): raise Stop(f"{n} was made or changed by the user, so it is not replaced. Save under another name.")
    lines = [said[-1500:]] if said else []
    for n, data in new.items():
        save(os.path.join(where, n), data)
        lines.append(f"Saved {os.path.relpath(os.path.join(where, n), ROOT)}: " + report(os.path.join(where, n)))
    return [dict(type="text", text="\n".join(lines))]

def report(path):                               # what a picture does not tell
    try:
        if path.endswith(".pptx"):
            from pptx import Presentation
            p, wrong = Presentation(path), []
            W, H = p.slide_width, p.slide_height
            for i, s in enumerate(p.slides, 1):
                for x in s.shapes:
                    if x.left is None: continue
                    if x.left < -9999 or x.top < -9999 or x.left + x.width > W + 9999 or x.top + x.height > H + 9999: wrong.append(f'slide {i}: "{x.name}" goes past the edge')
                    if x.is_placeholder and x.has_text_frame and not x.text_frame.text.strip(): wrong.append(f'slide {i}: "{x.name}" is empty')
                    if x.has_text_frame and x.text_frame.text.strip() and x.width > 0:
                        need = 0
                        for q in x.text_frame.paragraphs:
                            size = max([r.font.size.pt for r in q.runs if r.font.size] or [q.font.size.pt if q.font.size else 18])
                            need += size * 1.2 * max(1, -(-len(q.text) * size * 0.5 // max(1, x.width / 12700 - 14)))
                        if need > x.height / 12700 * 1.15 + 4: wrong.append(f'slide {i}: the text of "{x.name}" needs about {need / 72:.1f} inches, the box is {x.height / 914400:.1f}')
            return f"{len(p.slides)} slides." + ("\nTo check:\n" + "\n".join("- " + w for w in wrong[:15]) if wrong else "")
        if path.endswith(".docx"):
            from docx import Document
            d = Document(path)
            heads = [q.text for q in d.paragraphs if q.style.name.startswith(("Heading", "Title"))]
            return f"{sum(len(q.text.split()) for q in d.paragraphs)} words, {len(d.tables)} tables, headings: " + ("; ".join(heads[:20]) or "none")
        from openpyxl import load_workbook
        w, lines = load_workbook(path), []
        for s in w.worksheets:
            cells = [c for row in s.iter_rows() for c in row if c.value is not None]
            formulas = sum(isinstance(c.value, str) and c.value.startswith("=") for c in cells)
            text = [c.coordinate for c in cells if isinstance(c.value, str) and re.fullmatch(r"\s*[-€$£]?\s*\d[\d.,]*\s*[%€$£]?\s*", c.value)]
            lines.append(f'sheet "{s.title}" {s.dimensions}, {len(cells)} cells, {formulas} formulas, {len(s._charts)} charts' + (f'. Figures written as text: {", ".join(text[:8])}' if text else ""))
        return "; ".join(lines)
    except Exception as e: return f"it cannot be opened again: {type(e).__name__}: {e}"

def look(args):
    path = inside(args.get("path") or "", KINDS)
    page = str(args.get("page") or "").strip()
    if page and not page.isdigit(): raise Stop("page must be a number")
    with tempfile.TemporaryDirectory(prefix="ds4-gui.look.") as out:
        try: subprocess.run(["/usr/bin/qlmanage", "-p", "-o", out, path], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=40)
        except subprocess.TimeoutExpired: raise Stop("the picture was not ready in time") from None
        made = glob.glob(out + "/*.qlpreview")
        if not made or not os.path.exists(made[0] + "/Preview.html"): raise Stop("macOS cannot show this file: it may be damaged")
        made = made[0]
        for pdf in glob.glob(made + "/*.pdf"):  # charts, which a browser does not draw as pictures
            subprocess.run(["/usr/bin/sips", "-s", "format", "png", "-Z", "1200", pdf, "--out", pdf[:-3] + "png"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30)
        with open(made + "/Preview.html", encoding="utf-8", errors="replace") as f: text = f.read()
        text = re.sub(r"(Attachment\d+)\.pdf", r"\1.png", text.replace("cid:", ""))
        with open(made + "/Preview.html", "w", encoding="utf-8") as f: f.write(text)
        n, note, target = int(page or 0), "", made + "/Preview.html"
        if path.endswith(".xlsx"):
            with open(made + "/PreviewProperties.plist", "rb") as f: parts = plistlib.load(f)["Attachments"]
            found = {int(m.group(1)): p["DumpedAttachmentFileName"] for k, p in parts.items() if (m := re.search(r"/Sheet(\d+)\.html$", k))}
            sheets = [os.path.join(made, found[k]) for k in sorted(found)]
            sheets = sheets or [target]         # one sheet alone is the page itself
            n = n or 1
            if n > len(sheets): raise Stop(f"there are {len(sheets)} sheets")
            target, note = sheets[n - 1], f"Sheet {n} of {len(sheets)}. Formulas are not calculated here and charts are not shown."
            image = crop(shoot(target, 1600, 1400)[0])
        elif path.endswith(".docx"):
            whole = trim(shoot(target, 820, 9000)[0], 820, 0)
            tall, n = 1100, n or 1
            parts = max(1, -(-whole.height // tall))
            if n > parts: raise Stop(f"there are {parts} parts")
            image, note = whole.crop((0, (n - 1) * tall, whole.width, min(whole.height, n * tall))), f"Part {n} of {parts}. The pages may break elsewhere, and the borders of tables may be missing."
        else: image, note = slides(target, path, n)
    data = io.BytesIO()
    image.save(data, "PNG")
    return [dict(type="text", text=note + "\n" + report(path)), dict(type="image", data=base64.b64encode(data.getvalue()).decode(), mimeType="image/png")]

def trim(image, wide, least):                   # the empty end of the page
    from PIL import ImageChops
    box = ImageChops.difference(image, Image.new("RGB", image.size, image.getpixel((image.width - 1, image.height - 1)))).getbbox()
    return image.crop((0, 0, wide, max(least, min(image.height, (box[3] if box else 0) + 40))))

def crop(image):                                # a sheet, without the empty part, and larger when it is small
    from PIL import ImageChops
    box = ImageChops.difference(image, Image.new("RGB", image.size, "white")).getbbox() or (0, 0, 200, 100)
    image = image.crop((0, 0, min(image.width, box[2] + 10), min(image.height, box[3] + 10)))
    zoom = min(2, 1400 / image.width, 1400 / image.height)
    return image.resize((round(image.width * zoom), round(image.height * zoom)), Image.LANCZOS)

def slides(target, path, n):
    from pptx import Presentation
    p = Presentation(path)
    count = len(p.slides)
    if not count: raise Stop("there are no slides")
    if n > count: raise Stop(f"there are {count} slides")
    wide = 960                                  # Quick Look draws 1 point as 1 pixel, in a column
    w, h = p.slide_width / 12700, p.slide_height / 12700
    whole = shoot(target, round(w) + 40, round((h + 8) * count) + 40)[0]
    # each slide has a class of its own: find where they start from the page itself
    tops = shoot(target, round(w) + 40, round((h + 8) * count) + 40, "[...document.querySelectorAll('div.slide')].map(e => { const r = e.getBoundingClientRect(); return [r.left, r.top, r.width, r.height].map(Math.round) })")[1]
    boxes = tops if isinstance(tops, list) and len(tops) == count else [[8, 4 + i * (h + 5), w, h] for i in range(count)]
    cut = [whole.crop((b[0], b[1], b[0] + b[2], b[1] + b[3])) for b in boxes]
    if n: return cut[n - 1].resize((wide, round(wide * h / w)), Image.LANCZOS), f"Slide {n} of {count}."
    across = 1 if count == 1 else 2 if count <= 8 else 3
    small = 1200 // across
    tall = round(small * h / w)
    sheet = Image.new("RGB", (across * (small + 8) + 8, -(-count // across) * (tall + 8) + 8), "#808080")
    for i, c in enumerate(cut): sheet.paste(c.resize((small, tall), Image.LANCZOS), (8 + i % across * (small + 8), 8 + i // across * (tall + 8)))
    return sheet, f"All {count} slides, by rows. Ask for one to see it larger."

def answer(method, params):
    if method == "initialize":
        return dict(protocolVersion=params.get("protocolVersion", "2025-06-18"), capabilities=dict(tools={}), serverInfo=dict(name="ds4-gui-documents", version="1"))
    if method == "ping": return {}
    if method == "tools/list": return dict(tools=TOOLS)
    run = dict(make=make, look=look).get(params.get("name")) if method == "tools/call" else None
    if not run: raise LookupError
    try: return dict(content=run(params.get("arguments") or {}))
    except (Stop, OSError) as e: return dict(content=[dict(type="text", text=str(e))], isError=True)

if __name__ == "__main__":
    from page import serve
    serve(answer)
