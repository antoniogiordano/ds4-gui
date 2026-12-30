# The MCP server of the Web Page harness. Its only tool, look, opens a page of the
# project in a Chrome without a window, with an empty profile and no network, and
# returns the picture, the errors, and the value of a script if there is one.
import base64, io, json, os, re, shutil, signal, subprocess, sys, tempfile
from PIL import Image

CHROMES = ("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome", "/Applications/Chromium.app/Contents/MacOS/Chromium", "google-chrome", "chromium", "chromium-browser")
WAIT = 45

class Trouble(Exception): pass

def shoot(path, wide, tall, script=None, whole=False):
    """The picture of a page, the value of the script and the console. whole: as tall as the page."""
    chrome = next((c for c in map(shutil.which, CHROMES) if c), None)
    if not chrome: raise Trouble("Chrome is not installed: the user must install it")
    with tempfile.TemporaryDirectory(prefix="ds4-gui.page.", ignore_cleanup_errors=True) as out:
        target = path
        if script is not None or whole:         # a copy that also runs the script and says what happened
            with open(path, encoding="utf-8", errors="replace") as f: page = f.read()
            code = json.dumps(script or "null").replace("</", "<\\/")
            base = "<base href=" + json.dumps("file://" + os.path.dirname(path).replace(" ", "%20") + "/") + ">"
            # the opening doctype must stay first, or the page is drawn in another way
            page = re.sub(r"(?i)(<head[^>]*>)", lambda m: m.group(1) + base, page, count=1) if re.search(r"(?i)<head[^>]*>", page) else page
            page += f"""<script>addEventListener("load", () => setTimeout(async () => {{ let v, bad = false;
try {{ v = await (0, eval)({code}); }} catch (e) {{ v = String(e); bad = true; }}
if (v instanceof Node) v = v.textContent;
setTimeout(() => {{ let s; try {{ s = JSON.stringify(v === undefined ? null : v); }} catch (e) {{ s = JSON.stringify(String(v)); }}
console.log("ds4-gui:" + JSON.stringify([bad, s, document.documentElement.scrollHeight, document.documentElement.scrollWidth])); }}, 300); }}, 200));</script>"""
            target = out + "/page.html"
            with open(target, "w", encoding="utf-8") as f: f.write(page)
        def run(height):
            shot = out + "/shot.png"
            argv = [chrome, "--headless=new", "--disable-gpu", "--no-first-run", "--no-default-browser-check", "--disable-extensions", "--disable-background-networking", "--use-mock-keychain",
                    "--user-data-dir=" + out + "/profile", "--host-resolver-rules=MAP * ~NOTFOUND", "--hide-scrollbars", "--enable-logging=stderr", "--v=0",
                    "--virtual-time-budget=4000", f"--window-size={max(500, wide)},{height}", "--screenshot=" + shot, "file://" + target.replace("%", "%25").replace("#", "%23").replace("?", "%3F").replace(" ", "%20")]
            p = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, start_new_session=True)
            try: log = p.communicate(timeout=WAIT)[1].decode("utf-8", "replace")
            except subprocess.TimeoutExpired:
                os.killpg(p.pid, signal.SIGKILL)
                p.communicate()
                raise Trouble("the page did not finish loading: an endless loop, or a dialog like alert") from None
            if not os.path.exists(shot): raise Trouble("Chrome made no picture")
            with Image.open(shot) as i: return i.convert("RGB"), log
        # Chrome is never narrower than 500: a phone is a frame inside a wider window
        if wide < 500:
            with open(out + "/frame.html", "w") as f: f.write(f'<body style="margin:0"><iframe src="{"page.html" if target != path else "file://" + path}" style="border:0;width:{wide}px;height:{tall}px"></iframe>')
            target = out + "/frame.html"
        image, log = run(tall)
        said, value = [], None
        for line in re.findall(r'CONSOLE[:(]\d+\)?\] (.*)', log):
            m = re.match(r'"ds4-gui:(\[.*\])", source', line)
            if m: value = json.loads(m.group(1))
            else: said.append(re.sub(r'", source: .*?(?:/([^/]*))? \((\d+)\)$', r'" (line \2)', line)[:300])
        if value and whole and wide >= 500 and value[2] > tall: image = run(min(value[2], 4000))[0]
        image = image.crop((0, 0, min(wide, image.width), image.height))
        result = None
        if value:
            if value[0]: said.append("the script in try failed: " + json.loads(value[1]))
            else: result = json.loads(value[1]) if value[1] else None
            if value[3] > wide + 2: said.append(f"the page is {value[3]} pixels wide in a window of {wide}: it scrolls sideways")
        return image, result, said

TOOLS = [
    dict(name="look", description="Open an HTML page in a browser and see it, with the errors of its console.",
         inputSchema=dict(type="object", required=["path"], properties=dict(
             path=dict(type="string", description="The .html file."),
             width=dict(type="string", description="Pixels: 1280 when left out, 390 for a phone."),
             **{"try": dict(type="string", description="JavaScript to run in the page before the picture. Its value is returned.")}))),
]

def look(args):
    root = os.path.realpath(os.getcwd())
    real = os.path.realpath(os.path.join(root, args.get("path") or ""))
    if os.path.commonpath([root, real]) != root: raise Trouble("path outside the project folder")
    if not real.lower().endswith((".html", ".htm")): raise Trouble("path must be an .html file")
    if not os.path.isfile(real): raise Trouble("there is no such file")
    try: wide = int(float(args.get("width") or 1280))
    except ValueError: raise Trouble("width must be a number") from None
    if not 280 <= wide <= 2560: raise Trouble("width must be from 280 to 2560")
    script = args.get("try")
    image, value, said = shoot(real, wide, 844 if wide < 500 else 800, script or None, True)
    image.thumbnail((1280, 2000), Image.LANCZOS)
    with open(real, encoding="utf-8", errors="replace") as f: away = re.findall(r"""(?:src|href)\s*=\s*["'](https?:[^"']+)|url\(["']?(https?:[^"')]+)|@import\s+["'](https?:[^"']+)""", f.read())
    lines = [f"{os.path.basename(real)} at {wide} pixels."]
    if script: lines.append("Value of try: " + json.dumps(value, ensure_ascii=False)[:3000])
    if said: lines.append("Console:\n" + "\n".join("- " + s for s in said[:15]))
    away = [u for g in away for u in g if u and re.search(r"\.(css|js|woff2?|png|jpe?g|svg|webp|gif)\b|fonts\.|cdn", u)]
    if away: lines.append("Loaded from the network, and it must not be: " + ", ".join(away[:5]))
    data = io.BytesIO()
    image.save(data, "PNG")
    return [dict(type="text", text="\n".join(lines)), dict(type="image", data=base64.b64encode(data.getvalue()).decode(), mimeType="image/png")]

def answer(method, params):
    if method == "initialize":
        return dict(protocolVersion=params.get("protocolVersion", "2025-06-18"), capabilities=dict(tools={}), serverInfo=dict(name="ds4-gui-web-page", version="1"))
    if method == "ping": return {}
    if method == "tools/list": return dict(tools=TOOLS)
    if method != "tools/call" or params.get("name") != "look": raise LookupError
    try: return dict(content=look(params.get("arguments") or {}))
    except (Trouble, OSError) as e: return dict(content=[dict(type="text", text=str(e))], isError=True)

def serve(answer):
    for line in sys.stdin.buffer:
        try: j = json.loads(line)
        except ValueError: continue
        if "method" not in j or "id" not in j: continue
        try: reply = dict(result=answer(j["method"], j.get("params") or {}))
        except LookupError: reply = dict(error=dict(code=-32601, message="not supported"))
        except Exception as e: reply = dict(error=dict(code=-32000, message=str(e) or type(e).__name__))
        sys.stdout.write(json.dumps(dict(jsonrpc="2.0", id=j["id"], **reply)) + "\n")
        sys.stdout.flush()

if __name__ == "__main__": serve(answer)
