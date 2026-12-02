"""Drawings: sheets of views that follow the model, and what they go out as."""
import os
import struct
import zlib

import pytest

import cleancad as cc


def bracket():
    d = cc.Design("bracket", show=False)
    d.param("w", "100 mm")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), "w", "60 mm")
    s.circle((0, 0), d="20 mm")
    d.extrude("E", s, 20)
    assert not d.errors, d.errors
    return d


def view_size(dr, view):
    u0, v0, u1, v1 = dr.bounds(view)
    return u1 - u0, v1 - v0


def test_a_sheet_starts_with_a_frame_and_a_title_block():
    d = bracket()
    dr = d.drawing("Sheet1", size="A3")
    assert dr.name == "Sheet1" and len(d.drawings) == 1
    g = dr.geometry()
    assert (g["width"], g["height"]) == (420, 297)
    texts = [t["text"] for t in g["texts"]]
    assert "bracket" in texts and "SCALE" in texts
    assert g["strokes"], "a frame"
    assert d.drawing("Sheet1").id == dr.id, "the same name is the same sheet"
    assert not g["warnings"]


def test_sizes_and_refusals():
    d = bracket()
    assert d.drawing("a4", size="A4").geometry()["width"] == 297
    assert d.drawing("p", size="A4", orientation="portrait").geometry()["height"] == 297
    assert d.drawing("own", size=(500, 100)).geometry()["width"] == 500
    with pytest.raises(cc.OpError):
        d.drawing("bad", size="A9")
    with pytest.raises(cc.OpError):
        d.drawing("bad", scale=-1)
    with pytest.raises(cc.OpError):
        d.drawing("bad", projection="second")


def test_orthographic_views_are_the_right_size():
    d = bracket()
    dr = d.drawing("S")
    top = dr.view("top")
    front = dr.view("front", at=(100, 100))
    right = dr.view("right", at=(300, 100))
    assert view_size(dr, top) == pytest.approx((100, 60), abs=1e-3)
    assert view_size(dr, front) == pytest.approx((100, 20), abs=1e-3)
    assert view_size(dr, right) == pytest.approx((60, 20), abs=1e-3)


def test_hidden_lines_are_hidden_lines():
    d = bracket()
    dr = d.drawing("S")
    front = dr.view("front")
    g = dr.geometry()
    layers = [s["layer"] for s in g["strokes"]]
    assert 1 in layers, "the hole, dashed"
    u0, v0, u1, v1 = dr.bounds(front)
    # The hole shows as two dashed lines 20 apart. (Sheet to view: through the view's frame.)
    view = g["views"][0]
    xs = set()
    for s in g["strokes"]:
        if s["layer"] == 1:
            for x, y in s["points"]:
                xs.add(round(view["center"][0] + (x - view["at"][0]) / view["scale"], 2))
    assert xs == {-10.0, 10.0}, xs
    # Off, on request.
    plain = d.drawing("T")
    plain.view("front", hidden=False)
    assert 1 not in [s["layer"] for s in plain.geometry()["strokes"]]
    # An iso view has none by default.
    iso = d.drawing("U")
    iso.view("iso")
    assert 1 not in [s["layer"] for s in iso.geometry()["strokes"]]


def test_projected_views_stay_in_line_and_project_correctly():
    d = bracket()
    dr = d.drawing("S", scale=1)
    front = dr.view("front", at=(120, 200))
    right = dr.projected(front, "right")
    top = dr.projected(front, "top")
    g = {v["id"]: v for v in dr.geometry()["views"]}
    assert g[right]["at"][1] == pytest.approx(200), "in line with its parent"
    assert g[top]["at"][0] == pytest.approx(120)
    assert g[right]["at"][0] > 120 + 50
    assert g[top]["at"][1] > 200
    assert view_size(dr, right) == pytest.approx((60, 20), abs=1e-3)
    assert view_size(dr, top) == pytest.approx((100, 60), abs=1e-3)
    # Third angle: the view on the right is seen from the right. (In this view, +u is +Y.)
    assert g[right]["v"] == pytest.approx([1, 0, 0], abs=1e-9)
    assert g[right]["r"] == pytest.approx([0, 1, 0], abs=1e-9)
    assert g[top]["v"] == pytest.approx([0, 0, 1], abs=1e-9)
    assert g[top]["u"] == pytest.approx([0, 1, 0], abs=1e-9)
    # Moved: only along its line.
    dr.move_view(right, (350, 50))
    moved = {v["id"]: v for v in dr.geometry()["views"]}[right]
    assert moved["at"] == pytest.approx([350, 200])


def test_first_angle_is_the_other_way_round():
    d = bracket()
    dr = d.drawing("S", projection="first", scale=1)
    front = dr.view("front", at=(120, 200))
    right = dr.projected(front, "right")
    g = {v["id"]: v for v in dr.geometry()["views"]}
    assert g[right]["v"] == pytest.approx([-1, 0, 0], abs=1e-9), "placed on the right, seen from the left"


def test_a_scale_is_chosen_or_given():
    d = bracket()
    assert d.drawing("big", size="A3").geometry()["scale"] == 1
    assert d.drawing("small", size="A4").geometry()["scale"] == 0.5
    huge = cc.Design("huge", show=False)
    huge.box("B", 2000, 500, 500)
    assert huge.drawing("S", size="A3").geometry()["scale"] == pytest.approx(0.05)
    tiny = cc.Design("tiny", show=False)
    tiny.box("B", 4, 4, 4)
    assert tiny.drawing("S", size="A3").geometry()["scale"] >= 10
    given = d.drawing("given", scale=0.5)
    v = given.view("top", at=(100, 100))
    assert given.geometry()["views"][0]["scale"] == 0.5
    x0, y0, x1, y1 = given.geometry()["views"][0]["bounds"]
    assert x1 - x0 == pytest.approx(50)
    assert "1:2" in [t["text"] for t in given.geometry()["texts"]]
    bigger = given.projected(v, "right", scale=2)
    assert {w["id"]: w for w in given.geometry()["views"]}[bigger]["scale"] == 2


def test_a_view_follows_the_model():
    d = bracket()
    dr = d.drawing("S")
    top = dr.view("top")
    assert view_size(dr, top)[0] == pytest.approx(100, abs=1e-3)
    d.set(w="140 mm")
    assert view_size(dr, top)[0] == pytest.approx(140, abs=1e-3)
    d.undo()
    assert view_size(dr, top)[0] == pytest.approx(100, abs=1e-3)


def test_a_section_cuts_and_hatches():
    d = bracket()
    dr = d.drawing("S", scale=1)
    top = dr.view("top", at=(100, 200))
    sec = dr.section(top, ((-60, 0), (60, 0)))
    g = dr.geometry()
    assert not g["warnings"], g["warnings"]
    hatch = [s for s in g["strokes"] if s["layer"] == 5]
    assert hatch, "the cut is hatched"
    v = {x["id"]: x for x in g["views"]}[sec]
    # A horizontal cut through a plate, seen from the front or back: 100 wide and 20 tall.
    assert view_size(dr, sec) == pytest.approx((100, 20), abs=1e-3)
    assert abs(v["v"][1]) == pytest.approx(1, abs=1e-9)
    texts = [t["text"] for t in g["texts"]]
    assert "SECTION A-A" in texts and "A" in texts
    # Through a hole, the hatching leaves the hole.
    xs = []
    for s in hatch:
        for x, y in s["points"]:
            xs.append(v["center"][0] + (x - v["at"][0]) / v["scale"])
    assert not [x for x in xs if abs(x) < 9.9], "nothing hatched across the hole"
    # Its other side, and the next letter.
    other = dr.section(top, ((-60, 0), (60, 0)), flip=True, at=(300, 100))
    views = {x["id"]: x for x in dr.geometry()["views"]}
    assert views[other]["v"] == pytest.approx([-c for c in views[sec]["v"]], abs=1e-9)
    assert "SECTION B-B" in [t["text"] for t in dr.geometry()["texts"]]


def test_a_section_off_center_shows_what_is_left():
    d = cc.Design("t", show=False)
    d.box("B", 100, 60, 20)
    dr = d.drawing("S", scale=1)
    top = dr.view("top", at=(100, 200))
    # A vertical line at u = 25: seen from the side, upright as its parent is, so the 60 runs up the sheet.
    sec = dr.section(top, ((25, -40), (25, 40)))
    assert view_size(dr, sec) == pytest.approx((20, 60), abs=1e-3)
    assert not dr.warnings


def test_views_placed_for_you_dont_land_on_each_other():
    d = bracket()
    dr = d.drawing("S", scale=1)
    top = dr.view("top", at=(100, 200))
    dr.projected(top, "right")
    dr.section(top, ((-60, 0), (60, 0)))
    dr.section(top, ((0, -40), (0, 40)))
    dr.detail(top, (50, 30), 12)
    views = dr.geometry()["views"]
    for i, a in enumerate(views):
        for b in views[i + 1:]:
            ax0, ay0, ax1, ay1 = a["bounds"]
            bx0, by0, bx1, by1 = b["bounds"]
            assert ax1 <= bx0 or bx1 <= ax0 or ay1 <= by0 or by1 <= ay0, (a["id"], b["id"], a["bounds"], b["bounds"])


def test_a_detail_crops_and_enlarges():
    d = bracket()
    dr = d.drawing("S", scale=1)
    top = dr.view("top", at=(100, 200))
    det = dr.detail(top, (50, 30), 15)
    g = dr.geometry()
    v = {x["id"]: x for x in g["views"]}[det]
    assert v["scale"] == 2
    assert v["bounds"][2] - v["bounds"][0] == pytest.approx(60)
    assert "DETAIL A  2:1" in [t["text"] for t in g["texts"]]
    assert not g["warnings"]
    # Only the corner: every line it draws is inside its circle.
    cx, cy = v["at"]
    inside = [s for s in g["strokes"] if s["layer"] == 0 and all(abs(x - cx) <= 30.01 and abs(y - cy) <= 30.01 for x, y in s["points"])]
    assert len(inside) >= 2, "the corner's two edges"


def test_dimensions_read_the_model():
    d = bracket()
    dr = d.drawing("S", scale=0.5)
    top = dr.view("top", at=(150, 180))
    along = d.edges().parallel("X").max("Z").first
    i = dr.dimension(top, along)
    circle = d.edges().type("circle").max("Z").first
    j = dr.dimension(top, circle)
    k = dr.dimension(top, circle, kind="radius", angle=135)
    g = dr.geometry()
    rows = {r["index"]: r for r in g["dimensions"]}
    assert rows[i]["value"] == pytest.approx(100) and rows[i]["text"] == "100", "true size whatever the scale"
    assert rows[j]["value"] == pytest.approx(20) and rows[j]["text"] == "Ø20"
    assert rows[k]["value"] == pytest.approx(10) and rows[k]["text"] == "R10"
    # They follow it.
    d.set(w="130 mm")
    rows = {r["index"]: r for r in dr.geometry()["dimensions"]}
    assert rows[i]["value"] == pytest.approx(130)
    assert not dr.warnings


def test_dimensions_by_places_and_options():
    d = bracket()
    dr = d.drawing("S")
    top = dr.view("top", at=(150, 180))
    a = dr.dimension(top, (-50, 0), (50, 30), orient="horizontal")
    b = dr.dimension(top, (-50, 0), (50, 30), orient="vertical")
    c = dr.dimension(top, (0, 0), (30, 40))
    e = dr.dimension(top, (-50, -30, 0), (50, -30, 0), decimals=2, tolerance="±0.1")
    f = dr.dimension(top, (10, 0), (0, 10), vertex=(0, 0))
    h, v = dr.overall(top)
    rows = {r["index"]: r for r in dr.geometry()["dimensions"]}
    assert rows[a]["value"] == pytest.approx(100)
    assert rows[b]["value"] == pytest.approx(30)
    assert rows[c]["value"] == pytest.approx(50)
    assert rows[e]["text"] == "100.00 ±0.1"
    assert rows[f]["value"] == pytest.approx(90) and rows[f]["text"] == "90°"
    assert rows[h]["value"] == pytest.approx(100) and rows[v]["value"] == pytest.approx(60)
    dr.delete_dimension(c)
    assert len(dr.geometry()["dimensions"]) == 6
    with_text = dr.dimension(top, (-50, 0), (50, 0), text="WIDTH")
    assert "WIDTH" in [t["text"] for t in dr.geometry()["texts"]]


def test_a_dimension_whose_edge_is_gone_warns_and_stays():
    d = bracket()
    dr = d.drawing("S")
    top = dr.view("top", at=(150, 180))
    circle = d.edges().type("circle").max("Z").first
    dr.dimension(top, circle)
    d.suppress("E")
    g = dr.geometry()   # nothing on the sheet to draw now: said, not raised
    assert g["warnings"]


def test_deleting_a_view_takes_what_hangs_off_it():
    d = bracket()
    dr = d.drawing("S")
    top = dr.view("top", at=(100, 200))
    right = dr.projected(top, "right")
    onwards = dr.projected(right, "bottom")
    other = dr.view("front", at=(300, 80))
    dr.overall(top)
    dr.overall(other)
    dr.delete_view(right)
    ids = [v["id"] for v in dr.data["views"]]
    assert ids == [top, other]
    assert len(dr.data["dimensions"]) == 4
    dr.delete_view(top)
    assert [x["view"] for x in dr.data["dimensions"]] == [other, other]
    with pytest.raises(KeyError):
        dr.delete_view("nope")
    with pytest.raises(cc.OpError):
        dr.set(views=[{"id": "x", "type": "section", "parent": other}])
    with pytest.raises(cc.OpError):
        dr.set(views=[{"id": "x"}, {"id": "x"}])


def test_title_notes_and_balloons():
    d = bracket()
    dr = d.drawing("S")
    top = dr.view("top", at=(100, 200))
    dr.title(title="Bracket", number="B-100", author="Someone", revision="C", material="Steel", date="2026-11-06", company="Acme")
    dr.note("BREAK ALL EDGES", (20, 30))
    dr.balloon(top, (50, 30), (200, 280), "1")
    texts = [t["text"] for t in dr.geometry()["texts"]]
    for t in ("Bracket", "B-100", "Someone", "C", "Steel", "2026-11-06", "Acme", "BREAK ALL EDGES", "1"):
        assert t in texts, t
    assert "bracket" not in texts, "the title replaces the design's name"


def test_an_angle_between_two_edges():
    # Two straight edges, no vertex: where they meet in the view, on the side asked for, and it follows the model.
    d = cc.Design("wedge", show=False)
    d.param("a", "30 deg")
    s = d.sketch("sk", "XY")
    s.polyline((0, 0), (60, 0), (60, 20), (0, 20), closed=True)
    d.extrude("E", s, 10)
    d.chamfer("C", d.edges().parallel("Z").max("X").max("Y"), "10 mm", type="distance_angle", angle="a")
    assert not d.errors, d.errors
    dr = d.drawing("S")
    top = dr.view("top", at=(150, 150), scale=1)
    bottom = d.edges().parallel("X").min("Y").max("Z").first
    slant = d.edges().perpendicular("Z").where(lambda e: e["type"] == "line" and 1e-3 < abs(e["dir"][0]) < 1 - 1e-3).max("Z").first
    i = dr.dimension(top, bottom, slant, kind="angle")
    g = dr.geometry()
    assert not g["warnings"], g["warnings"]
    first = g["dimensions"][i]["value"]
    assert 0 < first < 90, first
    # Placed above where they meet and a little right: between +X and the slant's upper end, the supplement.
    c, v = slant["c"], slant["dir"]
    x = c[0] - v[0] * c[1] / v[1]
    j = dr.dimension(top, bottom, slant, kind="angle", through=(150 + x - 30 + 5, 150 - 10 + 40))
    other = dr.geometry()["dimensions"][j]["value"]
    assert first + other == pytest.approx(180, abs=1e-6), (first, other)
    # Parallel edges say so.
    dr.dimension(top, bottom, d.edges().parallel("X").max("Y").max("Z").first, kind="angle")
    assert any("parallel" in w for w in dr.geometry()["warnings"])


def test_a_balloon_numbers_itself_from_the_parts_list():
    d = cc.Design("two", show=False)
    s = d.sketch("a", "XY")
    s.rect((0, 0), (20, 20))
    d.extrude("A", s, 5)
    q = d.sketch("b", "XY")
    q.rect((40, 0), (60, 20))
    d.extrude("B", q, 5, op="new")
    dr = d.drawing("S")
    top = dr.view("top", at=(150, 150), scale=1)
    items = {row["name"]: row["item"] for row in d.bom()}
    second = d.edges("Body2").parallel("X").max("Y").max("Z").first
    dr.balloon(top, second, (250, 250))
    dr.balloon(top, d.edges("Body1").parallel("X").max("Y").max("Z").first, (50, 250))
    texts = [t["text"] for t in dr.geometry()["texts"]]
    assert str(items[d.bodies[1]["name"]]) in texts and str(items[d.bodies[0]["name"]]) in texts, (texts, items)
    assert "?" not in texts
    dr.balloon(top, second, (250, 200), "7")
    assert "7" in [t["text"] for t in dr.geometry()["texts"]]


def test_dimensions_on_an_occurrence_are_where_it_is_placed():
    d = cc.Design("assy", show=False)
    a = d.component("Plate")
    s = d.sketch("sk", "XY")
    s.rect_center((0, 0), 100, 60)
    s.circle((0, 0), d="20 mm")
    d.extrude("E", s, 10)
    d.activate()
    pin = d.component("Pin", transform=(30, 15, 10))
    d.cylinder("P", diameter=8, height=20)
    d.activate()
    dr = d.drawing("S")
    top = dr.view("top", at=(150, 150), scale=1)
    hole = d.edges(d.bodies[0]["id"], occurrence=a).type("circle").radius(10).max("Z").first
    ring = d.edges(d.bodies[1]["id"], occurrence=pin).type("circle").max("Z").first
    i = dr.dimension(top, hole, ring, orient="horizontal")
    j = dr.dimension(top, hole, ring, orient="vertical")
    rows = dr.geometry()["dimensions"]
    assert rows[i]["value"] == pytest.approx(30, abs=1e-6) and rows[j]["value"] == pytest.approx(15, abs=1e-6), rows
    # It follows the occurrence when that moves.
    d.move_occurrence(pin, x=40, y=15, z=10)
    assert dr.geometry()["dimensions"][i]["value"] == pytest.approx(40, abs=1e-6)
    assert not dr.geometry()["warnings"]


def test_undo_rename_delete_and_save(tmp_path):
    d = bracket()
    dr = d.drawing("S")
    top = dr.view("top")
    d.undo()
    assert dr.data["views"] == []
    d.redo()
    assert dr.data["views"][0]["id"] == top
    dr.rename("Main")
    assert d.drawing("Main").id == dr.id
    with pytest.raises(cc.OpError):
        dr.rename("")
    d.drawing("Other")
    with pytest.raises(cc.OpError):
        dr.rename("Other")
    path = tmp_path / "x.ccd"
    d.save(str(path))
    o = cc.open(str(path))
    assert [x.name for x in o.drawings] == ["Main", "Other"]
    assert view_size(o.drawing("Main"), top) == pytest.approx((100, 60), abs=1e-3)
    d.drawing("Other").delete()
    assert [x.name for x in d.drawings] == ["Main"]


def full_sheet():
    d = bracket()
    d.appearance("Body1", "#c9a44c")
    dr = d.drawing("S", size="A3", scale=1)
    top = dr.view("top", at=(100, 200))
    right = dr.projected(top, "right")
    dr.section(top, ((-60, 0), (60, 0)), at=(100, 90))
    dr.view("iso", at=(320, 200), scale=0.5)
    dr.overall(top)
    dr.dimension(top, d.edges().type("circle").max("Z").first)
    dr.title(title="Bracket Ø100", number="B-100")
    dr.note("All (dimensions) in mm", (20, 30))
    return d, dr


def test_pdf(tmp_path):
    d, dr = full_sheet()
    path = tmp_path / "x.pdf"
    dr.export(str(path))
    data = path.read_bytes()
    assert data.startswith(b"%PDF-1.4") and data.rstrip().endswith(b"%%EOF")
    # A real cross reference: each object where it says.
    start = int(data[data.rindex(b"startxref") + 9:data.rindex(b"%%EOF")])
    assert data[start:start + 4] == b"xref"
    lines = data[start:].split(b"\n")
    count = int(lines[1].split()[1])
    for i in range(1, count):
        at = int(lines[2 + i].split()[0])
        assert data[at:].startswith(b"%d 0 obj" % i)
    # A3 in points, and the drawing in its content.
    assert b"/MediaBox [0 0 1190.55 841.89]" in data
    i = data.index(b"stream\n") + 7
    content = zlib.decompress(data[i:data.index(b"\nendstream")])
    assert b"(Bracket \xd8100) Tj" in content, "UTF-8 turned to what the base font has"
    assert b"(All \\(dimensions\\) in mm) Tj" in content, "brackets escaped"
    assert content.count(b" l\n") > 50


def test_dxf(tmp_path):
    d, dr = full_sheet()
    path = tmp_path / "x.dxf"
    dr.export(str(path))
    text = path.read_text(encoding="latin-1")
    assert text.startswith("0\nSECTION")
    assert text.rstrip().endswith("0\nEOF")
    for layer in ("VISIBLE", "HIDDEN", "CENTER", "DIMENSION", "HATCH"):
        assert "\n8\n%s\n" % layer in text, layer
    assert "%%c20" in text, "a diameter, in DXF's way"
    # Read back with our own DXF reader, as a sketch.
    e = cc.Design("back", show=False)
    s = e.sketch("in", "XY")
    s.import_file(str(path))
    assert len(s.curves) > 20


def test_svg_and_png(tmp_path):
    d, dr = full_sheet()
    path = tmp_path / "x.svg"
    dr.export(str(path))
    text = path.read_text(encoding="utf-8")
    assert text.startswith("<svg") and "420.000mm" in text and "SECTION A-A" in text and "stroke-dasharray" in text
    png = dr.png(2.0)
    assert png[:8] == b"\x89PNG\r\n\x1a\n"
    assert struct.unpack(">II", png[16:24]) == (840, 594)
    out = tmp_path / "x.png"
    dr.export(str(out))
    assert os.path.getsize(out) > 1000
    with pytest.raises(ValueError):
        dr.export(str(tmp_path / "x.doc"))


def test_assembly_views_and_a_bill_of_materials():
    d = cc.Design("assy", show=False)
    p = d.component("Pin")
    s = d.sketch("sk", "XY")
    s.circle((0, 0), d="10 mm")
    d.extrude("E", s, 40)
    d.activate()
    q = d.occurrence(p, transform=(50, 0, 0))
    r = d.occurrence(p, transform=(100, 0, 0))
    plate = d.sketch("pl", "XY")
    plate.rect_center((50, 0), 200, 40)
    d.extrude("Plate", plate, 5)
    pin_body = [b for b in d.bodies if b["volume"] < 5000][0]
    d._op("material.set", bodies=[pin_body["id"]], name="Steel, Mild")
    rows = d.bom()
    assert rows[0]["name"] == "Pin" and rows[0]["quantity"] == 3 and rows[0]["kind"] == "component"
    assert rows[0]["material"] == "Steel, Mild"
    assert rows[0]["mass"] == pytest.approx(3.14159265 * 25 * 40 * 7.85 / 1000, rel=0.05)
    assert rows[0]["total_mass"] == pytest.approx(rows[0]["mass"] * 3)
    assert rows[1]["kind"] == "body" and rows[1]["quantity"] == 1
    dr = d.drawing("S")
    top = dr.view("top")
    dr.bom()
    u0, _, u1, _ = dr.bounds(top)
    assert u1 - u0 == pytest.approx(200, abs=1e-3), "the plate and every placed pin"
    texts = [t["text"] for t in dr.geometry()["texts"]]
    assert "ITEM" in texts and "Pin" in texts and "Steel, Mild" in texts


def test_export_bom(tmp_path):
    d = bracket()
    path = tmp_path / "b.csv"
    d.export_bom(str(path))
    lines = path.read_text(encoding="utf-8").splitlines()
    assert lines[0].startswith("Item,Part,Quantity")
    assert lines[1].startswith("1,Body1,1,")
    assert d.bom()[0]["volume"] == pytest.approx(d.bodies[0]["volume"])


def test_a_mesh_is_left_out_and_said():
    d = bracket()
    d.tessellate("T")
    dr = d.drawing("S")
    dr.view("top")
    assert any("mesh" in w or "nothing" in w for w in dr.warnings), dr.warnings


def test_views_cached_stay_right_after_a_change():
    d = bracket()
    dr = d.drawing("S")
    dr.view("top")
    first = dr.geometry()
    again = dr.geometry()
    assert first["strokes"] == again["strokes"]
    d.set(w="120 mm")
    assert dr.geometry()["strokes"] != first["strokes"]
    d.undo()
    assert dr.geometry()["strokes"] == first["strokes"]
