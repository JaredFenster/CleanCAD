"""Sketch cues, snap relationships, implicit references and face contours."""
import json
import math
import os
import traceback
from pathlib import Path
import cleancad as cc

checks = {}
shots = Path(os.environ['CLEANCAD_SHOTS'])


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, bool(ok), "" if ok else detail, flush=True)


def hover(x, y, z=0, click=False):
    u, v = cc.app.project((x, y, z))
    cc.app.mouse("move", u, v)
    cc.app.wait(65)
    st = cc.app.ui_state().get("sketch_editor") or {}
    if click:
        cc.app.mouse("click", u, v)
        cc.app.wait(230)
    return st


def shot(name):
    path = shots/(name+".png")
    cc.app.screenshot(str(path))
    return path


def rel(s, kind):
    return [c["refs"] for c in s._data().get("constraints", []) if c["type"] == kind]


def top(s):
    cc.app.view("top")
    cc.app.fit()
    cc.app.edit_sketch(s)
    cc.app.wait(550)


try:
    cc.app.projection("orthographic")
    d = cc.Design("Line connections")
    s = d.sketch("Guides", "XY")
    a = s.line((-40, -25), (0, -5))
    b = s.line((-40, 0), (0, 20))
    c = s.circle((23, 2), r=9)
    for dim in s.dimensions:
        s.delete(dim["id"])
    top(s)
    cc.app.sketch_tool("line")
    for x, y in [(32,2), (14,2), (23,11), (23,-7)]:
        snap = hover(x,y)["snap"]
        check("quadrant "+str((x,y)), snap["label"] == "Quadrant", snap)
    shot("quadrants")
    hover(23, 11, click=True)
    hover(39, 17, click=True)
    check("quadrant follows center", rel(s,"vertical") and any(str(c) in r for r in rel(s,"coincident")),s._data())
    cc.app.key("Escape")
    cc.app.sketch_tool("line")
    hover(-6,-8,click=True)
    st = hover(-10,0)
    check("both dashed guides", st["guides"] >= 2, st.get("guides"))
    check("perpendicular snap", st["snap"]["infer"] == "perpendicular", st["snap"])
    path = shot("guides")
    px = cc.app.image_pixel(str(path), 0.5, 0.001)
    check("green sketch border", px[1] > px[0]+45 and px[1] > px[2]+20, px)
    hover(-16,12,click=True)
    refs = rel(s,"coincident")
    check("line starts and ends attached",all(any(str(curve) in r for r in refs) for curve in (a,b)),refs)
    check("direction remains constrained",bool(rel(s,"perpendicular")),s._data())
    cc.app.key("Escape")
    cc.app.sketch_tool("circle")
    hover(-32,-21,click=True)
    hover(-32,-16,click=True)
    center = [c["center"] for c in s.curves if c["type"] == "circle"][-1]
    check("center attached to line",any(str(a) in r and center in r for r in rel(s,"coincident")),rel(s,"coincident"))
    cc.app.key("Escape")
    cc.app.finish_sketch()
    cc.app.wait(400)
    path = shot("finished")
    px = cc.app.image_pixel(str(path), 0.5, 0.001)
    check("no border outside sketch",px[1] < px[0]+45,px)

    d = cc.Design("Buried sketch")
    s = d.sketch("Shaft", "XZ")
    s.rect((0,-15),(15,15))
    d.revolve("Revolved",s,"Z")
    s.rect((9,-3),(12,3))
    cc.app.view("front")
    cc.app.fit()
    cc.app.show("sketch:" + d._feature("Shaft")["id"])
    cc.app.wait(400)
    cc.app.command("revolve")
    cc.app.wait(350)
    hover(10.4,0,0,True)
    cc.app.wait(250)
    shot("internal")
    selected = cc.app.widget_text("command:profiles")
    check("buried revolve profile picked","1 selected" in selected,selected)
    cc.app.key("Escape")
    cc.app.wait(350)

    d = cc.Design("Support face")
    d.param("width","60 mm")
    d.box("Block","width",40,10)
    s = d.sketch("On face",d.faces().normal("+Z").max("Z").first)
    top(s)
    cc.app.sketch_tool("line")
    st = hover(30, 6, 10, True)
    check("four support edges",st.get("support_edges")==4,(st.get("support_edges"),s._data().get("plane")))
    check("body edge",st["snap"]["label"]=="Edge",st["snap"])
    st = hover(0,20,10,True)
    check("body midpoint",st["snap"]["label"]=="Mid",st["snap"])
    check("stored edge relations",rel(s,"midpoint") and rel(s,"coincident") and len(s.curves)==1,s._data())
    cc.app.key("Escape")
    cc.app.finish_sketch()
    cc.app.wait(350)

    start = s.curves[0]["p0"]
    d.set(width="72 mm")
    check("linked edge snap follows resize",abs(s.points[start][0]-36)<1e-5,s.points)
    d = cc.Design("Face contours")
    d.box("Block",60,40,10)
    s = d.sketch("Circle",d.faces().normal("+Z").max("Z").first)
    s.circle((0,0), r=8)
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(400)
    cc.app.command("extrude")
    cc.app.wait(550)
    hover(18,6,10,True)
    cc.app.wait(450)
    cc.app.set_widget("command:value_box","5")
    cc.app.wait(750)
    shot("outside")
    cc.app.key("Return")
    cc.app.wait(800)
    data = json.loads(d._doc.definition_json())["features"][-1]["data"]
    check("outside region",bool(data["profiles"].get("outside")),data)
    want = 24000 + (2400 - math.pi*64)*5
    check("annular boss volume",abs(d.volume()-want)<1e-4,(d.volume(),want))
    d.undo()
    cc.app.wait(360)
    d.redo()
    cc.app.wait(360)
    check("redo keeps inner opening",abs(d.volume()-want)<1e-4,d.volume())
    path = str(shots/"outside.ccd")
    d.save(path)
    reopened = cc.open(path, show=False)
    check("reopen retains contour",abs(reopened.volume()-want)<1e-4,reopened.volume())
    # Reflection produces a left-handed surface frame. The arrow and the
    # actual extrusion of the upper face must still both point outwards.
    d = cc.Design("Mirrored arrow")
    d.box("Plate", 40, 30, 10)
    d.mirror("Reflected", "YZ", bodies=[d.bodies[0]["id"]], op="replace")
    cc.app.view("home")
    cc.app.fit()
    cc.app.wait(380)
    hover(8,5,10,True)
    cc.app.command("extrude")
    cc.app.wait(600)
    st = cc.app.ui_state()["feature_dialog"]
    check("mirror arrow points out",st.get("frame") and st["frame"][5] > .99,st.get("frame"))
    cc.app.set_widget("command:value_box","5")
    cc.app.wait(500)
    cc.app.key("Return")
    cc.app.wait(700)
    check("mirror extrudes where arrow points",abs(d.volume()-18000)<1e-4 and
          d.inside(d.bodies[0]["id"],(0,0,14)),d.volume())

    # A U section lying on its side. The tool meets two 8 mm walls
    # separated by 14 mm of air in the same solid.
    d = cc.Design("Through both walls")
    d.box("Bottom",40,30,8)
    d.box("Web",4,30,30,center=(-18,0),op="join")
    upper = d.plane("Upper",base="XY",offset=22)
    d.box("Upper wall",40,30,8,plane=upper,op="join")
    s = d.sketch("Cutter", d.faces().normal("+Z").max("Z").first)
    s.rect((-6,-5),(6,5))
    cc.app.hide("sketches")
    cc.app.hide("plane:"+d._feature("Upper")["id"])
    cc.app.view("front")
    cc.app.fit()
    cc.app.wait(400)
    before = d.volume()
    check("one body with an air gap",len(d.bodies)==1 and abs(before-20880)<1e-4,(len(d.bodies),before))
    baseline = shot("gap-before")
    u,v = cc.app.project((4,0,15))
    width,height = cc.app.view_size()
    def sample(path):
        return cc.app.image_pixel(str(path),u/width,v/height)
    cc.app.command("extrude")
    cc.app.wait(300)
    cc.app.set_widget("command:value_box","-35")
    cc.app.wait(550)
    cc.app.set_widget("command:operation","Cut")
    cc.app.wait(800)
    st = cc.app.ui_state()["feature_dialog"]
    check("downward arrow and cut",st["frame"][5]*st["distance"]<0 and st["values"]["op"]=="cut",st["values"])
    cc.app.mouse("move",3,3)
    preview = shot("gap-cut")
    check("no cutter drawn in air",max(abs(a-b) for a,b in zip(sample(preview),sample(baseline)))<4,
          (sample(preview),sample(baseline)))
    cc.app.key("Return")
    cc.app.wait(850)
    check("only the two walls removed",len(d.bodies)==1 and abs(d.volume()-(before-12*10*16))<1e-4,d.volume())
    samples = d.inside(d.bodies[0]["id"],[(0,0,4),(0,0,15),(0,0,26),(10,0,4),(10,0,26)])
    check("gap stays empty and both surrounding walls remain",list(samples)==[False,False,False,True,True],samples)
except Exception:
    check("script",False,traceback.format_exc())
print("RESULT",json.dumps({"checks":checks,"ok":all(checks.values())}))
cc.app.quit()
