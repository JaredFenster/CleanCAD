# Inspect > Section Analysis, Zonal (SolidWorks' Section Method), driven as a user would: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/zonal_section_ui.py
# Prints RESULT {..., "ok": ...}; pictures go in CLEANCAD_SHOTS when it's set (light and dark).
import json
import os
import traceback

import cleancad as cc

checks = {}
SHOTS = os.environ.get("CLEANCAD_SHOTS")
TMP = os.environ.get("TEMP", "/tmp")


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def shot(name):
    if SHOTS:
        cc.app.wait(80)
        cc.app.screenshot(os.path.join(SHOTS, name), -1)


def view_png(path):
    cc.app.wait(50)
    cc.app.screenshot(path)
    with open(path, "rb") as f:
        return f.read()


def pixel(path, xy):
    w, h = cc.app.view_size()
    return cc.app.image_pixel(path, xy[0] / w, xy[1] / h)


def tool():
    return cc.app.ui_state().get("view_tool") or {}


def orange(rgb):
    r, g, b = rgb
    return r - b > 60 and r > g


def run():
    tmp = os.path.join(TMP, "cc_zonal_view.png")
    # A 40 x 20 x 10 plate centred on the origin in X and Y.
    d = cc.Design("zonal")
    s = d.sketch("base", "XY")
    s.rect((-20, -10), (20, 10))
    d.extrude("plate", s, "10 mm")
    d.errors
    cc.app.hide("sketches")
    cc.app.view("iso")
    cc.app.wait(80)
    whole = view_png(tmp)

    # ---- the document's side: a quarter out, its caps
    sid = d.section("Z", ["YZ", "XZ"], zones=["++"])
    d.errors
    cc.app.wait(80)
    check("listed as zonal", d.sections[0]["method"] == "zonal" and d.sections[0]["removed"] == ["++"], d.sections)
    cut = view_png(tmp)
    check("the view is cut", cut != whole)
    # Seen from the top, the quarter past both planes (x > 0; XZ's normal is -Y, so y < 0) is gone, the rest still there.
    cc.app.view("top")
    cc.app.wait(60)
    gone = cc.app.project((10, -5, 10))
    kept = cc.app.project((-10, 5, 10))
    p_gone, p_kept = cc.app.pick(*gone), cc.app.pick(*kept)
    check("the removed zone picks nothing", p_gone is None, p_gone)
    check("a kept zone picks its face", p_kept is not None and abs(p_kept["point"][2] - 10) < 0.5, p_kept)
    # From the front (-Y), the cap on y = 0 over x > 0 shows where the quarter was: the cut's colour.
    cc.app.view("front")
    cc.app.wait(60)
    view_png(tmp)
    cap_px = cc.app.project((10, 0, 5))
    body_px = cc.app.project((-10, -10, 5))
    cap_rgb, body_rgb = pixel(tmp, cap_px), pixel(tmp, body_px)
    check("a cap on the plane where it bounds the removed zone", orange(cap_rgb) and not orange(body_rgb), (cap_rgb, body_rgb))
    # And from the right (+X), the cap on x = 0 over y < 0.
    cc.app.view("right")
    cc.app.wait(60)
    view_png(tmp)
    cap2 = pixel(tmp, cc.app.project((0, -5, 5)))
    side = pixel(tmp, cc.app.project((20, 5, 5)))
    check("and on the other plane", orange(cap2) and not orange(side), (cap2, side))
    cc.app.view("iso")
    cc.app.wait(60)
    shot("zonal_doc.png")
    zones = d.section_zones(sid)
    left = sum(z["volume"] for z in zones if not z["removed"])
    check("three quarters left", abs(left - 6000) < 1e-3, left)
    d.delete_section(sid)
    d.errors
    cc.app.wait(50)
    check("deleted: whole again", view_png(tmp) == whole)

    # ---- the dialog: XZ and YZ selected first, Zonal chosen: they're its planes
    cc.app.select([{"kind": "reference", "id": "origin:YZ"}, {"kind": "reference", "id": "origin:XZ"}])
    cc.app.command("section_analysis")
    cc.app.wait(40)
    check("opens", cc.app.visible_widget("section:panel"))
    check("planar to begin with", tool().get("method") == "planar" and not cc.app.visible_widget("section:zones"), tool())
    cc.app.set_widget("section:method", "Zonal")
    cc.app.wait(60)
    t = tool()
    check("zonal: the selected planes", t.get("method") == "zonal" and [p["plane"] for p in t["planes"]] == ["YZ", "XZ"], t)
    check("four zones, the one past both normals out", len(t["zones"]) == 4 and t["removed"] == ["++"], t.get("zones"))
    check("each with a callout on screen", all(z["px"] is not None for z in t["zones"]), t.get("zones"))
    check("the note says so", "4 zones, 1 sectioned" in cc.app.widget_text("section:zones"), cc.app.widget_text("section:zones"))
    shot("zonal_dialog.png")

    # A click on the "--" zone's callout sections it too; again, keeps it.
    before = view_png(tmp)
    z = next(z for z in t["zones"] if z["signs"] == "--")
    cc.app.mouse("move", *z["px"])
    cc.app.wait(20)
    check("the callout under the mouse is lit", next(x for x in tool()["zones"] if x["signs"] == "--")["hot"], tool()["zones"])
    cc.app.mouse("click", *z["px"])
    cc.app.wait(60)
    t = tool()
    check("a click sections the zone", sorted(t["removed"]) == ["++", "--"], t["removed"])
    check("previewed at once", view_png(tmp) != before)
    shot("zonal_two_out.png")
    z = next(z for z in t["zones"] if z["signs"] == "--")
    cc.app.mouse("click", *z["px"])
    cc.app.wait(60)
    check("again keeps it", tool()["removed"] == ["++"], tool()["removed"])

    # A third plane picked in the view (the plate's top face), then clicked again: out.
    cc.app.view("top")
    cc.app.wait(40)
    x, y = cc.app.project((-15, -5, 10))
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(40)
    t = tool()
    check("a face picked is another plane", len(t["planes"]) == 3 and isinstance(t["planes"][2]["plane"], dict), t["planes"])
    check("three planes: zones again from the default", t["removed"] == ["+++"], t["removed"])
    cc.app.mouse("move", x + 1, y)
    cc.app.mouse("click", x + 1, y)
    cc.app.wait(40)
    t = tool()
    check("clicked again it comes out", len(t["planes"]) == 2, t["planes"])
    cc.app.view("iso")
    cc.app.wait(60)
    # The "--" zone out again (the plane changes reset it), then the first plane moved 5 mm.
    t = tool()
    z = next(z for z in t["zones"] if z["signs"] == "--")
    cc.app.mouse("click", *z["px"])
    cc.app.wait(40)
    check("offset plane choice", cc.app.visible_widget("section:offset_plane"))
    cc.app.set_widget("section:offset_plane", "1  YZ")
    cc.app.wait(20)
    cc.app.set_widget("section:distance", "5 mm")
    cc.app.wait(60)
    t = tool()
    check("the distance moves that plane", [p["offset"] for p in t["planes"]] == [5, 0], t["planes"])
    vols = {z["signs"]: round(z["volume"], 3) for z in t["zones"]}
    check("the zones follow it", vols.get("++") == 1500 and vols.get("--") == 2500, vols)   # x past 5 / short of it
    arrow = cc.app.arrow("section:panel")
    check("its arrow shows", arrow is not None, arrow)
    shot("zonal_offset.png")

    # OK: kept, as set.
    cc.app.key("Return", widget="section:panel")
    cc.app.wait(60)
    d.errors
    check("OK keeps it", len(d.sections) == 1 and not cc.app.visible_widget("section:panel"), d.sections)
    s0 = d.sections[0] if d.sections else {}
    check("as set", s0.get("method") == "zonal" and sorted(s0.get("removed", [])) == ["++", "--"]
          and [p["offset"] for p in s0.get("planes", [])] == [5, 0], s0)
    kept_view = view_png(tmp)
    check("the view stays cut", kept_view != whole)
    check("the browser has it", cc.app.visible("analysis:" + s0.get("id", "")))

    # Edited again from the browser: it comes back the same.
    cc.app.context_menu("browser:tree", row="analysis:" + s0["id"], entry="Edit Section Analysis")
    cc.app.wait(60)
    t = tool()
    check("edit opens zonal", t.get("method") == "zonal" and t.get("editing") == s0["id"], t)
    check("with its planes and zones", [p["offset"] for p in t["planes"]] == [5, 0] and sorted(t["removed"]) == ["++", "--"], t)
    check("its distance the current plane's", cc.app.widget_text("section:distance").startswith("0"), cc.app.widget_text("section:distance"))
    # Untouched, OK: the same.
    cc.app.key("Return", widget="section:panel")
    cc.app.wait(60)
    d.errors
    check("OK untouched: the same", d.sections == [s0], (d.sections, s0))
    d.undo()
    d.errors
    check("one undo step for the edit at most", len(d.sections) == 1)
    path = os.path.join(TMP, "cc_zonal.ccd")
    d.save(path)
    e = cc.open(path)
    check("saved", e.sections[0].get("method") == "zonal" and sorted(e.sections[0]["removed"]) == ["++", "--"], e.sections)
    cc.app.show(d)
    cc.app.wait(60)

    # Light and dark, for the eye.
    if SHOTS:
        cc.app.context_menu("browser:tree", row="analysis:" + s0["id"], entry="Edit Section Analysis")
        cc.app.wait(60)
        mode = cc.app.theme()
        for m in ("light", "dark"):
            cc.app.theme(m)
            cc.app.wait(120)
            shot("zonal_%s.png" % m)
        cc.app.theme(mode)
        cc.app.key("Escape", widget="section:panel")
        cc.app.wait(40)


try:
    run()
except Exception:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()
