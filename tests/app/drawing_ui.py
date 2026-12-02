"""The drawing workspace, as the user reaches it. cleancad --no-recover --size 1400x900 --python <this>"""
import json
import os
import tempfile
import traceback

import cleancad as cc

import faulthandler
faulthandler.dump_traceback_later(100, exit=True)

results = []
SHOTS = os.environ.get("CLEANCAD_SHOTS", tempfile.gettempdir())
OUT = tempfile.mkdtemp()


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    if not ok:
        print("FAILED", name, detail, flush=True)


def state(settle=True):
    """What the canvas reports, once it has finished working the sheet out."""
    for _ in range(100):
        s = json.loads(cc.app.widget_text("drawing:canvas"))
        if not settle or not s.get("busy"):
            return s
        cc.app.wait(50)
    return s


def click_at(x, y, modifiers=""):
    """A click at a sheet point."""
    s = state()
    cx, cy = s["ox"] + s["k"] * x, s["oy"] - s["k"] * y
    cc.app.mouse("move", cx, cy, widget="drawing:canvas")
    cc.app.mouse("click", cx, cy, widget="drawing:canvas", modifiers=modifiers)
    cc.app.wait(60)
    return state()


def press_button(name):
    cc.app.mouse("click", 5, 5, widget=name)
    cc.app.wait(100)


def view_of(s, vid):
    return [v for v in s["views"] if v["id"] == vid][0]


def main():
    d = cc.Design("Bracket")
    d.param("w", "100 mm")
    sk = d.sketch("sk", "XY")
    sk.rect_center((0, 0), "w", "60 mm")
    sk.circle((0, 0), d="20 mm")
    d.extrude("E", sk, 20)
    d.chamfer("C", d.edges().parallel("Z").max("X").min("Y"), "10 mm")   # (a slanted edge, for an angle)
    cc.app.wait(300)
    check("a design", not d.errors, d.errors)

    # Open it from the ribbon: a sheet appears, the 3D view gives way.
    cc.app.command("drawing")
    cc.app.wait(200)
    check("the panel opens", cc.app.visible_widget("drawing:panel"))
    check("a sheet is made", len(d.drawings) == 1, d.drawings)
    dr = d.drawings[0]
    s = state()
    check("it's fitted", s["k"] > 0.5, s["k"])

    # A base view: top, by the tool.
    cc.app.command("base_view")
    cc.app.set_widget("drawing:direction", "Top")
    s = click_at(110, 200)
    check("base view placed", len(s["views"]) == 1, s)
    top = s["views"][0]["id"]
    v = view_of(s, top)
    check("where it was clicked", abs(v["at"][0] - 110) < 1 and abs(v["at"][1] - 200) < 1, v["at"])
    check("seen from the top", v["v"] == [0.0, 0.0, 1.0], v["v"])
    check("the tool ends", s["tool"] == 0)
    check("it's selected", s["selected"] == top, s["selected"])

    # A projected view, from the selection, to its right; then another below.
    cc.app.command("projected_view")
    s = click_at(280, 205)
    check("projected", len(s["views"]) == 2, s["views"])
    right = [x["id"] for x in s["views"] if x["id"] != top][0]
    check("in line with its parent", abs(view_of(s, right)["at"][1] - 200) < 1e-6, view_of(s, right)["at"])
    s = click_at(110, 90)
    check("and again, the tool stays", len(s["views"]) == 3)
    below = [x["id"] for x in s["views"] if x["id"] not in (top, right)][0]
    check("below it", abs(view_of(s, below)["at"][0] - 110) < 1e-6)
    cc.app.key("Escape", widget="drawing:panel")
    check("Escape ends the tool", state()["tool"] == 0)

    # A section through the middle of the top view. Selected first, so straight to the line.
    s = click_at(110, 200)
    check("a click selects", s["selected"] == top, s["selected"])
    cc.app.command("section_view")
    click_at(40, 201)
    s = click_at(180, 199)
    check("a section is added", len(s["views"]) == 4, s["views"])
    sec = [x["id"] for x in dr.data["views"] if x["type"] == "section"][0]
    line = [x for x in dr.data["views"] if x["id"] == sec][0]["line"]
    check("the line was squared up", abs(line[0][1] - line[1][1]) < 1e-9, line)
    u = [x for x in dr.data["views"] if x["id"] == sec][0]
    check("labelled", u["label"] == "A")
    s = state()
    check("no warnings", not s["warnings"], s["warnings"])

    # Drag a view: it moves, once, as one undo step.
    was = view_of(s, sec)["at"]
    k = s["k"]
    cx, cy = s["ox"] + k * was[0], s["oy"] - k * was[1]
    cc.app.mouse("press", cx, cy, widget="drawing:canvas")
    cc.app.mouse("move", cx + 60, cy + 30, widget="drawing:canvas", button="left")
    cc.app.mouse("release", cx + 60, cy + 30, widget="drawing:canvas")
    cc.app.wait(100)
    s = state()
    now = view_of(s, sec)["at"]
    check("dragged", abs(now[0] - was[0] - 60 / k) < 0.1 and abs(now[1] - was[1] + 30 / k) < 0.1, (was, now))
    d.undo()
    cc.app.wait(150)
    s = state()
    check("undo puts it back", abs(view_of(s, sec)["at"][0] - was[0]) < 1e-3, view_of(s, sec)["at"])

    # Dimensions: an edge and where it stands; a circle; two corners.
    def uv_to_sheet(vid, u, v):
        w = view_of(state(), vid)
        return w["at"][0] + (u - w["center"][0]) * w["scale"], w["at"][1] + (v - w["center"][1]) * w["scale"]

    cc.app.command("smart_dimension")
    x, y = uv_to_sheet(top, 0, 30)
    click_at(x, y)
    s = click_at(x, y + 12)
    rows = s["dimensions"]
    check("an edge's length", len(rows) == 1 and abs(rows[0]["value"] - 100) < 1e-3, rows)
    check("the tool stays for another", s["tool"] != 0)
    x, y = uv_to_sheet(top, 10, 0)
    click_at(x, y)
    px, py = uv_to_sheet(top, 25, 25)
    s = click_at(px, py)
    rows = s["dimensions"]
    check("a circle's diameter", len(rows) == 2 and abs(rows[1]["value"] - 20) < 1e-3 and rows[1]["text"].endswith("20"), rows)
    x0, y0 = uv_to_sheet(top, -50, -30)
    x1, y1 = uv_to_sheet(top, 50, 30)
    click_at(x0, y0)
    click_at(x1, y1)
    s = click_at(x1 + 15, (y0 + y1) / 2)
    rows = s["dimensions"]
    check("two corners, placed beside: across", len(rows) == 3 and abs(rows[2]["value"] - 60) < 1e-3, rows)
    # Two edges at an angle: the angle, on the side clicked.
    click_at(*uv_to_sheet(top, 0, -30))
    click_at(*uv_to_sheet(top, 45, -25))
    s = click_at(*uv_to_sheet(top, 45, -15))
    rows = s["dimensions"]
    check("two lines: their angle", len(rows) == 4 and rows[3].get("type") == "angle" and abs(rows[3]["value"] - 45) < 1e-6, rows[3:])
    cc.app.key("Escape", widget="drawing:panel")
    d.undo()
    cc.app.wait(150)
    cc.app.command("smart_dimension")
    # A click on nothing, first: said, not done.
    click_at(10, 280)
    check("nothing there is said", "Nothing" in cc.app.widget_text("drawing:message"), cc.app.widget_text("drawing:message"))
    cc.app.key("Escape", widget="drawing:panel")
    # They follow the model.
    d.set(w="140 mm")
    cc.app.wait(200)
    rows = state()["dimensions"]
    check("the dimension follows the model", abs(rows[0]["value"] - 140) < 1e-3, rows)
    d.undo()
    cc.app.wait(200)

    # Overall dimensions, on what's selected.
    click_at(*uv_to_sheet(below, 0, 0))
    cc.app.command("overall_dimensions")
    rows = state()["dimensions"]
    check("overall: two more", len(rows) == 5, rows)

    # A detail.
    cc.app.command("detail_view")
    x, y = uv_to_sheet(top, 50, 30)
    click_at(x, y)
    s = click_at(x + 12, y)
    det = [x for x in dr.data["views"] if x["type"] == "detail"]
    check("a detail", len(det) == 1 and abs(det[0]["radius"] - 12 / view_of(s, top)["scale"]) < 0.1, det)

    # A note.
    cc.app.command("note")
    click_at(30, 40)
    check("no text is said", "Type" in cc.app.widget_text("drawing:message"))
    cc.app.set_widget("drawing:note_text", "BREAK ALL EDGES")
    click_at(30, 40)
    check("a note", dr.data["notes"][0]["text"] == "BREAK ALL EDGES", dr.data.get("notes"))

    # A balloon: a part, then where it goes; numbered as the parts list has it.
    cc.app.command("balloon")
    click_at(*uv_to_sheet(top, 0, 30))
    click_at(300, 250)
    balloons = dr.data.get("balloons", [])
    check("a balloon", len(balloons) == 1 and "text" not in balloons[0], balloons)
    at = balloons[0]["at"] if balloons else [0, 0]
    inside = [x["text"] for x in dr.geometry()["texts"] if abs(x["at"][0] - at[0]) < 3 and abs(x["at"][1] - at[1]) < 3]
    check("numbered from the parts list", inside == ["1"], inside)
    check("the tool stays for the next part", state()["tool"] != 0)
    cc.app.key("Escape", widget="drawing:panel")

    # The bill of materials goes on and off.
    cc.app.command("bill_of_materials")
    check("the table is on", "bom" in dr.data)
    state()
    cc.app.command("bill_of_materials")
    check("and off", "bom" not in dr.data)

    # The title block and the sheet's settings.
    cc.app.command("title_block")
    cc.app.set_widget("drawing:title:number", "B-100")
    cc.app.key("Return", widget="drawing:title:number")
    cc.app.wait(100)
    check("a title field", dr.data.get("title", {}).get("number") == "B-100", dr.data.get("title"))
    cc.app.command("sheet_settings")
    cc.app.set_widget("drawing:size", "A2")
    cc.app.wait(100)
    check("the size", dr.data["size"] == "A2", dr.data["size"])
    check("the sheet is that big", state()["views"] is not None and dr.geometry()["width"] == 594)
    cc.app.set_widget("drawing:sheet_scale", "1:2")
    cc.app.key("Return", widget="drawing:sheet_scale")
    cc.app.wait(100)
    check("the scale, as a ratio", dr.data.get("scale") == 0.5, dr.data.get("scale"))
    cc.app.set_widget("drawing:sheet_scale", "nonsense")
    cc.app.key("Return", widget="drawing:sheet_scale")
    check("a bad scale is said", "scale" in cc.app.widget_text("drawing:message"), cc.app.widget_text("drawing:message"))
    cc.app.set_widget("drawing:sheet_scale", "")
    cc.app.key("Return", widget="drawing:sheet_scale")
    cc.app.set_widget("drawing:size", "A3")
    cc.app.wait(100)
    cc.app.key("Escape", widget="drawing:panel")
    state()
    cc.app.wait(100)
    cc.app.screenshot(os.path.join(SHOTS, "drawing_window.png"), -1)

    # Export, each way.
    for ext in ("pdf", "dxf", "svg"):
        path = os.path.join(OUT, "sheet." + ext)
        cc.app.next_file(path)
        cc.app.command("export_" + ext)
        check("exports " + ext, os.path.exists(path) and os.path.getsize(path) > 500, path)

    # Delete a view with the key: its children go.
    click_at(*uv_to_sheet(top, 0, 0))
    before = len(dr.data["views"])
    cc.app.key("Delete", widget="drawing:panel")
    cc.app.wait(100)
    check("Delete takes it and what hangs off it", len(dr.data["views"]) < before - 1, dr.data["views"])
    d.undo()
    cc.app.wait(150)
    check("undo brings them back", len(dr.data["views"]) == before)

    # Sheets.
    press_button("drawing:add_sheet")
    check("another sheet", len(d.drawings) == 2)
    check("it's the one shown", state()["sheet"] == d.drawings[1].id, state()["sheet"])
    press_button("drawing:delete_sheet")
    check("deleted", len(d.drawings) == 1)
    check("back to the first", state()["sheet"] == d.drawings[0].id)

    # Closing: the 3D view is back.
    cc.app.command("close_drawing")
    cc.app.wait(150)
    check("closes", not cc.app.visible_widget("drawing:panel"))
    x = cc.app.project((0, 0, 20))
    check("the view's there", x is not None)
    # Opening again: as left.
    cc.app.command("drawing")
    cc.app.wait(150)
    check("opens again as it was", cc.app.visible_widget("drawing:panel") and len(state()["views"]) == before, state()["views"])
    cc.app.command("close_drawing")


try:
    main()
except Exception:
    traceback.print_exc()
    check("ran through", False, traceback.format_exc()[-500:])
ok = all(r[1] for r in results)
print("RESULT", json.dumps({"passed": sum(1 for r in results if r[1]), "total": len(results), "ok": ok}), flush=True)
cc.app.quit()
