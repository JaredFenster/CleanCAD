# Agents' entries run on the app's script thread, never its main (GUI) thread (app/main.cpp, py/src/Embed.cpp): an entry doing
# seconds of pure Python and heavy native reads leaves the main thread's beat (the stall watchdog) free and the view's frames
# coming, while what the entry asks of the window (cc.app.*) and of the design (ops, undo) is carried to the main thread and
# works as before; an exception reports right, an interrupt stops an entry.
#
# Driven as an agent drives it: through the app's own bridge (TCP, bridge.json in CLEANCAD_STATE_DIR), from a thread of this
# file's, which returns at once (the file is an entry itself: the bridge's run after it).
#   QT_QPA_PLATFORM=offscreen cleancad --no-recover --size 1400x900 --python tests/app/script_thread_ui.py
# Prints RESULT {..., "ok": ...}.
import base64
import json
import marshal
import os
import socket
import threading
import time
import traceback

from cleancad import _bridge

checks = {}
SHOTS = os.environ.get("CLEANCAD_SHOTS", "/tmp")
PID = os.getpid()


def say(*parts):
    # (Not print: while an entry runs, sys.stdout is that entry's stream to its client, this very thread.)
    os.write(1, (" ".join(str(p) for p in parts) + "\n").encode("utf-8", "replace"))


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    say("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail)[:1500])


class Client:
    def __init__(self):
        path = _bridge.info_path()
        for _ in range(400):
            try:
                with open(path) as f:
                    info = json.load(f)
                if info.get("pid") == PID:
                    break
            except (OSError, ValueError):
                pass
            time.sleep(0.05)
        self.sock = socket.create_connection(("127.0.0.1", int(info["port"])), timeout=120)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.r, self.w = self.sock.makefile("rb"), self.sock.makefile("wb")
        _bridge.write_frame(self.w, {"op": "hello", "token": info["token"]})
        self.hello = _bridge.read_frame(self.r)
        self.n = 0

    def run(self, source, interrupt_after=None):
        """Runs an entry; returns (its stdout, its stderr, the last frame, seconds)."""
        self.n += 1
        code = compile(source, "<entry %d>" % self.n, "exec")
        t0 = time.time()
        _bridge.write_frame(self.w, {"op": "run", "id": self.n, "code": base64.b64encode(marshal.dumps(code)).decode()})
        if interrupt_after is not None:
            n = self.n

            def later():
                time.sleep(interrupt_after)
                _bridge.write_frame(self.w, {"op": "interrupt", "id": n})
            threading.Thread(target=later, daemon=True).start()
        out, err = [], []
        while True:
            m = _bridge.read_frame(self.r)
            if m is None:
                return "".join(out), "".join(err), None, time.time() - t0
            if "out" in m:
                out.append(m["out"])
            elif "err" in m:
                err.append(m["err"])
            elif "ok" in m or "error" in m:
                return "".join(out), "".join(err), m, time.time() - t0

    def value(self, source):
        """An entry whose last printed line is JSON: that, parsed."""
        out, err, last, _ = self.run(source)
        if not last or "error" in last:
            raise RuntimeError("entry failed: %s %s" % (err[-2000:], (last or {}).get("error")))
        return json.loads(out.strip().splitlines()[-1])


SETUP = r'''
import json, time
import cleancad as cc
d = cc.Design("script thread")
s = d.sketch("base", "XY")
s.rect((-60, -40), (60, 40))
for i in range(8):
    for j in range(5):
        s.circle((-49 + 14 * i, -28 + 14 * j), d="6 mm")
d.extrude("Plate", s, "6 mm")
b = d.bodies[0]["id"]
d.fillet("Round", d.edges(b).parallel("Z").where(lambda e: e["type"] == "line"), "3 mm")
cc.app.view("iso")
cc.app.wait(300)
st = cc.app.ui_state()
print(json.dumps({"faces": len(d.faces(b)), "stalls": st["stalls"]["count"], "frames": st["camera"]["frames"],
                  "timeline": [r[0] for r in d.timeline()], "errors": d.errors}))
'''

# Seconds of an agent's work on the script thread: pure Python, then the native reads that held the window before (face and edge
# queries, topology, references, describe), while the "user" turns the wheel and the window is read every 200 ms.
HEAVY = r'''
w, h = cc.app.view_size()
events = []
for k in range(30):
    events.append({"at": 100 + 200 * k, "kind": "state"})
    if k % 2 == 0:
        events.append({"at": 150 + 200 * k, "kind": "wheel", "x": w / 2, "y": h / 2, "delta": 120})
# The browser, used meanwhile: a body's eye, its folder's row selected, collapsed and expanded by keys, a hover; and what would
# change the design from it, held off: F2 (rename), Delete, its right-click menu, a double-click.
rows = cc.app.rows("browser:tree")
at = [i for i, r in enumerate(rows) if r["key"].startswith("body:")][0]
bkey = rows[at]["key"]
fkey = [r["key"] for r in rows[:at] if r["depth"] == rows[at]["depth"] - 1][-1]
T = "browser:tree"
events += [
    {"at": 250, "kind": "press", "widget": T, "row": bkey, "eye": True}, {"at": 260, "kind": "release", "widget": T, "row": bkey, "eye": True},
    {"at": 450, "kind": "press", "widget": T, "row": fkey}, {"at": 460, "kind": "release", "widget": T, "row": fkey},
    {"at": 650, "kind": "key", "widget": T, "row": fkey, "key": "Left"},
    {"at": 750, "kind": "read", "widget": T},
    {"at": 850, "kind": "key", "widget": T, "row": fkey, "key": "Right"},
    {"at": 950, "kind": "read", "widget": T},
    {"at": 1000, "kind": "move", "widget": T, "row": bkey},
    {"at": 1050, "kind": "key", "widget": T, "row": fkey, "key": "F2"},
    {"at": 1060, "kind": "key", "widget": T, "row": fkey, "key": "Delete"},
    {"at": 1070, "kind": "context", "widget": T, "row": bkey},
    {"at": 1080, "kind": "double", "widget": T, "row": bkey},
    {"at": 1250, "kind": "read", "widget": T},
]
cc.app.post_input(events)
t_start = time.time()
x = 0
while time.time() - t_start < 2.5:
    for i in range(20000):
        x += i * i % 7
t_mid = time.time()
reads = 0
while time.time() - t_mid < 2.5:
    fs = d.faces(b)
    zs = d.edges(b).parallel("Z")
    top = d.faces(b).normal("+Z").max("Z").first
    topo = d.topology(b)
    ref = d.ref(top)
    where = d.resolve(ref)
    info = d.info()
    reads += 1
print(json.dumps({"start": t_start, "mid": t_mid, "end": time.time(), "reads": reads, "faces": len(fs)}))
'''

COLLECT = r'''
cc.app.wait(1500)
seen = cc.app.post_input([])
states = []
trees = []
for x in seen:
    if x["kind"] == "state":
        st = json.loads(x["text"])
        states.append({"at": x["at"], "t": x.get("t"), "frames": st["camera"]["frames"], "distance": st["camera"]["distance"],
                       "busy": st["script_busy"]["busy"], "blocked": st["script_busy"]["blocked"]})
    elif x["kind"] == "read" and x["widget"] == "browser:tree" and x["text"]:
        tree = json.loads(x["text"])
        rows = {r["key"]: r for r in tree["rows"]}
        trees.append({"at": x["at"], "editing": tree["editing"], "folder": rows.get(fkey), "body": bkey in rows})
st = cc.app.ui_state()
browser = {"trees": trees, "body_shown": cc.app._native.app_visibility(bkey, -1), "timeline": [r[0] for r in d.timeline()],
           "bodies": len(d.bodies), "sketch": st.get("sketch"), "feature": st.get("feature"), "tool": st.get("tool")}
cc.app._native.app_visibility(bkey, 1)
print(json.dumps({"states": states, "stalls": st["stalls"], "script_busy": st["script_busy"], "browser": browser}))
'''

APP_CALLS = r'''
import os
out = {}
p = os.path.join(%r, "script_thread.png")
if os.path.exists(p):
    os.remove(p)
cc.app.screenshot(p)
out["shot"] = os.path.exists(p) and os.path.getsize(p) > 1000
cc.app.view("top")
out["camera_pitch"] = cc.app.ui_state()["camera"]["pitch"]
cc.app.select([{"body": b, "kind": "body", "index": 0}])
out["selected"] = cc.app.selection()
cc.app.select([])
out["cleared"] = cc.app.selection()
x, y = cc.app.project((1, 1, 6))
cc.app.mouse("move", x, y)
out["hover"] = cc.app.hover()
cc.app.mouse("click", x, y)
out["clicked"] = cc.app.selection()
cc.app.key("Escape")
cc.app.wait(50)
out["after_escape"] = cc.app.selection()
out["prompt"] = cc.app.widget_text("prompt:text")
out["designs"] = [x.name for x in cc.app.designs()]
print(json.dumps(out))
''' % SHOTS

UNDO = r'''
n0 = len(d.bodies)
t0 = [r[0] for r in d.timeline()]
with d.transaction("extra"):
    s2 = d.sketch("extra", "XY")
    s2.rect((100, 0), (110, 10))
    d.extrude("Extra", s2, "5 mm")
n1 = len(d.bodies)
label = d._doc.undo_label
d.undo()
n2 = len(d.bodies)
t2 = [r[0] for r in d.timeline()]
d.redo()
n3 = len(d.bodies)
print(json.dumps({"n": [n0, n1, n2, n3], "label": label, "t0": t0, "t2": t2, "t3": [r[0] for r in d.timeline()]}))
'''


def client():
    try:
        c = Client()
        check("the bridge answers", (c.hello or {}).get("op") == "hello", c.hello)
        setup = c.value(SETUP)
        check("the model built", not setup["errors"] and setup["faces"] > 40, setup)
        say("setup", setup)

        heavy = c.value(HEAVY)
        say("heavy", heavy)
        got = c.value(COLLECT)
        stalls = [s for s in got["stalls"]["recent"] if s["n"] > setup["stalls"]]
        longest = max([s["ms"] for s in stalls], default=0)
        say("stalls during the heavy entry:", stalls)
        check("the heavy entry did its work", heavy["reads"] >= 1 and heavy["end"] - heavy["start"] > 4.5, heavy)
        check("the main thread didn't stall while the entry worked", longest < 1000 and
              not any("python entry" in s["in"] for s in stalls), stalls)
        timed = [s for s in got["states"] if s.get("t") is not None]
        during = [s for s in timed if heavy["start"] + 0.2 < s["t"] < heavy["end"]]
        say("states read during the entry:", len(during), "of", len(got["states"]))
        check("the window was read on time while the entry worked (every 200 ms)", len(during) >= 15,
              [(round(s["t"] - heavy["start"], 2), s["frames"]) for s in timed])
        frames = [s["frames"] for s in during]
        check("frames kept coming while it worked", frames and max(frames) - min(frames) >= 5, frames)
        dist = {round(s["distance"], 3) for s in during}
        check("the wheel zoomed the view while it worked", len(dist) >= 3, sorted(dist))
        check("busy while the entry ran", during and all(s["busy"] for s in during), [s["busy"] for s in during])

        br = got["browser"]
        say("browser", br)
        trees = {t["at"]: t for t in br["trees"]}
        check("the browser's eye hid the body while the entry ran", br["body_shown"] is False, br["body_shown"])
        t750, t950, t1250 = trees.get(750), trees.get(950), trees.get(1250)
        check("a browser row selected and collapsed (Left) while it ran",
              t750 and t750["folder"] and t750["folder"]["selected"] and not t750["folder"]["expanded"], t750)
        check("and expanded again (Right)", t950 and t950["folder"] and t950["folder"]["expanded"], t950)
        check("F2, Delete, the right-click menu and a double-click held off: no rename, nothing deleted, nothing opened",
              t1250 and not t1250["editing"] and br["timeline"] == setup["timeline"] and br["bodies"] == 1 and not br["sketch"]
              and not br["feature"] and not br["tool"], (t1250, br))
        by_at = {s["at"]: s for s in got["states"]}
        if 900 in by_at and 1300 in by_at:
            check("those were counted as held off", by_at[1300]["blocked"] - by_at[900]["blocked"] >= 3,
                  (by_at[900]["blocked"], by_at[1300]["blocked"]))

        calls = c.value(APP_CALLS)
        say("app calls", calls)
        check("a screenshot from the entry", calls["shot"])
        check("a view from the entry", abs(calls["camera_pitch"] - 90) < 1, calls["camera_pitch"])
        check("select and selection from the entry", len(calls["selected"]) == 1 and calls["cleared"] == [],
              (calls["selected"], calls["cleared"]))
        check("hover and a click from the entry", (calls["hover"].get("model") or {}).get("kind") in ("face", "edge", "vertex")
              and len(calls["clicked"]) == 1, (calls["hover"], calls["clicked"]))
        check("a key from the entry", calls["after_escape"] == [], calls["after_escape"])
        check("widget_text and designs from the entry", isinstance(calls["prompt"], str) and "script thread" in calls["designs"],
              calls["designs"])

        out, err, last, _ = c.run("a = 1\nb = a / 0\n")
        e = (last or {}).get("error") or {}
        check("an exception reports its type and the entry's line", e.get("type") == "ZeroDivisionError" and
              e.get("frames") and e["frames"][-1][:2] == ["<entry %d>" % c.n, 2], e)
        out, err, last, _ = c.run("x = 1\ncc.app.widget_text('no:such:widget')\n")
        e = (last or {}).get("error") or {}
        check("an error raised on the main thread comes back to the entry", e.get("type") == "RuntimeError" and
              "no widget" in e.get("message", "") and e.get("frames") and e["frames"][0][:2] == ["<entry %d>" % c.n, 2], e)
        out, err, last, _ = c.run("d._doc.apply('feature.delete', json.dumps({'feature': 'no such feature'}))\n")
        e = (last or {}).get("error") or {}
        check("an op's OpError comes back as itself", e.get("type") == "OpError", e)

        undo = c.value(UNDO)
        say("undo", undo)
        check("an op from the entry is undoable", undo["n"][1] == undo["n"][0] + 1 and undo["n"][2] == undo["n"][0] and
              undo["t2"] == undo["t0"] and undo["n"][3] == undo["n"][1] and "Extra" in undo["t3"] and undo["label"] == "extra", undo)

        out, err, last, took = c.run("import time\nt0 = time.time()\nwhile time.time() - t0 < 8:\n    pass\n", interrupt_after=0.7)
        e = (last or {}).get("error") or {}
        check("an interrupt stops a running entry", e.get("type") == "KeyboardInterrupt" and took < 4, (e.get("type"), took))
        after = c.value("print(json.dumps({'ok': True, 'busy': cc.app.ui_state()['script_busy']}))")
        check("the next entry runs after an interrupt", after["ok"], after)

        later = c.value("cc.app.wait(200)\nprint(json.dumps(cc.app.ui_state()['script_busy']))")
        say("busy", later)
    except Exception:
        say(traceback.format_exc())
        checks["ran to the end"] = False
    ok = bool(checks) and all(checks.values())
    say("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}))
    try:
        c.run("cc.app.quit()")
    except Exception:  # noqa: BLE001
        os._exit(0 if ok else 1)


def deadline():
    time.sleep(240)
    say("RESULT " + json.dumps({"checks": len(checks), "failed": ["timed out"], "ok": False}))
    os._exit(1)


threading.Thread(target=client, name="test-client", daemon=True).start()
threading.Thread(target=deadline, name="test-deadline", daemon=True).start()
