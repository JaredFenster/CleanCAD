"""Update on a nested assembly, from the browser: a part inside a sub-assembly changed in its own file (a face's colour, then its
size); the top level shown, the sub-assembly not opened. Update All brings the sub-assembly up to date first (its own file saved,
current wherever it's used), then the top; nothing of the part is built, nothing that didn't change is meshed again, and it takes
a moment. With the sub-assembly open in a tab, it's updated there; with changes of its own there, it's saved only if the user says
so. A click's Update runs off the window's thread (MainWindow::startUpdate): the window answers all the while (its watchdog's beats
keep coming, nothing stalls it 250 ms), a card on the progress board says so, and its Stop ends it with the top unchanged.
cleancad --no-recover --size 1400x900 --python <this>
"""
import json, os, shutil, tempfile, time, traceback

import cleancad as cc

checks = []
failed = []
D = tempfile.mkdtemp(prefix="ccnestupd")


def check(name, ok, detail=""):
    checks.append(name)
    print("CHECK", name, "ok" if ok else "FAILED", ascii(detail) if not ok else "", flush=True)
    if not ok:
        failed.append({"check": name, "detail": str(detail)[:400]})


def states(a):
    return {r["name"]: r["state"] for r in a.references}


def poll():
    cc.app.wait(1400)   # (the browser asks the files once a second)


def settle(limit=60):
    """Until the click's Update (on a worker of its own) is done."""
    t0 = time.time()
    while cc.app.ui_state()["updating"]["running"] and time.time() - t0 < limit:
        cc.app.wait(20)
    return time.time() - t0


def colour(d):
    out = []
    for f in d._definition()["features"]:
        if f["type"] == "external_design":
            for b in f["data"].get("bodies", []):
                out += [x["color"] for x in b.get("faces", [])]
    return out


try:
    p = cc.Design("plate", show=False)
    p.param("w", "60 mm")
    s = p.sketch("s", "XY")
    s.rect_center((0, 0), "w", 40)
    p.extrude("Plate", s, 5)
    _ = p.bodies
    p.save(D + "/plate.ccd")
    b = cc.Design("block", show=False)
    s = b.sketch("s", "XY")
    s.rect((0, 0), (10, 10))
    b.extrude("Block", s, 10)
    _ = b.bodies
    b.save(D + "/block.ccd")
    sub = cc.Design("sub", kind="assembly", show=False)
    sub.insert_design(D + "/plate.ccd", grounded=True)
    sub.insert_design(D + "/block.ccd", transform=(0, 50, 0), grounded=True)
    _ = sub.bodies
    sub.save(D + "/sub.cca")
    top = cc.Design("top", kind="assembly")
    q = top.insert_design(D + "/sub.cca", grounded=True)
    top.insert_design(D + "/block.ccd", transform=(100, 0, 0), grounded=True)
    _ = top.bodies
    top.save(D + "/top.cca")
    cc.app.view("iso"); cc.app.fit()
    poll()
    check("current at first", set(states(top).values()) == {"current"}, top.references)

    # 1. A face's colour in the part, the sub-assembly skipped: the top is out of date through it.
    p.appearance(p.faces(p.bodies[0]["id"]).normal("+Z").first, "#d02020")
    _ = p.bodies
    p.save(D + "/plate.ccd")
    poll()
    check("colour: the sub-assembly out of date", states(top).get("sub") == "out_of_date", top.references)
    check("colour: Update All shown", cc.app.visible_widget("browser:update_all"))
    n, m = cc._native.features_built_ever(), cc._native.meshes_made_ever()
    t0 = time.time()
    started = cc.app.ui_state()["updating"]["started"]
    cc.app.mouse("click", 5, 5, widget="browser:update_all")
    settle()
    _ = top.bodies
    took = time.time() - t0
    check("colour: the click's Update ran off the window's thread", cc.app.ui_state()["updating"]["started"] == started + 1,
          cc.app.ui_state()["updating"])
    check("colour: current", set(states(top).values()) == {"current"}, top.references)
    check("colour: the red face came through", "#d02020" in colour(top), colour(top))
    check("colour: two stored-body features read, nothing of the part built", cc._native.features_built_ever() - n == 2,
          cc._native.features_built_ever() - n)
    check("colour: nothing meshed again", cc._native.meshes_made_ever() - m == 0, cc._native.meshes_made_ever() - m)
    check("colour: under 2 s", took < 2.0, took)
    again = cc.open(D + "/sub.cca", show=False)
    check("colour: the sub-assembly's own file current", set(states(again).values()) == {"current"}, again.references)
    check("colour: Update All gone", not cc.app.visible_widget("browser:update_all"))

    # 2. Its size: only the plate meshed again.
    p.set(w="80 mm")
    _ = p.bodies
    p.save(D + "/plate.ccd")
    poll()
    m = cc._native.meshes_made_ever()
    cc.app.mouse("click", 5, 5, widget="browser:update:" + q)   # (the row's own button: recursive too)
    settle()
    _ = top.bodies
    check("size: current", set(states(top).values()) == {"current"}, top.references)
    check("size: the plate 80 wide", any(abs(x["volume"] - 80 * 40 * 5) < 1 for x in top.bodies), [x["volume"] for x in top.bodies])
    check("size: one body meshed", cc._native.meshes_made_ever() - m == 1, cc._native.meshes_made_ever() - m)

    # 3. The sub-assembly open in a tab with a change of its own: updated there, not saved unless asked.
    tab = cc.open(D + "/sub.cca")   # (shown: a tab)
    tab.rename_occurrence(tab.occurrences[1]["path"], "Block moved")
    cc.app.show(top)
    p.set(w="70 mm")
    _ = p.bodies
    p.save(D + "/plate.ccd")
    before = os.path.getmtime(D + "/sub.cca")
    cc.app.next_answer("leave")
    r = top.update_references()
    lv = {l["name"]: l for l in r["levels"]}
    check("tab: updated in its tab, left unsaved", lv.get("sub", {}).get("tab") and lv["sub"].get("unsaved"), r)
    check("tab: its file not written", os.path.getmtime(D + "/sub.cca") == before)
    check("tab: the tab has the new plate", any(abs(x["volume"] - 70 * 40 * 5) < 1 for x in tab.bodies), [x["volume"] for x in tab.bodies])
    cc.app.next_answer("save")
    p.set(w="65 mm")
    _ = p.bodies
    p.save(D + "/plate.ccd")
    r = top.update_references()
    lv = {l["name"]: l for l in r["levels"]}
    check("tab: saved when asked", lv.get("sub", {}).get("saved") and lv["sub"].get("tab"), r)
    check("tab: the top has it", any(abs(x["volume"] - 65 * 40 * 5) < 1 for x in top.bodies), [x["volume"] for x in top.bodies])
    check("tab: the tab saved", not tab.modified if hasattr(tab, "modified") else True)
    cc.app.close(tab, answer="discard")
    cc.app.show(top)

    # 4. Off the window's thread: every build made slow, the window answers all through the update and nothing stalls it.
    p.set(w="75 mm")
    _ = p.bodies
    p.save(D + "/plate.ccd")
    poll()
    views = ["front", "top", "right", "iso"]
    for v in views:   # (each view drawn once first: software rendering's first frame of one can take 300 ms, update or not)
        cc.app.view(v)
        cc.app.wait(150)
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "1200"   # (the sub-assembly's insert and its rebuild, then the top's)
    st0 = cc.app.ui_state()
    stalls0, beats0 = st0["stalls"]["count"], st0["script_busy"]["beats"]
    t0 = time.time()
    cc.app.mouse("click", 5, 5, widget="browser:update_all")
    clicked = time.time() - t0
    check("slow: the click comes back at once", clicked < 0.5, clicked)
    answers, running, cards = [], [], []
    i = 0
    while cc.app.ui_state()["updating"]["running"] and time.time() - t0 < 60:
        a0 = time.time()
        st = cc.app.ui_state()   # (carried to the window's thread and back)
        answers.append(time.time() - a0)
        running.append(st["updating"]["running"])
        cards += [c["label"] for c in cc.progress()]
        cc.app.view(views[i % 4]); i += 1   # (the view turns while it runs)
        cc.app.wait(100)
    took = time.time() - t0
    os.environ.pop("CLEANCAD_TEST_BUILD_DELAY_MS", None)
    st1 = cc.app.ui_state()
    check("slow: it took a while (the builds slowed)", took > 2.0, took)
    check("slow: the window answered all through it", len(answers) >= 8 and max(answers) < 0.25,
          (len(answers), max(answers) if answers else None))
    check("slow: the view turned meanwhile", i >= 8, i)
    check("slow: a card on the progress board", any(c.startswith("Update top") for c in cards), sorted(set(cards)))
    beats = st1["script_busy"]["beats"] - beats0
    check("slow: the window's thread kept turning", beats >= took / 0.05 * 0.6, (beats, took))
    long = [x for x in st1["stalls"]["recent"] if x["n"] > stalls0 and x["ms"] >= 250]
    check("slow: nothing stalled the window's thread 250 ms", not long, long)
    _ = top.bodies
    check("slow: current", set(states(top).values()) == {"current"}, top.references)
    check("slow: the plate 75 wide", any(abs(x["volume"] - 75 * 40 * 5) < 1 for x in top.bodies), [x["volume"] for x in top.bodies])

    # 5. The board's Stop: the update ends, the top as it was (the files below it brought up to date stay so).
    p.set(w="85 mm")
    _ = p.bodies
    p.save(D + "/plate.ccd")
    poll()
    vols = sorted(round(x["volume"]) for x in top.bodies)
    os.environ["CLEANCAD_TEST_BUILD_DELAY_MS"] = "1500"
    cc.app.mouse("click", 5, 5, widget="browser:update_all")
    card = None
    t0 = time.time()
    while card is None and time.time() - t0 < 10:
        card = next((c for c in cc.progress() if c["label"].startswith("Update top")), None)
        cc.app.wait(20)
    check("stop: its card can be stopped", card is not None and card.get("stoppable"), card)
    if card:
        cc.stop(card["id"])   # (the board's Stop)
    settle()
    os.environ.pop("CLEANCAD_TEST_BUILD_DELAY_MS", None)
    said = cc.app.widget_text("prompt:text")
    check("stop: said", "stopped by hand" in said, said)
    check("stop: the top as it was", sorted(round(x["volume"]) for x in top.bodies) == vols, (vols, [x["volume"] for x in top.bodies]))
    poll()
    check("stop: still out of date", states(top).get("sub") == "out_of_date", top.references)
    cc.app.mouse("click", 5, 5, widget="browser:update_all")
    settle()
    _ = top.bodies
    check("stop: then Update brings it", any(abs(x["volume"] - 85 * 40 * 5) < 1 for x in top.bodies), [x["volume"] for x in top.bodies])
except Exception:
    failed.append({"check": "script", "detail": traceback.format_exc()})
    traceback.print_exc()
shutil.rmtree(D, ignore_errors=True)
print("RESULT", json.dumps({"checks": len(checks), "failed": failed, "ok": not failed}))
cc.app.quit()
