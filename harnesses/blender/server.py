# The MCP server of the Blender harness. It has the tools of mcp-for-blender, the
# server Blender is driven through, and adds two made on top of them:
#   model  builds a script, measures it and saves the files next to it
#   look   a picture of it, also next to a reference
# It opens Blender at the first call, apart from any Blender of the user, and
# locks both programs in a macOS sandbox. The project is the current folder.
import atexit, base64, glob, json, os, queue, shutil, signal, socket, subprocess, sys, tempfile, threading, time

HERE = os.path.dirname(os.path.realpath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "3d-modeling"))
from build import Stop, ours, save, slurp       # what can be replaced in the project is decided there

ROOT = os.path.realpath(os.getcwd())
HOME = os.path.realpath(os.path.expanduser("~"))
KINDS = ("stl", "blend", "glb", "obj", "mtl")
START, CALL = 60, 170                           # seconds; mcp-for-blender gives up at 180
DONE = "Code executed successfully: "

BLENDER_JAIL = """(version 1)(allow default)(deny network*)
(allow network-bind network-inbound (local ip (param "PLACE")))
(deny appleevent-send)(deny lsopen)(deny process-fork)
(deny process-exec*)(allow process-exec* (literal (param "BLENDER")))
(deny file-read-data (subpath (param "HOME")))
(allow file-read-data (subpath (param "ROOT")) (subpath (param "APP")) (literal (param "ADDON")) (subpath (param "OUT")))
(deny file-write*)(allow file-write* (subpath (param "OUT")) (literal "/dev/null"))"""
SERVER_JAIL = """(version 1)(allow default)(deny network*)(allow network-outbound (remote ip (param "PLACE")))(deny appleevent-send)(deny lsopen)"""

TOOLS = [
    dict(name="model", description="Build the model of a script, measure it and save the files next to the script.",
         inputSchema=dict(type="object", required=["path", "formats"], properties=dict(
             path=dict(type="string", description="The .py script."),
             formats=dict(type="string", description="One or more of stl, blend, glb, obj, separated by commas.")))),
    dict(name="look", description="Build the model of a script and see a picture of it.",
         inputSchema=dict(type="object", required=["path"], properties=dict(
             path=dict(type="string", description="The .py script."),
             view=dict(type="string", description="all (four views, the default), corner, front, back, left, right, top, bottom. A single view is larger. "
                       "Or the camera angle, turn,up in degrees: 0,0 is the front, 30,20 from its right and above."),
             reference=dict(type="string", description="Puts a picture next to it to compare: attached for the last one from the user, or an image file of the project.")))),
]

def places():
    if sys.platform != "darwin": raise Stop("The Blender harness works only on macOS for now: use 3D Modeling")
    apps = [os.environ.get("BLENDER", ""), "/Applications/Blender.app/Contents/MacOS/Blender", HOME + "/Applications/Blender.app/Contents/MacOS/Blender"]
    blender = next((os.path.realpath(a) for a in apps if a and os.access(a, os.X_OK)), None)
    if not blender: raise Stop("Blender is not in Applications. Install it from https://www.blender.org")
    addons = sorted(glob.glob(HOME + "/Library/Application Support/Blender/*/scripts/addons/blender_mcp_addon.py"))
    uvx = shutil.which("uvx")
    if not addons or not uvx: raise Stop('Its addon is missing. Run once in a terminal: uvx mcp-for-blender install-addon')
    return blender, os.path.realpath(addons[-1]), uvx

def jailed(rules, params, argv):
    return ["/usr/bin/sandbox-exec"] + [x for k, v in params.items() for x in ("-D", f"{k}={v}")] + ["-p", rules] + argv

class Blender:
    """Blender and mcp-for-blender, which starts first because it also lists its tools."""
    def __init__(self):
        self.app = self.server = self.out = None
        self.id = 0
    def close(self):
        for p in (self.server, self.app):
            if p and p.poll() is None: p.kill()
            if p: p.wait()
        if self.out: shutil.rmtree(self.out, ignore_errors=True)
        self.app = self.server = self.out = None
    def connect(self):
        if self.server and self.server.poll() is None: return
        self.close()
        self.blender, self.addon, uvx = places()
        self.out = os.path.realpath(tempfile.mkdtemp(prefix="ds4-gui.blender."))
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = str(s.getsockname()[1])
        env = dict(HOME=HOME, USER=os.environ.get("USER", ""), PATH=os.environ["PATH"], TMPDIR=self.out, LANG="en_US.UTF-8",
                   BLENDER_HOST="127.0.0.1", BLENDER_PORT=self.port, DISABLE_TELEMETRY="1")
        with open(self.out + "/log.txt", "ab") as log:
            self.server = subprocess.Popen(jailed(SERVER_JAIL, dict(PLACE="localhost:" + self.port), [uvx, "--offline", "mcp-for-blender"]),
                                           cwd=self.out, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log)
        self.lines = queue.Queue()
        threading.Thread(target=self._read, args=(self.server.stdout, self.lines), daemon=True).start()
        try: self.ask("initialize", dict(protocolVersion="2025-06-18", capabilities={}, clientInfo=dict(name="ds4-gui", version="1")), START)
        except Stop as e: raise Stop(f'mcp-for-blender did not start ({e}). Running "uvx mcp-for-blender" once in a terminal downloads it.') from None
        self.send(dict(jsonrpc="2.0", method="notifications/initialized"))
    @staticmethod
    def _read(pipe, lines):
        for l in pipe: lines.put(l)
        lines.put(None)
    def send(self, message):
        try:
            self.server.stdin.write(json.dumps(message).encode() + b"\n")
            self.server.stdin.flush()
        except OSError: raise Stop("it quit") from None
    def ask(self, method, params, seconds):
        self.id += 1
        self.send(dict(jsonrpc="2.0", id=self.id, method=method, params=params))
        end = time.monotonic() + seconds
        while True:
            try: line = self.lines.get(timeout=max(0.01, end - time.monotonic()))
            except queue.Empty: raise Stop("no answer in time") from None
            if line is None: raise Stop("it quit")
            try: j = json.loads(line)
            except ValueError: continue
            if "method" in j:
                if "id" in j: self.send(dict(jsonrpc="2.0", id=j["id"], error=dict(code=-32601, message="not supported")))
            elif j.get("id") == self.id:
                if "error" in j: raise Stop(j["error"].get("message", "refused"))
                return j["result"]
    def open(self):
        if self.app and self.app.poll() is not None: self.close() # the user closed the window
        self.connect()
        if self.app: return
        hidden = "DS4_BLENDER_HIDDEN" in os.environ # tests
        if not hidden: only_one(None)
        shutil.copyfile(HERE + "/inside.py", self.out + "/start.py")
        params = dict(BLENDER=self.blender, HOME=HOME, ROOT=ROOT, APP=self.blender.split("/Contents/MacOS/")[0], ADDON=self.addon, OUT=self.out, PLACE="localhost:" + self.port)
        env = dict(HOME=HOME, USER=os.environ.get("USER", ""), PATH="/usr/bin:/bin", TMPDIR=self.out, BLENDER_USER_RESOURCES=self.out + "/user", LANG="en_US.UTF-8")
        with open(self.out + "/log.txt", "ab") as log:
            self.app = subprocess.Popen(jailed(BLENDER_JAIL, params, [self.blender, "--background" if hidden else "--no-window-focus", "--factory-startup", "--python-exit-code", "1",
                                                "--python", self.out + "/start.py", "--", self.addon, self.port, self.out]),
                                        cwd=self.out, env=env, stdin=subprocess.DEVNULL, stdout=log, stderr=log)
        if not hidden: only_one(self)
        end = time.monotonic() + START
        while not os.path.exists(self.out + "/ready"):
            if self.app.poll() is not None: self.close(); raise Stop("Blender quit while starting")
            if time.monotonic() > end: self.close(); raise Stop("Blender did not start in time")
            time.sleep(0.05)
    def call(self, tool, args):                 # after no answer nothing is known about the scene: start again next time
        self.open()
        try: return self.ask("tools/call", dict(name=tool, arguments=args), CALL)
        except Stop as e:
            closed = self.app and self.app.poll() is not None
            self.close()
            raise Stop("Blender was closed: the next call opens it again" if closed else f"Blender: {e}") from None

STATE = os.path.join(tempfile.gettempdir(), "ds4-gui.blender.json")
def only_one(new):                              # a chat opens its own Blender: the one of the chat before is closed
    if new:
        with open(STATE, "w") as f: json.dump(dict(pid=new.app.pid, out=new.out), f)
        return
    try:
        with open(STATE) as f: old = json.load(f)
        said = subprocess.run(["/bin/ps", "-o", "command=", "-p", str(int(old["pid"]))], capture_output=True, text=True).stdout
        if old["out"] in said: os.kill(int(old["pid"]), signal.SIGTERM)
    except (OSError, ValueError, KeyError): pass

blender = Blender()
atexit.register(blender.close)

# ---- The two tools ----

def inside(path, what):
    real = os.path.realpath(os.path.join(ROOT, path))
    if os.path.commonpath([ROOT, real]) != ROOT: raise Stop("path outside the project folder")
    if not os.path.isfile(real): raise Stop(f"{path}: there is no such {what}")
    return real
def run(script, view, formats, reference):
    for name in ["report.txt", "view.png"] + ["model." + k for k in KINDS]:
        try: os.remove(os.path.join(blender.out or "/nowhere", name))
        except OSError: pass
    blender.open()
    if isinstance(reference, bytes):
        with open(blender.out + "/reference", "wb") as f: f.write(reference)
        reference = blender.out + "/reference"
    code = "ds4_run(" + ", ".join(json.dumps(v) for v in (script, view, ",".join(formats), reference)) + ")"
    said = texts(blender.call("execute_blender_code", dict(code=code)))
    try: report = slurp(blender.out + "/report.txt").decode("utf-8", "replace")
    except OSError: raise Stop(said or "Blender gave no answer.") from None
    if report[:1] != "1": raise Stop(report[1:])
    return report[1:]
def model(args):
    script = args.get("path") or ""
    wanted = args.get("formats") or ""
    if not isinstance(wanted, str): wanted = ",".join(map(str, wanted)) # some models send a list
    formats = [f.strip(" .").lower() for f in wanted.replace(",", " ").split()]
    if not script.endswith(".py"): raise Stop("path must be a .py script")
    real = inside(script, "file")
    if not formats or not set(formats) <= set(KINDS[:4]):
        raise Stop("formats must be one or more of stl, blend, glb, obj. If the user has not said what the model is for, use ask first")
    kinds = [k for k in KINDS if k in formats or (k == "mtl" and "obj" in formats)]
    to = {k: real[:-3] + "." + k for k in kinds}
    for k in kinds:
        if k != "stl" and not ours(to[k]):
            raise Stop(f"{os.path.relpath(to[k], ROOT)} was made or changed by the user, so it is not replaced. Save the script under another name and build that one.")
    report = run(real, "", [k for k in kinds if k != "mtl"], "")
    files = {}
    for k in kinds:
        try: files[k] = slurp(blender.out + "/model." + k)
        except FileNotFoundError:
            if k != "mtl": raise Stop(report + "\nBlender left no result.") from None # an .obj without materials has none
        except OSError: raise Stop("The script left something that is not a model.") from None
    for k in files: save(to[k], files[k])
    return [dict(type="text", text=report + "\nSaved " + ", ".join(os.path.relpath(to[k], ROOT) for k in files))]
def look(args, attached):
    script, view, reference = args.get("path") or "", args.get("view") or "", args.get("reference") or ""
    if not script.endswith(".py"): raise Stop("path must be a .py script")
    real = inside(script, "file")
    if reference == "attached":
        if not attached: raise Stop("the user attached no picture")
        reference = attached
    elif reference: reference = inside(reference, "picture")
    report = run(real, view or ("corner" if reference else "all"), [], reference)
    return [dict(type="text", text=("Left: the reference. Right: your model.\n" if reference else "") + report),
            dict(type="image", data=base64.b64encode(slurp(blender.out + "/view.png")).decode(), mimeType="image/png")]

# ---- MCP ----

def texts(result): return "\n".join(c["text"] for c in result.get("content", []) if c.get("type") == "text")
def answer(method, params):
    if method == "initialize":
        blender.connect()
        return dict(protocolVersion=params.get("protocolVersion", "2025-06-18"), capabilities=dict(tools={}), serverInfo=dict(name="ds4-gui-blender", version="1"))
    if method == "ping": return {}
    if method == "tools/list":
        blender.connect()
        mine = {t["name"] for t in TOOLS}
        return dict(tools=TOOLS + [t for t in blender.ask("tools/list", {}, START)["tools"] if t["name"] not in mine])
    if method != "tools/call": raise LookupError
    name, args = params.get("name"), params.get("arguments") or {}
    try:
        if name == "model": return dict(content=model(args))
        if name == "look":
            given = (params.get("_meta") or {}).get("ds4-gui/picture") # the app sends it because of "pictures" in harness.json
            return dict(content=look(args, base64.b64decode(given["data"]) if given else None))
        result = blender.call(name, args)
        if name == "execute_blender_code":      # it reports errors as plain text
            text = texts(result)
            good = text.startswith(DONE)
            result = dict(content=[dict(type="text", text=text[len(DONE):] if good else text)], isError=not good)
        return result
    except (Stop, OSError) as e: return dict(content=[dict(type="text", text=str(e))], isError=True)

def serve(todo):
    while True:
        j = todo.get()
        try: reply = dict(result=answer(j["method"], j.get("params") or {}))
        except LookupError: reply = dict(error=dict(code=-32601, message="not supported"))
        except Exception as e: reply = dict(error=dict(code=-32000, message=str(e) or type(e).__name__))
        sys.stdout.write(json.dumps(dict(jsonrpc="2.0", id=j["id"], **reply)) + "\n")
        sys.stdout.flush()

if __name__ == "__main__":
    todo = queue.Queue()
    threading.Thread(target=serve, args=(todo,), daemon=True).start()
    for line in sys.stdin.buffer:               # when the app closes it, everything ends, also in the middle of a call
        try: j = json.loads(line)
        except ValueError: continue
        if "method" in j and "id" in j: todo.put(j)
    blender.close()
    os._exit(0)
