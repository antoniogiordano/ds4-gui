# Compares models on the tasks of tasks.py, each with its harness.
#   python3 bench/bench.py OUT NAME=MODEL.gguf [--only a,b] [--seconds 720] [--think 1]
#   python3 bench/bench.py OUT --check        checks again what is in OUT
# Needs `make` and build/bench-run (see README.md here). Nobody watches it, so the
# commands of the model run in a macOS sandbox: no network but the model, no reading
# of the home, writing only in the folder of the task. Where a harness has a sandbox
# of its own, which cannot be put in another, bash is refused.
import json, os, shutil, signal, subprocess, sys, time, urllib.request
sys.dont_write_bytecode = True
from tasks import TASKS, HERE

REPO = os.path.dirname(HERE)
PORT, CONTEXT = 8010, 32768
ANSWER = "Choose what you think is best, within what I asked, and go on."
HOME = os.path.realpath(os.path.expanduser("~"))
JAIL = """(version 1)(allow default)
(deny network*)(allow network-outbound (remote ip "localhost:%d"))(deny appleevent-send)(deny lsopen)
(deny signal)(allow signal (target same-sandbox))
(deny file-read-data (subpath "%s"))
(allow file-read-data (subpath "%s") (subpath "%s/harnesses") (subpath "%s/.nvm") (subpath "%s/.local/share/uv") (subpath "%s") (literal "%s/build/bench-run"))
(deny file-write*)(allow file-write* (subpath "%s") (subpath "%s") (subpath "/private/tmp") (subpath "/private/var/folders") (literal "/dev/null") (literal "/dev/tty") (literal "/dev/dtracehelper"))"""

def status():
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{PORT}/v1/status", timeout=3) as r: return json.load(r)
    except (OSError, ValueError): return None

def serve(model, log):
    if status(): sys.exit(f"port {PORT} is taken")
    p = subprocess.Popen([REPO + "/ds4-gui.app/Contents/MacOS/ds4-server", "--ssd-streaming", "--ctx", str(CONTEXT), "--port", str(PORT), "-m", model],
                         cwd=os.path.join(REPO, "../ds4"), stdin=subprocess.DEVNULL, stdout=open(log, "ab"), stderr=subprocess.STDOUT)
    for _ in range(120):
        if status(): return p
        if p.poll() is not None: break
        time.sleep(1)
    sys.exit("the model did not start, see " + log)

def go(out, name, id, seconds, think):
    task, work = TASKS[id], f"{out}/{name}/{id}"
    folder, cache = work + "/project", out + "/uv-cache"
    shutil.rmtree(work, ignore_errors=True)     # only what a run of ours left
    os.makedirs(folder)
    for n, text in task["files"].items():
        os.makedirs(os.path.dirname(f"{folder}/{n}"), exist_ok=True)
        with open(f"{folder}/{n}", "w", encoding="utf-8") as f: f.write(text)
    free = task["harness"] in ("code", "python")
    argv = [REPO + "/build/bench-run", str(PORT), REPO + "/harnesses", task["harness"], folder, str(seconds), str(think), ANSWER, task["ask"]] + (["--allow"] if free else [])
    env = dict(os.environ, DS4_BLENDER_HIDDEN="1")
    if free:
        argv = ["/usr/bin/sandbox-exec", "-p", JAIL % (PORT, HOME, work, REPO, HOME, HOME, cache, REPO, work, cache)] + argv
        env = {k: env[k] for k in ("HOME", "PATH", "USER", "LANG", "TMPDIR") if k in env} | dict(SHELL="/bin/sh", UV_CACHE_DIR=cache, UV_OFFLINE="1")
    begin = time.time()
    with open(work + "/events.jsonl", "wb") as f, open(work + "/errors.txt", "wb") as e:
        p = subprocess.Popen(argv, cwd=folder, env=env, stdin=subprocess.DEVNULL, stdout=f, stderr=e, start_new_session=True)
        try: p.wait(seconds + 240)
        except subprocess.TimeoutExpired: os.killpg(p.pid, signal.SIGKILL); p.wait()
    with open(work + "/time.txt", "w") as f: f.write(f"{time.time() - begin:.0f}")

def results(out, name, id):
    work = f"{out}/{name}/{id}"
    if not os.path.exists(work + "/time.txt"): return None
    r = dict(model=name, task=id, harness=TASKS[id]["harness"], seconds=int(open(work + "/time.txt").read()), calls=0, failed=0, refused=0, looks=0, written=0, timeout=False, errors=[])
    text = {}
    for l in open(work + "/events.jsonl", encoding="utf-8"):
        try: j = json.loads(l)
        except ValueError: continue
        if j.get("timeout"): r["timeout"] = True
        if "error" in j: r["errors"].append(j["error"][:200])
        if "field" in j:
            r["written"] += len(j["text"])
            if j["field"] == "text": text[j["id"]] = text.get(j["id"], "") + j["text"]
        if j.get("status") in ("ok", "failed", "denied"):
            r["calls"] += 1
            r["failed"] += j["status"] == "failed"
            r["refused"] += j["status"] == "denied"
            r["looks"] += j["tool"] == "look"
    r["said"] = text[max(text)] if text else ""
    # on a copy: what a check runs may leave files
    copy = work + "/checked"
    shutil.rmtree(copy, ignore_errors=True)
    shutil.copytree(work + "/project", copy, symlinks=True)
    try: r["checks"] = [[n, bool(ok)] for n, ok in TASKS[id]["check"](os.path.realpath(copy))]
    except Exception as e: r["checks"] = [["the check itself failed: " + repr(e), False]]
    shutil.rmtree(copy, ignore_errors=True)
    r["score"] = round(100 * sum(ok for _, ok in r["checks"]) / len(r["checks"]))
    with open(work + "/result.json", "w") as f: json.dump(r, f, indent=1, ensure_ascii=False)
    return r

def show(r): print(f'{r["model"]:8} {r["task"]:18} {r["score"]:3}%  {r["seconds"]:4}s  {r["calls"]:2} calls, {r["failed"]} failed{", out of time" if r["timeout"] else ""}  ' + "; ".join(n for n, ok in r["checks"] if not ok)[:200], flush=True)

def main():
    args = sys.argv[1:]
    def option(n, default):
        if n not in args: return default
        i = args.index(n)
        v = args[i + 1]
        del args[i:i + 2]
        return v
    only, seconds, think = option("--only", ""), int(option("--seconds", "720")), int(option("--think", "1"))
    out = os.path.realpath(args[0])
    ids = [i for i in TASKS if not only or i in only.split(",")]
    if "--check" in args:
        for name in sorted(os.listdir(out)):
            for i in ids:
                if os.path.isdir(f"{out}/{name}/{i}") and (r := results(out, name, i)): show(r)
        return
    os.makedirs(out, exist_ok=True)
    subprocess.run(["uv", "run", "-q", "--no-project", "--with", "pytest", "python", "-c", ""], env=dict(os.environ, UV_CACHE_DIR=out + "/uv-cache"))
    for a in args[1:]:
        name, model = a.split("=", 1)
        server = serve(os.path.realpath(model), f"{out}/{name}-server.log")
        try:
            for i in ids:
                if server.poll() is not None: server = serve(os.path.realpath(model), f"{out}/{name}-server.log")
                go(out, name, i, seconds, think)
                show(results(out, name, i))
        finally:
            server.terminate()
            server.wait()

if __name__ == "__main__": main()
