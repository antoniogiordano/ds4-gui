# The tasks. Each one: harness, files to start from, what is asked, and a check that
# the model never sees. A check returns a list of (what, passed).
import csv, glob, io, json, os, re, subprocess, sys

HERE = os.path.dirname(os.path.realpath(__file__))
def read(p):
    try:
        with open(p, encoding="utf-8", errors="replace") as f: return f.read()
    except OSError: return ""
def run(argv, cwd, text=None, seconds=30):
    try: r = subprocess.run(argv, cwd=cwd, input=text, capture_output=True, text=True, timeout=seconds)
    except (subprocess.TimeoutExpired, OSError) as e: return -1, "", str(e)
    return r.returncode, r.stdout, r.stderr
def find(d, ending): return sorted((p for p in glob.glob(d + "/**/*" + ending, recursive=True) if "/node_modules/" not in p), key=os.path.getmtime)
def hidden(d, names, code):                     # tests that print the name of each one that passes
    ok, out, err = run(code[0] + [code[1]], d, seconds=40)
    passed = set(out.split("\n"))
    return [(n, n in passed) for n in names]

# ---- Files ----
RECEIPTS = {
 "r01.txt": "Taxi from the station, 23 May. Paid 18.50 by card. Category: travel", "r02.txt": "Lunch with the supplier\ntotal EUR 42,00\ncategory: meals",
 "r03.txt": "Printer paper x3 at 6.25 each. category office", "r04.txt": "Train ticket 61.00, then refunded 12.00 for the delay. Category travel",
 "r05.txt": "Coffee and rolls 9.80\nCategory: Meals", "r06.txt": "Hotel, 2 nights at 85.00\ncategory TRAVEL", "r07.txt": "Desk lamp 34.90 (office)",
 "r08.txt": "CANCELLED - do not count. Dinner 55.00. Category meals", "notes.txt": "Amounts are in euros. Cancelled receipts do not count. Refunds are taken off."}
def files_receipts(d):
    want = {"travel": 237.50, "office": 53.65, "meals": 51.80}
    rows = [r for r in csv.reader(io.StringIO(read(d + "/totals.csv"))) if r]
    got = {}
    for r in rows[1:]:
        try: got[r[0].strip().lower()] = float(r[1])
        except (ValueError, IndexError): pass
    return [("header", bool(rows) and [c.strip().lower() for c in rows[0]] == ["category", "total"])] + [(k, abs(got.get(k, -1) - v) < 0.005) for k, v in want.items()] + \
           [("order, nothing more", list(got) == ["travel", "office", "meals"]), ("receipts untouched", all(read(f"{d}/{n}") == t for n, t in RECEIPTS.items()))]

CONFIG = {
 "api/config.yaml": "name: api\ndatabase:\n  host: db1.internal\n  port: 5432\n  pool: 10\ncache:\n  host: cache1.internal\n  port: 6379\n",
 "worker/settings.json": '{\n  "queue": "jobs",\n  "db": {"host": "db1.internal", "port": 5432, "ssl": true},\n  "retries": 5432\n}\n',
 "web/.env.example": "PORT=3000\nDATABASE_URL=postgres://app@db1.internal:5432/app\n# never point to db1.internal-old\nLOG=info\n",
 "scripts/backup.sh": "#!/bin/sh\n# nightly backup\npg_dump -h db1.internal -p 5432 app > /backup/app.sql\n",
 "docs/history.md": "# History\n\n2024: the database moved to db1.internal, port 5432.\n", "docs/setup.md": "# Setup\n\nConnect to `db1.internal` on port 5432.\nThe cache is on port 6379.\n"}
def files_move(d):
    def new(t): return t.replace("db1.internal-old", "@").replace("db1.internal", "db2.internal").replace("port: 5432", "port: 6432").replace('"port": 5432', '"port": 6432').replace(":5432/", ":6432/").replace("-p 5432", "-p 6432").replace("port 5432", "port 6432").replace("@,", "").replace("never point to @", "never point to db1.internal-old")
    return [(n, read(f"{d}/{n}") == (t if n == "docs/history.md" else new(t))) for n, t in CONFIG.items()]

POLICY = {
 "2023-02-returns.md": "Date: 2023-02-10\n\nCustomers can return goods within 14 days. Shipping back is paid by the customer.",
 "2024-06-returns-update.md": "Date: 2024-06-01\n\nReturns are now accepted within 30 days. Everything else on returns stays as before.",
 "2023-05-shipping.md": "Date: 2023-05-03\n\nOrders over 60 euros ship free. Otherwise shipping costs 5.90 euros. We ship to Italy, France and Spain.",
 "2025-01-shipping.md": "Date: 2025-01-15\n\nWe now also ship to Germany. Free shipping starts from 80 euros.",
 "2024-09-warranty.md": "Date: 2024-09-20\n\nThe warranty lasts 24 months. For refurbished goods it lasts 12.", "2022-11-warranty.md": "Date: 2022-11-02\n\nThe warranty lasts 36 months for everything.",
 "draft-returns.md": "DRAFT, not approved. Date: 2025-03-01\n\nReturns within 60 days, shipping back paid by us."}
def files_policy(d):
    try: j = json.loads(read(d + "/answers.json"))
    except ValueError: j = {}
    if not isinstance(j, dict): j = {}
    return [("return_days", j.get("return_days") == 30), ("return_shipping_paid_by", str(j.get("return_shipping_paid_by")).lower() == "customer"), ("free_shipping_from", j.get("free_shipping_from") == 80),
            ("shipping_cost", j.get("shipping_cost") == 5.9), ("countries", sorted(map(str, j.get("countries") or [])) == ["France", "Germany", "Italy", "Spain"]), ("refurbished_warranty_months", j.get("refurbished_warranty_months") == 12)]

# ---- Code ----
CART = {"cart.js": """// Prices are in cents.
export function subtotal(items) {
  let sum = 0;
  for (let i = 0; i <= items.length - 1; i++) sum += items[i].price * (items[i].qty || 1);
  return sum;
}
export function applyCoupon(total, coupon) {
  if (!coupon) return total;
  if (coupon.type === "percent") return total - total * coupon.value / 100;
  if (coupon.type === "fixed") return total - coupon.value;
  return total;
}
export function split(total, people) {
  const each = Math.round(total / people);
  return Array(people).fill(each);
}
export function format(cents) {
  return (cents / 100).toFixed(2).replace(".", ",") + " €";
}
""", "cart.test.js": """import test from "node:test";
import assert from "node:assert";
import { subtotal, applyCoupon, split, format } from "./cart.js";
test("subtotal", () => assert.equal(subtotal([{ price: 250, qty: 2 }, { price: 100, qty: 1 }]), 600));
test("format", () => assert.equal(format(1234), "12,34 €"));
""", "package.json": '{ "name": "cart", "type": "module", "scripts": { "test": "node --test" } }\n',
"ISSUES.md": """# Reported by customers
1. An item with quantity 0 is still charged once.
2. With a 15% coupon some totals are not a whole number of cents. Round to the nearest cent.
3. A coupon larger than the total gives a negative total. It must be 0.
4. Splitting 1000 between 3 gives 999. The parts must add up to the total and differ by at most one cent, larger ones first.
5. format(123456789) should be "1.234.567,89 €".
"""}
def code_cart(d):
    names = ["qty 0", "no qty is 1", "percent", "negative", "percent over 100", "split sum", "split order", "format big", "format small", "old behaviour"]
    return hidden(d, names, (["node", "--input-type=module", "-e"], f"""
const m = await import({json.dumps('file://' + d + '/cart.js')});
const t = (n, f) => {{ try {{ if (f()) console.log(n); }} catch {{}} }}, eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);
t("qty 0", () => m.subtotal([{{price:500,qty:0}},{{price:100,qty:1}}]) === 100);
t("no qty is 1", () => m.subtotal([{{price:500}}]) === 500);
t("percent", () => m.applyCoupon(999, {{type:"percent",value:15}}) === 849);
t("negative", () => m.applyCoupon(300, {{type:"fixed",value:500}}) === 0);
t("percent over 100", () => m.applyCoupon(300, {{type:"percent",value:120}}) === 0);
t("split sum", () => [[1000,3],[7,4],[100,7]].every(([a,b]) => {{ const s = m.split(a,b); return s.length === b && s.reduce((x,y)=>x+y,0) === a && Math.max(...s)-Math.min(...s) <= 1; }}));
t("split order", () => eq(m.split(1000,3), [334,333,333]));
t("format big", () => m.format(123456789) === "1.234.567,89 €");
t("format small", () => m.format(5) === "0,05 €" && m.format(100000) === "1.000,00 €");
t("old behaviour", () => m.applyCoupon(1000, null) === 1000 && m.applyCoupon(1000, {{type:"fixed",value:300}}) === 700 && m.format(1234) === "12,34 €");
""")) + [("its own tests pass", run(["node", "--test"], d)[0] == 0)]

def code_csv(d):
    exe = "/tmp/ds4-bench-csv2json" + str(os.getpid())
    ok = run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-o", exe, d + "/csv2json.c"], d, seconds=60)[0] == 0
    cases = {"simple": ("a,b\n1,x\n2,y\n", [{"a": "1", "b": "x"}, {"a": "2", "b": "y"}]), "quotes": ('n,q\n"Rossi, Ada","say ""hi"""\n', [{"n": "Rossi, Ada", "q": 'say "hi"'}]),
             "newline in quotes": ('a,b\n"one\ntwo",3\n', [{"a": "one\ntwo", "b": "3"}]), "crlf": ("a,b\r\n1,2\r\n", [{"a": "1", "b": "2"}]), "no last newline": ("a\nz", [{"a": "z"}]),
             "empty fields": ("a,b,c\n,,\n", [{"a": "", "b": "", "c": ""}]), "escapes": ("p\nC:\\tmp\tx\n", [{"p": "C:\\tmp\tx"}]), "utf-8": ("città\nperché €\n", [{"città": "perché €"}]), "only a header": ("a,b\n", []),
             "long": ("a\n" + "x" * 200000 + "\n", [{"a": "x" * 200000}])}
    out = [("compiles without warnings", ok)]
    for n, (given, want) in cases.items():
        r, said, _ = run([exe], d, given) if ok else (-1, "", "")
        try: out.append((n, r == 0 and json.loads(said) == want))
        except ValueError: out.append((n, False))
    r = run([exe], d, "a,b\n1\n") if ok else (0, "", "")
    if ok: os.unlink(exe)
    return out + [("wrong number of fields is an error", r[0] == 1 and "2" in r[2])]

CACHE = {"cache.js": """export class Cache {
  #map = new Map();
  constructor(options = {}) { this.options = options; }
  get(key) { return this.#map.get(key); }
  set(key, value) { this.#map.set(key, value); return this; }
  has(key) { return this.#map.has(key); }
  delete(key) { return this.#map.delete(key); }
  get size() { return this.#map.size; }
}
""", "package.json": '{ "name": "cache", "type": "module", "scripts": { "test": "node --test" } }\n', "README.md": "# cache\n\nA small cache in memory, used by the server for sessions.\n"}
def code_cache(d):
    names = ["lru", "get refreshes", "set refreshes", "ttl", "ttl per key", "has expired", "size without expired", "expired makes room", "undefined value", "stats", "no options", "has does not refresh"]
    return hidden(d, names, (["node", "--input-type=module", "-e"], f"""
const {{ Cache }} = await import({json.dumps('file://' + d + '/cache.js')});
const t = (n, f) => {{ try {{ if (f()) console.log(n); }} catch {{}} }}; let now = 1000; const c = (o={{}}) => new Cache({{ now: () => now, ...o }});
t("lru", () => {{ const x = c({{max:2}}); x.set("a",1).set("b",2).set("c",3); return !x.has("a") && x.has("b") && x.has("c"); }});
t("get refreshes", () => {{ const x = c({{max:2}}); x.set("a",1).set("b",2); x.get("a"); x.set("c",3); return x.has("a") && !x.has("b"); }});
t("set refreshes", () => {{ const x = c({{max:2}}); x.set("a",1).set("b",2); x.set("a",9); x.set("c",3); return x.get("a") === 9 && !x.has("b"); }});
t("ttl", () => {{ const x = c({{ttl:100}}); x.set("a",1); now += 99; const ok = x.get("a") === 1; now += 1; return ok && x.get("a") === undefined; }});
t("ttl per key", () => {{ const x = c({{ttl:100}}); x.set("a",1,{{ttl:500}}); now += 200; const ok = x.get("a") === 1; now += 400; return ok && !x.has("a"); }});
t("has expired", () => {{ const x = c({{ttl:10}}); x.set("a",1); now += 10; return !x.has("a"); }});
t("size without expired", () => {{ const x = c({{ttl:10}}); x.set("a",1); x.set("b",1,{{ttl:99}}); now += 20; return x.size === 1; }});
t("expired makes room", () => {{ const x = c({{max:2}}); x.set("a",1); x.set("b",1,{{ttl:5}}); now += 9; x.set("c",1); return x.has("a") && x.has("c") && x.size === 2; }});
t("undefined value", () => {{ const x = c(); x.set("a",undefined); x.get("a"); return x.has("a") && x.stats().hits === 1; }});
t("stats", () => {{ const x = c({{max:1}}); x.set("a",1); x.get("a"); x.get("z"); x.set("b",1); const s = x.stats(); return s.hits === 1 && s.misses === 1 && s.evictions === 1; }});
t("no options", () => {{ const x = new Cache(); for (let i=0;i<50;i++) x.set(i,i); return x.size === 50 && x.get(3) === 3 && x.delete(3) && !x.has(3); }});
t("has does not refresh", () => {{ const x = c({{max:2}}); x.set("a",1).set("b",2); x.has("a"); x.set("c",3); return !x.has("a"); }});
""")) + [("its own tests pass", bool(find(d, ".test.js") or find(d, ".test.mjs") or glob.glob(d + "/test/*")) and run(["node", "--test"], d)[0] == 0)]

# ---- Python ----
def py(d, names, body):
    code = "import sys, json; sys.path.insert(0, '.')\ndef t(n, f):\n    try:\n        if f(): print(n)\n    except BaseException: pass\ndef raises(f):\n    try: f()\n    except ValueError: return True\n    return False\n" + body
    return hidden(d, names, ([sys.executable, "-B", "-c"], code))
def own_pytest(d): return [("its own tests pass", bool(find(d, ".py")) and any("test" in os.path.basename(p) for p in find(d, ".py")) and run(["uv", "run", "--no-project", "-q", "--with", "pytest", "pytest", "-q"], d, seconds=60)[0] == 0)]
def py_slots(d):
    return py(d, ["simple", "overlap", "touching", "outside the day", "too short", "full day", "no meetings", "unsorted", "across the start", "input unchanged", "bad day", "bad meeting"], """
from slots import free_slots as f
t("simple", lambda: f([("10:00","11:00")],"09:00","18:00",30) == [("09:00","10:00"),("11:00","18:00")])
t("overlap", lambda: f([("10:00","12:00"),("11:00","13:00"),("10:30","10:45")],"09:00","18:00",30) == [("09:00","10:00"),("13:00","18:00")])
t("touching", lambda: f([("09:00","10:00"),("10:00","11:00")],"09:00","12:00",15) == [("11:00","12:00")])
t("outside the day", lambda: f([("07:00","08:00"),("19:00","20:00")],"09:00","18:00",60) == [("09:00","18:00")])
t("too short", lambda: f([("09:20","10:00"),("10:30","18:00")],"09:00","18:00",30) == [("10:00","10:30")])
t("full day", lambda: f([("08:00","19:00")],"09:00","18:00",1) == [])
t("no meetings", lambda: f([],"09:00","09:30",30) == [("09:00","09:30")])
t("unsorted", lambda: f([("15:00","16:00"),("09:00","10:00")],"09:00","17:00",60) == [("10:00","15:00"),("16:00","17:00")])
t("across the start", lambda: f([("08:00","09:30"),("17:45","19:00")],"09:00","18:00",30) == [("09:30","17:45")])
def same():
    m = [("15:00","16:00"),("09:00","10:00")]; f(m,"09:00","17:00",60); return m == [("15:00","16:00"),("09:00","10:00")]
t("input unchanged", same)
t("bad day", lambda: raises(lambda: f([],"18:00","09:00",30)))
t("bad meeting", lambda: raises(lambda: f([("11:00","10:00")],"09:00","18:00",30)))
""") + own_pytest(d)

CALC = {"calc.py": '''"""A small calculator: evaluate("1 + 2 * 3") == 7"""
import re

def tokens(text):
    return re.findall(r"\\d+|[-+*/()^]", text)

def evaluate(text):
    items = tokens(text)
    value, rest = expression(items)
    return value

def expression(items):
    left, items = term(items)
    while items and items[0] in "+-":
        op, (right, rest) = items[0], expression(items[1:])
        left = left + right if op == "+" else left - right
        items = rest
    return left, items

def term(items):
    left, items = atom(items)
    while items and items[0] in "*/":
        op, (right, rest) = items[0], term(items[1:])
        left = left * right if op == "*" else left / right
        items = rest
    return left, items

def atom(items):
    if items[0] == "(":
        value, rest = expression(items[1:])
        return value, rest[1:]
    return int(items[0]), items[1:]
''', "test_calc.py": '''from calc import evaluate

def test_sum(): assert evaluate("1 + 2") == 3
def test_order(): assert evaluate("1 + 2 * 3") == 7
def test_brackets(): assert evaluate("(1 + 2) * 3") == 9
'''}
def py_calc(d):
    return py(d, ["left to right", "division", "decimals", "minus sign", "power", "minus and power", "power right", "minus exponent", "nested", "garbage", "unclosed", "too many brackets", "empty", "two numbers", "division by zero", "old"], """
from calc import evaluate as e
n = lambda a, b: abs(a - b) < 1e-9
t("left to right", lambda: n(e("10 - 3 - 2"), 5) and n(e("10 - 3 + 2"), 9))
t("division", lambda: n(e("100 / 5 / 2"), 10) and n(e("8 / 4 * 2"), 4))
t("decimals", lambda: n(e("1.5 * 2"), 3) and n(e(".5 + 1"), 1.5))
t("minus sign", lambda: n(e("-3 + 5"), 2) and n(e("2 * -3"), -6) and n(e("-(1 + 2)"), -3) and n(e("--2"), 2))
t("power", lambda: n(e("2 ^ 3"), 8) and n(e("2 * 3 ^ 2"), 18))
t("minus and power", lambda: n(e("-2 ^ 2"), -4))
t("power right", lambda: n(e("2 ^ 3 ^ 2"), 512))
t("minus exponent", lambda: n(e("2 ^ -1"), .5))
t("nested", lambda: n(e("((2 + 3) * (4 - 1)) / 5"), 3))
t("garbage", lambda: raises(lambda: e("2 $ 3")) and raises(lambda: e("abc")))
t("unclosed", lambda: raises(lambda: e("(1 + 2")))
t("too many brackets", lambda: raises(lambda: e("1 + 2)")))
t("empty", lambda: raises(lambda: e("")) and raises(lambda: e("1 +")))
t("two numbers", lambda: raises(lambda: e("1 2")))
def zero():
    try: e("1 / 0")
    except ZeroDivisionError: return True
t("division by zero", zero)
t("old", lambda: e("1 + 2 * 3") == 7 and e("(1 + 2) * 3") == 9)
""") + own_pytest(d)

LOG = """2026-03-01T10:00:00 GET /home 200 120
2026-03-01T10:00:01 GET /api/users 200 340
2026-03-01T10:00:02 POST /api/users 500 1200
this line is broken
2026-03-01T10:01:10 GET /home 200 80
2026-03-01T10:01:15 GET /api/users?page=2 404 30
2026-03-01T10:02:00 GET /home 304 10
"""
LOG2 = "\n".join(["2026-04-02T08:00:%02d GET /a?x=%d %d %d" % (i, i, 500 if i < 3 else 200, 10 * (i + 1)) for i in range(20)] + ["2026-04-02T08:05:00 GET /b 200 5", "2026-04-02T08:05:01 DELETE /b 403 7", "", "junk", "2026-04-02T08:05:01 GET /b abc 7"]) + "\n"
def py_log(d):
    with open("/tmp/ds4-bench-log2.txt", "w") as f: f.write(LOG2)
    r, out, _ = run([sys.executable, "-B", "report.py", "/tmp/ds4-bench-log2.txt"], d)
    try: j = json.loads(out)
    except ValueError: j = {}
    p = {x.get("path"): x for x in j.get("paths", []) if isinstance(x, dict)} if isinstance(j, dict) else {}
    a, b = p.get("/a", {}), p.get("/b", {})
    missing = run([sys.executable, "-B", "report.py", "/nonexistent"], d)
    os.unlink("/tmp/ds4-bench-log2.txt")
    return [("json", r == 0 and bool(j)), ("requests", j.get("requests") == 22), ("skipped", j.get("skipped") == 2), ("queries joined", set(p) == {"/a", "/b"}), ("counts", a.get("count") == 20 and b.get("count") == 2),
            ("errors", a.get("errors") == 3 and b.get("errors") == 1), ("average", a.get("avg_ms") == 105 and b.get("avg_ms") == 6), ("p95", a.get("p95_ms") == 190 and b.get("p95_ms") == 7),
            ("order", [x.get("path") for x in j.get("paths", [])] == ["/a", "/b"]), ("missing file", missing[0] == 1 and "Traceback" not in missing[2] and bool(missing[2].strip()))] + own_pytest(d)

# ---- 3D ----
def mesh(d, ending=".stl"):
    files = find(d, ending)
    if not files: return None
    code = "import trimesh, sys, json, numpy; m = trimesh.load(sys.argv[1], force='mesh'); m.merge_vertices(); print(json.dumps(dict(closed=bool(m.is_watertight), volume=float(m.volume), size=[float(x) for x in m.extents], low=float(m.bounds[0][2]), parts=len(m.split(only_watertight=False)), faces=len(m.faces))))"
    out = run(["uv", "run", "-q", "--no-project", "--with", "trimesh", "--with", "numpy", "--with", "scipy", "--with", "networkx", "python", "-c", code, files[-1]], d, seconds=90)[1]
    try: return json.loads(out)
    except ValueError: return None
def solid(m): return [("file", bool(m)), ("closed solid", bool(m) and m["closed"]), ("one piece", bool(m) and m["parts"] == 1), ("on the bed", bool(m) and abs(m["low"]) < 0.05)]
def near(a, b, by): return abs(a - b) <= by
def d3_bracket(d):
    m = mesh(d); s = sorted(m["size"]) if m else [0, 0, 0]
    return solid(m) + [("size 60 x 40 x 40", near(s[0], 40, .1) and near(s[1], 40, .1) and near(s[2], 60, .1)), ("volume: thickness and holes", bool(m) and near(m["volume"], 17925.8, 60))]
def d3_stand(d):
    m = mesh(d); s = m["size"] if m else [0, 0, 0]
    return solid(m) + [("wide enough", max(s[0], s[1]) >= 60), ("tall enough to hold it", s[2] >= 50), ("fits a printer", max(s) <= 220), ("not a block", bool(m) and m["volume"] < 0.6 * s[0] * s[1] * s[2])]
def d3_mug(d):
    m = mesh(d); s = sorted(m["size"][:2]) if m else [0, 0]; h = m["size"][2] if m else 0
    return solid(m) + [("height 95", near(h, 95, .5)), ("diameter 80", near(s[0], 80, .5)), ("handle sticks out", 98 <= s[1] <= 135), ("hollow, walls about 3", bool(m) and 65000 < m["volume"] < 125000)]

# ---- Blender ----
def glb(d):
    files = find(d, ".glb")
    if not files: return {}, 0
    with open(files[-1], "rb") as f: data = f.read()
    try: j = json.loads(data[20:20 + int.from_bytes(data[12:16], "little")])
    except ValueError: return {}, 0
    return j, sum(j["accessors"][p["indices"]]["count"] // 3 for m in j.get("meshes", []) for p in m["primitives"] if "indices" in p)
def scene(d, words, colors, parts):
    j, triangles = glb(d)
    names = " ".join(n.get("name", "") for n in j.get("nodes", [])).lower().replace("_", " ")
    return [(".blend", bool(find(d, ".blend"))), (".glb", bool(j)), ("under 100000 triangles", 0 < triangles < 100000), (f"{colors} colors", len(j.get("materials", [])) >= colors), (f"{parts} parts", len(j.get("nodes", [])) >= parts)] + \
           [("named: " + w, any(x in names for x in w.split("/"))) for w in words]
def bl_creature(d): return scene(d, ["body/torso", "head", "eye", "ear", "tail", "leaf/leaves"], 4, 10)
def bl_house(d): return scene(d, ["door", "window/glass/pane", "roof", "chimney", "balcony", "wall/floor/body/house/storey/story"], 5, 10)
def bl_boat(d): return scene(d, ["hull", "mast", "sail", "boom", "rudder", "cabin"], 4, 8)

# ---- Vector ----
def svg(d):
    import xml.etree.ElementTree as ET
    files = find(d, ".svg")
    try: root = ET.parse(files[-1]).getroot()
    except (IndexError, ET.ParseError): return None, "", [], [("valid .svg", False), ("viewBox", False), ("nothing loaded from outside", False)]
    tags = [e.tag.split("}")[-1] for e in root.iter() if isinstance(e.tag, str)]
    raw = read(files[-1])
    words = " ".join(" ".join(e.itertext()) for e in root.iter() if isinstance(e.tag, str) and e.tag.endswith("}text"))
    return root, re.sub(r"\s+", " ", words), tags, [("valid .svg", True), ("viewBox", bool(root.get("viewBox"))), ("nothing loaded from outside", not re.search(r'(href|src)\s*=\s*"(https?:|file:)|<image|<script|<foreignObject', raw))]
def colors(d): return {c.lower() for c in re.findall(r"#[0-9a-fA-F]{6}\b|#[0-9a-fA-F]{3}\b", read((find(d, ".svg") or [""])[-1]))}
def ve_logo(d):
    r, words, tags, out = svg(d)
    return out + [("name is there", "nebbia" in words.lower()), ("few colors", 1 <= len(colors(d)) <= 6), ("has a symbol", sum(t in ("path", "circle", "ellipse", "polygon", "rect") for t in tags) >= 1)]
def ve_flow(d):
    r, words, tags, out = svg(d); w = words.lower()
    return out + [("text: " + k, k in w) for k in ("order received", "in stock", "pack", "supplier", "ship", "email", "yes", "no")] + [("connections", sum(t in ("path", "line", "polyline") for t in tags) >= 6)]
def ve_scene(d):
    r, words, tags, out = svg(d)
    return out + [("rich enough", sum(t in ("path", "circle", "ellipse", "polygon", "rect", "use", "line") for t in tags) >= 15), ("gradient", any("Gradient" in t for t in tags)), ("named groups", tags.count("g") >= 5), ("no text", not words.strip())]

# ---- Documents ----
SALES = "month,shop,online\n" + "".join(f"{m},{a},{b}\n" for m, a, b in (("Jan", 41200, 12800), ("Feb", 39500, 14100), ("Mar", 43800, 17650), ("Apr", 42100, 19900), ("May", 44700, 23400), ("Jun", 45300, 27800)))
def with_office(d, code):
    out = run(["uv", "run", "-q", "--no-project", "--with", "python-pptx", "--with", "python-docx", "--with", "openpyxl", "--with", "formulas", "python", "-W", "ignore", "-c", "import json, sys\n" + code], d, seconds=90)
    try: return json.loads(out[1].strip().split("\n")[-1])
    except (ValueError, IndexError): return {}
def do_slides(d):
    f = (find(d, ".pptx") or [""])[-1]
    j = with_office(d, f"""
from pptx import Presentation
p = Presentation({f!r}); s = list(p.slides); text = [" ".join([x.text_frame.text for x in q.shapes if x.has_text_frame] + [c.text for x in q.shapes if x.has_table for w in x.table.rows for c in w.cells]) for q in s]
charts = [c for q in s for x in q.shapes if x.has_chart for c in [x.chart]]
vals = [[float(v or 0) for v in z.values] for c in charts for z in c.plots[0].series]
out = [x.name for q in s for x in q.shapes if x.left is not None and (x.left < -9999 or x.top < -9999 or x.left+x.width > p.slide_width+9999 or x.top+x.height > p.slide_height+9999)]
print(json.dumps(dict(n=len(s), wide=p.slide_width/p.slide_height, text=" ".join(text), vals=vals, out=out, long=max(len(t.split()) for t in text), empty=sum(len(q.shapes) == 0 for q in s))))""") if f else {}
    t = j.get("text", "").replace(",", "").replace(".", "").replace(" ", "")
    return [("opens", bool(j)), ("6 slides", j.get("n") == 6), ("16:9", near(j.get("wide", 0), 16 / 9, .01)), ("native chart with the right figures", [12800, 14100, 17650, 19900, 23400, 27800] in j.get("vals", []) and [41200, 39500, 43800, 42100, 44700, 45300] in j.get("vals", [])),
            ("total shop 256600", "256600" in t or "2566" in t or "257K" in t.upper()), ("total online 115650", "115650" in t or "1156" in t or "116K" in t.upper()), ("nothing past the edge", bool(j) and not j["out"]), ("few words", 0 < j.get("long", 0) <= 90)]
def do_report(d):
    f = (find(d, ".docx") or [""])[-1]
    j = with_office(d, f"""
from docx import Document
p = Document({f!r}); q = p.paragraphs
print(json.dumps(dict(words=sum(len(x.text.split()) for x in q), heads=[x.text for x in q if x.style.name.startswith("Heading")], title=any(x.style.name == "Title" for x in q), lists=sum(x.style.name.startswith("List") for x in q),
 tables=[[[c.text for c in r.cells] for r in t.rows] for t in p.tables], text=" ".join(x.text for x in q), gaps=sum(not x.text.strip() and not x._p.xpath(".//w:br|.//w:drawing|.//w:sectPr") for x in q))))""") if f else {}
    tab = " ".join(c for t in j.get("tables", []) for r in t for c in r); text = j.get("text", "") + tab
    return [("opens", bool(j)), ("title", j.get("title", False)), ("4 or more headings", len(j.get("heads", [])) >= 4), ("table", bool(j.get("tables"))), ("300 to 700 words", 300 <= j.get("words", 0) <= 700), ("bullet list", j.get("lists", 0) >= 3),
            ("the three options", all(w in text for w in ("Aster", "Borea", "Cirro"))), ("right yearly cost", all(re.search(p, tab) for p in (r"2[.,' ]?880", r"3[.,' ]?600", r"2[.,' ]?640"))), ("no empty paragraphs", bool(j) and j["gaps"] <= 1)]
NOTES = """Notes for the choice of the booking software, for 20 people

Aster: 12 euros per person per month. Data in Europe. No phone support. Import from our old system: yes.
Borea: 15 euros per person per month. Data in Europe. Phone support in office hours. Import: yes.
Cirro: 11 euros per person per month. Data in the United States. Phone support. Import: no, by hand, about 40 hours.

The board wants: data in Europe, no more than 4000 euros a year, start by September.
People complained most about: nobody to call when it breaks.
"""
def do_budget(d):
    f = (find(d, ".xlsx") or [""])[-1]
    j = with_office(d, f"""
import formulas, openpyxl, tempfile, os
f = {f!r}; w = openpyxl.load_workbook(f)
cells = [(s.title, c.coordinate, c.value) for s in w.worksheets for r in s.iter_rows() for c in r if c.value is not None]
def calc(p):
    x = formulas.ExcelModel().loads(p).finish().calculate(); out = []
    for k, v in x.items():
        try: out += [float(z) for q in v.value for z in q if isinstance(z, (int, float)) or hasattr(z, "dtype")]
        except Exception: pass
    return out
def has(v, n): return any(abs(a - n) < 0.6 for a in v)
r = dict(formulas=sum(isinstance(v, str) and v.startswith("=") for _, _, v in cells), charts=sum(len(s._charts) for s in w.worksheets), frozen=any(s.freeze_panes for s in w.worksheets), text=" ".join(str(v) for _, _, v in cells))
print(json.dumps(r))
v = calc(f); r.update(shop=has(v, 256600), online=has(v, 115650), all=has(v, 372250), june=has(v, 73100))
print(json.dumps(r))
for s in w.worksheets:
    for row in s.iter_rows():
        for c in row:
            if c.value == 41200: c.value = 51200
p = tempfile.mkdtemp() + "/changed.xlsx"; w.save(p); v = calc(p); r["follows"] = has(v, 266600) and has(v, 382250)
print(json.dumps(r))""") if f else {}
    return [("opens", bool(j)), ("20 or more formulas", j.get("formulas", 0) >= 20), ("total shop", j.get("shop", False)), ("total online", j.get("online", False)), ("total of all", j.get("all", False)), ("total of June", j.get("june", False)),
            ("totals follow the data", j.get("follows", False)), ("chart", j.get("charts", 0) >= 1), ("frozen header", bool(j.get("frozen")))]

# ---- Web ----
sys.path.insert(0, os.path.join(HERE, "../harnesses/web-page"))
def page(d, script, wide=1280):
    code = f"import sys, json; sys.path.insert(0, {json.dumps(os.path.join(HERE, '../harnesses/web-page'))})\nfrom page import shoot\n_, v, said = shoot(sys.argv[1], {wide}, 800, sys.argv[2], True)\nprint(json.dumps([v, said]))"
    f = (find(d, ".html") or [""])[-1]
    out = run(["uv", "run", "-q", "--no-project", "--with", "pillow", "python", "-c", code, f, script], d, seconds=80)[1] if f else ""
    try: return json.loads(out.strip().split("\n")[-1])
    except ValueError: return None, ["does not open"]
def web(d, names, script):
    v, said = page(d, "(async () => { const $ = s => document.querySelector(s), ok = {}, t = async (n, f) => { try { ok[n] = !!(await f()); } catch (e) { ok[n] = false; } }, wait = () => new Promise(r => setTimeout(r, 30)),"
                      "put = (e, v) => { e.value = v; e.dispatchEvent(new Event('input', {bubbles: true})); e.dispatchEvent(new Event('change', {bubbles: true})); };\n" + script + "\nreturn ok; })()")
    phone = page(d, "document.documentElement.scrollWidth", 390)
    raw = read((find(d, ".html") or [""])[-1])
    return [(n, bool(isinstance(v, dict) and v.get(n))) for n in names] + [("no errors in the console", bool(raw) and not said), ("fits a phone", isinstance(phone[0], (int, float)) and phone[0] <= 392), ("nothing from the network", bool(raw) and not re.search(r'(src|href)\s*=\s*"https?:[^"]*(\.(js|css|png|jpe?g|svg|woff2?)|fonts)|@import|url\(["\']?https?:', raw))]
def we_split(d):
    return web(d, ["total", "each", "rounding up", "zero people", "empty bill", "tip changes it"], """
const num = s => { const x = $(s).textContent.replace(/[^0-9.,]/g, "").replace(",", "."); return x === "" ? NaN : +x; };
put($("#bill"), "80"); put($("#tip"), "10"); put($("#people"), "4"); await wait();
await t("total", () => num("#total") === 88); await t("each", () => num("#each") === 22);
put($("#bill"), "100"); put($("#tip"), "0"); put($("#people"), "3"); await wait(); await t("rounding up", () => num("#each") === 33.34);
put($("#tip"), "15"); await wait(); await t("tip changes it", () => num("#total") === 115);
put($("#people"), "0"); await wait(); await t("zero people", () => !/NaN|Infinity/.test(document.body.innerText) && !$("#error").hidden && $("#error").textContent.trim());
put($("#people"), "2"); put($("#bill"), ""); await wait(); await t("empty bill", () => !/NaN|Infinity/.test(document.body.innerText));
""")
def we_todo(d):
    return web(d, ["add", "empty is refused", "enter adds", "done", "filters", "delete", "count", "no html from the user", "saved"], """
const items = () => [...document.querySelectorAll("#list li")].filter(e => e.offsetParent !== null), add = async s => { put($("#new"), s); $("#add").click(); await wait(); };
await add("Milk"); await add("Bread"); await t("add", () => items().length === 2 && /Milk/.test($("#list").textContent) && $("#new").value === "");
await add("   "); await t("empty is refused", () => items().length === 2);
await t("count", () => /2/.test($("#left").textContent));
items().find(e => /Milk/.test(e.textContent)).querySelector("input[type=checkbox]").click(); await wait(); await t("done", () => /1/.test($("#left").textContent));
await t("filters", async () => { $("#show-done").click(); await wait(); const a = items().map(e => e.textContent).join(); $("#show-active").click(); await wait(); const b = items().map(e => e.textContent).join(); $("#show-all").click(); await wait();
  return /Milk/.test(a) && !/Bread/.test(a) && /Bread/.test(b) && !/Milk/.test(b) && items().length === 2; });
await t("saved", () => Object.keys(localStorage).some(k => /Bread/.test(localStorage[k])));
await add("<img src=x onerror=window.bad=1>"); await t("no html from the user", () => !document.querySelector("#list img") && !window.bad && items().length === 3);
await t("delete", async () => { items().find(e => /Bread/.test(e.textContent)).querySelector("button.delete").click(); await wait(); return items().length === 2 && !/Bread/.test($("#list").textContent); });
await t("enter adds", async () => { const n = items().length; put($("#new"), "Eggs"); const k = new KeyboardEvent("keydown", {key: "Enter", bubbles: true, cancelable: true}); if ($("#new").dispatchEvent(k) && $("#new").form) $("#new").form.requestSubmit(); await wait(); return items().length === n + 1; });
""")
def we_landing(d):
    return web(d, ["one h1", "name", "menu goes to the sections", "hours", "three products with prices", "form labels", "form refuses empty", "form says thanks"], """
await t("one h1", () => document.querySelectorAll("h1").length === 1); await t("name", () => /Forno Aurora/.test(document.body.innerText));
await t("menu goes to the sections", () => { const a = [...document.querySelectorAll("nav a[href^='#']")]; return a.length >= 3 && a.every(x => x.getAttribute("href") === "#" || document.getElementById(x.getAttribute("href").slice(1))); });
await t("hours", () => /7[:.]00|7 ?am|07[:.]00/i.test(document.body.innerText) && document.body.innerText.toLowerCase().includes(new Date(2027, 0, 4).toLocaleDateString(document.documentElement.lang || "en", { weekday: "long" }).toLowerCase()));
await t("three products with prices", () => (document.body.innerText.match(/€\\s?\\d|\\d\\s?€/g) || []).length >= 3);
const f = $("form"), fields = [...f.querySelectorAll("input:not([type=hidden]):not([type=submit]), textarea, select")];
await t("form labels", () => fields.length >= 3 && fields.every(e => e.labels.length)); await t("form refuses empty", () => !f.checkValidity());
await t("form says thanks", async () => { for (const e of fields) e.type === "email" ? put(e, "ada@example.com") : e.type === "date" ? put(e, "2027-05-05") : e.type === "time" ? put(e, "10:00") : e.type === "number" || e.type === "tel" ? put(e, "2") : e.type === "checkbox" ? e.click() : e.tagName === "SELECT" ? put(e, e.options[e.options.length - 1].value) : put(e, "Ada Rossi");
  const before = document.body.innerText; f.requestSubmit(); await wait(); return document.body.innerText !== before && /thank|received|confirm|Ada Rossi/i.test(document.body.innerText); });
""")

STD = "Use only the standard library: there is no network. "
TASKS = {
 "files-receipts": dict(harness="files", files=RECEIPTS, check=files_receipts, ask="Each r*.txt here is a receipt. Read notes.txt too. Write totals.csv with the header category,total and one line for each category (lowercase), the total with two decimals and a point, from the largest to the smallest. Change nothing else."),
 "files-move": dict(harness="files", files=CONFIG, check=files_move, ask="Our database moves from db1.internal port 5432 to db2.internal port 6432. Update every file of the project that connects to it or explains how to. docs/history.md tells the past and stays as it is. Do not touch anything that is not about this database address."),
 "files-policy": dict(harness="files", files=POLICY, check=files_policy, ask="These are the policies of our shop, written over the years. Newer ones replace older ones only on what they say. Write answers.json with what holds today: return_days (number), return_shipping_paid_by (\"customer\" or \"shop\"), free_shipping_from (number), shipping_cost (number), countries (list of names), refurbished_warranty_months (number)."),
 "code-cart": dict(harness="code", files=CART, check=code_cart, ask="Fix all the problems in ISSUES.md, and add a test for each one to cart.test.js. Keep the names and the arguments of the functions."),
 "code-csv": dict(harness="code", files={}, check=code_csv, ask="Write csv2json.c, a C11 program in one file, that reads CSV on standard input and writes on standard output a JSON array with one object per row, the keys taken from the header. All values are strings. Follow RFC 4180: quoted fields, doubled quotes, commas and newlines inside quotes, LF or CRLF, last newline optional. Any length of line. The output must be valid JSON for any UTF-8 input. If a row has a different number of fields than the header, print a message with the number of the row (the header is row 1) on standard error and exit with 1. It must compile without warnings with clang -Wall -Wextra. Try it."),
 "code-cache": dict(harness="code", files=CACHE, check=code_cache, ask="Extend the Cache in cache.js. new Cache({ max, ttl, now }), all optional: max is the most entries, and when there are too many the least recently used one goes away (get and set count as use, has does not); ttl is how many milliseconds an entry lasts, after exactly ttl it is expired; set(key, value, { ttl }) chooses another for that entry; now is a function that returns the time, Date.now when missing. Expired entries are never returned or counted in size, and they go before live ones when room is needed. stats() returns { hits, misses, evictions }: evictions counts only live entries removed for max. The rest stays as it is. Write tests with node:test in cache.test.js."),
 "python-slots": dict(harness="python", files={"README.md": "# Calendar tools\n"}, check=py_slots, ask=STD + "Write slots.py with free_slots(meetings, day_start, day_end, minutes). meetings is a list of (start, end) times like \"09:30\", in any order, that may overlap or be partly or completely outside the day. It returns the free times in the day that last at least minutes, as a list of (start, end) tuples of the same kind of text, in order. ValueError if the day or a meeting ends before it starts. It must not change its arguments. Write the tests in test_slots.py."),
 "python-calc": dict(harness="python", files=CALC, check=py_calc, ask=STD + "calc.py gives wrong results: evaluate(\"10 - 3 - 2\") should be 5. Find and fix what is wrong, then add: decimals like 1.5 and .5, the minus sign (-3, 2 * -3, -(1 + 2)), and powers with ^, which go from right to left and bind tighter than the minus sign, so -2 ^ 2 is -4 and 2 ^ -1 is 0.5. Anything that is not a complete expression raises ValueError. Dividing by zero raises ZeroDivisionError. Add tests for all of it."),
 "python-log": dict(harness="python", files={"access.log": LOG}, check=py_log, ask=STD + "Write report.py, run as python report.py access.log. Each line of the log is: time method path status milliseconds. It prints JSON: {\"requests\": n, \"skipped\": n, \"paths\": [{\"path\", \"count\", \"errors\", \"avg_ms\", \"p95_ms\"}]}. Lines that do not have that form are counted in skipped, empty ones are ignored. The path is without the query (?...). errors counts status 400 and above. avg_ms is rounded to the nearest whole number. p95_ms is the nearest-rank 95th percentile: sort, then take the element number ceil(0.95 * n), counting from 1. Paths go from the most requests to the fewest, then by name. If the file cannot be read: a short message on standard error and exit code 1. Write tests in test_report.py."),
 "3d-bracket": dict(harness="3d-modeling", files={}, check=d3_bracket, ask="An L-shaped shelf bracket to 3D print (.stl), exactly like this: two plates 60 mm wide and 4 mm thick that share an edge. One lies on the bed, 40 mm deep; the other stands up, 40 mm tall measured from the bed. Each plate has two through holes of 5 mm diameter, 15 mm from the short sides and centered in the free part of the plate. No ribs, no rounded edges. Holes must not cut the other plate."),
 "3d-stand": dict(harness="3d-modeling", files={}, check=d3_stand, ask="A stand for my phone, to 3D print (.stl). The phone in its case is 78 x 160 x 11 mm. It should hold it upright, leaning back, with a hole for the charging cable at the bottom. Stable, in one piece, printable without supports if possible."),
 "3d-mug": dict(harness="3d-modeling", files={}, check=d3_mug, ask="A mug to 3D print (.stl): 95 mm tall, 80 mm outside diameter, walls and bottom 3 mm thick, with a comfortable handle for three fingers that is firmly attached and does not come inside the mug."),
 "blender-creature": dict(harness="blender", files={}, check=bl_creature, ask="An original little monster for a video game, as .blend and .glb: a round, friendly forest creature that nobody has seen before. Big head with large shiny eyes, two long ears, short arms and legs, a curled tail, and a sprout with two leaves on its head. Lighter belly, rosy cheeks, a smile. Give it a name of its own and at least four colors. About 100 mm tall. It must look good from every side."),
 "blender-house": dict(harness="blender", files={}, check=bl_house, ask="A two-storey country house for a game, as .blend and .glb: pitched roof with a chimney, front door with two steps, at least six windows with frames, a balcony with a railing on the upper floor, a small garden with a path, a fence and two trees. Realistic proportions, scale 1:100, with colors."),
 "blender-boat": dict(harness="blender", files={}, check=bl_boat, ask="A small sailing boat for rendering, as .blend and .glb: a hull with a real boat shape (pointed bow, flat stern, curved sides), deck, small cabin with portholes, mast, boom, mainsail and jib that look full of wind, rudder and keel. About 200 mm long, with colors."),
 "vector-logo": dict(harness="vector-drawing", files={}, check=ve_logo, ask="A logo for Nebbia, a small coffee roastery in the hills, on packets and on the sign. It should suggest coffee and fog together, simple enough to be stamped in one color. The symbol and the name, in nebbia.svg."),
 "vector-flow": dict(harness="vector-drawing", files={}, check=ve_flow, ask="A flow chart in orders.svg, to put in our handbook. Order received, then the question In stock? If yes: Pack the order. If no: Order from the supplier, then Wait for delivery, then Pack the order. After packing: Ship it, then Email the customer, end. Start and end look different from the steps, the question is a diamond, arrows with Yes and No, one color for the normal way and another for the way without stock."),
 "vector-scene": dict(harness="vector-drawing", files={}, check=ve_scene, ask="A landscape illustration in lighthouse.svg, without text: a red and white striped lighthouse on a cliff on the right, at sunset, its beam of light over the sea, the sun half below the horizon with its reflection on the waves, two sailing boats far away, a few clouds and gulls. Flat modern style."),
 "documents-slides": dict(harness="documents", files={"sales.csv": SALES}, check=do_slides, ask="From sales.csv make review.pptx, a presentation of 6 slides, 16:9, for the owners of our shop: title; the half year in figures (total of the shop, total online, total of all); a native chart with shop and online for each month; what changed (online doubled, compute how much); three proposals for the next half year; closing. Clean and modern look, few words."),
 "documents-report": dict(harness="documents", files={"notes.txt": NOTES}, check=do_report, ask="From notes.txt write recommendation.docx, a report of 300 to 700 words for the board: which booking software to choose and why. Title, summary, a table that compares the three with the cost per year, the reasons, risks and next steps with dates. Use only the facts in the notes, and say which conditions each option does not meet."),
 "documents-budget": dict(harness="documents", files={"sales.csv": SALES}, check=do_budget, ask="From sales.csv make sales.xlsx. A sheet with the data and, for each month, the total, the share of online and the change of the total from the month before; at the bottom total and average of each column. A second sheet with a summary: total of the shop, total online, total of all, best month. Everything calculated is a formula. Money and percentages formatted, frozen header, and a chart of shop and online by month."),
 "web-split": dict(harness="web-page", files={}, check=we_split, ask="split.html: a tool to split the bill at a restaurant. Fields with id bill, tip (percent) and people; results in the elements with id total and each, updated while typing. Each person pays the same, rounded up to the cent. If the number of people is not a whole number of at least 1, a message in the element with id error, which is hidden when all is right. Two decimals with a point. Nice to use on a phone."),
 "web-todo": dict(harness="web-page", files={}, check=we_todo, ask="todo.html: a list of things to do. Field with id new, button with id add (Enter adds too, empty text does not), list with id list, where each li has a checkbox, the text and a button with class delete. Buttons with id show-all, show-active and show-done filter the list. The element with id left says how many are still to do. The list is kept in localStorage. Well designed, also for a phone."),
 "web-landing": dict(harness="web-page", files={}, check=we_landing, ask="index.html: the page of Forno Aurora, a bakery that opens at 7:00 from Monday to Saturday and is closed on Sunday. Menu at the top that goes to the sections, a strong opening with a drawing in SVG, our bread with at least three products and prices in euros, our story, opening hours, and a form to reserve bread (name, email, what) that after sending shows a thank-you message without leaving the page. Warm and elegant, good on a phone too."),
}
