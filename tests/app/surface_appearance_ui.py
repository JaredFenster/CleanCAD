"""Pixel and native-control checks for finishes, textures, curved decals and skins."""
import json
import math
import os
import runpy
import struct
import tempfile
import traceback
import zlib
from pathlib import Path
import cleancad as cc

checks = {}
folder = Path(os.environ.get("CLEANCAD_SHOTS", tempfile.mkdtemp(prefix="cc_surfaces_")))
pixels = runpy.run_path(str(Path(__file__).with_name("view_pixels.py")))["capture_model_pixels"]


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if ok else str(detail)[:500], flush=True)


def png(path, w, h, pixel):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    raw = b"".join(b"\0" + bytes(c for x in range(w) for c in pixel(x, y)) for y in range(h))
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))
    return str(path)


def shot(name):
    cc.app.select([])
    cc.app.mouse("move", 3, 3)
    cc.app.wait(100)
    path = folder / (name + ".png")
    cc.app.screenshot(str(path))
    return pixels(folder / (name + ".bmp"))


def at(path, xyz):
    x, y = cc.app.project(xyz)
    w, h = cc.app.view_size()
    return cc.app.image_pixel(str(path), x / w, y / h)


def button(name):
    cc.app.mouse("click", 5, 5, widget=name)
    cc.app.wait(80)


def run():
    cc.app.theme("light")
    cc.app.markups()
    d = cc.Design("Appearance validation")
    d.cylinder("Motor", 40, 40)
    body = d.bodies[0]["id"]
    cc.app.view("iso")
    d.appearance(body, "#b8bdc3", roughness=.9, metallic=0)
    matte = shot("matte")
    d.appearance(body, preset="polished_steel")
    shiny = shot("polished_steel")
    check("roughness and metallic change rendered pixels", matte != shiny)
    d.appearance(body, preset="carbon_fiber")
    woven = shot("carbon_fiber")
    check("carbon weave renders", woven != shiny)
    reset_ok = cc.app.reset_graphics()["ok"]
    reset_pixels = shot("carbon_reset")
    # As with visibility restoration below, D3D11 may round a shaded byte by one.
    check("graphics reset keeps textured appearance", reset_ok and reset_pixels[:3] == woven[:3] and
          max(abs(a-b) for a,b in zip(reset_pixels[3], woven[3])) <= 1)
    texture = png(folder / "texture.png", 64, 64, lambda x, y: (220, 30, 20, 255) if (x//8+y//8)%2 else (20, 70, 230, 255))
    d.appearance(body, "#ffffff", texture=texture, roughness=.7, texture_scale=8)
    tiled = shot("tiled")
    check("custom texture renders", tiled != woven)
    cc.app.hide("body:" + body)
    hidden = shot("hidden")
    check("body visibility hides its texture", hidden != tiled)
    cc.app.show("body:" + body)
    restored = shot("shown")
    # D3D11 occasionally rounds an otherwise identical shaded pixel by one byte.
    check("body visibility restores its texture", restored[:3] == tiled[:3] and max(abs(a-b) for a,b in zip(restored[3], tiled[3])) <= 1)

    cc.app.select([{"body": body, "kind": "body"}])
    cc.app.command("appearance")
    check("panel reads selected finish", cc.app.widget_text("appearance:roughness") == "0.7")
    check("native finish controls", all(cc.app.visible_widget("appearance:" + key) for key in ("preset", "roughness", "metallic", "texture", "export_skin", "import_skin")))
    cc.app.set_widget("appearance:preset", "Polished Steel")
    check("native polished preset applies", d.bodies[0]["surface"].get("metallic") == 1)
    cc.app.set_widget("appearance:roughness", ".72")
    cc.app.key("Return", widget="appearance:roughness")
    check("native roughness edit applies", d.bodies[0]["surface"].get("roughness") == .72)
    cc.app.next_file(texture)
    button("appearance:texture")
    check("native texture import embeds image", "texture" in d.bodies[0]["surface"])
    cc.app.next_file(str(folder / "native_skin.png"))
    button("appearance:export_skin")
    for _ in range(200):
        if (folder / "native_skin.skin.json").exists(): break
        cc.app.wait(50)
    check("native skin export writes all files", all((folder / ("native_skin" + ext)).exists() for ext in (".png", ".wire.png", ".skin.json", ".obj")))
    png(folder / "native_skin.png", 2048, 2048, lambda x, y: (20, 190, 50, 255))
    cc.app.next_file(str(folder / "native_skin.png"))
    button("appearance:import_skin")
    check("native skin import applies", "skin" in d.bodies[0]["surface"])
    button("appearance:close")
    skin = shot("painted_skin")
    check("painted skin changes model pixels", skin != tiled)
    d.undo()
    check("skin import undoes", "skin" not in d.bodies[0]["surface"])
    d.redo()

    d.appearance(body, preset="carbon_fiber")
    cc.app.select([{"body": body, "kind": "body"}])
    cc.app.command("physical_material")
    cc.app.set_widget("material:new_name", "Woven composite")
    cc.app.set_widget("material:new_density", "1.6")
    cc.app.set_widget("material:use_finish", True)
    button("material:new_add")
    material = next((m for m in d.materials if m["name"] == "Woven composite"), {})
    check("native material copies selected finish", material.get("surface", {}).get("pattern") == "carbon_fiber")
    button("material:close")

    # A cylinder's native seam is on +X. A narrow label at -X must not
    # reappear on +X, as tangent-plane projection used to do.
    d.appearance(body, "#808080")
    label = png(folder / "label.png", 128, 64, lambda x, y: (240, 20, 20, 255) if 4 < x < 124 and 4 < y < 60 else (0,0,0,0))
    face = d.faces(body).type("cylinder").first
    d.decal("Motor label", label, face, width=70, mapping="surface")
    cc.app.mouse("double", 20 + 30 * (len(d.timeline()) - 1), 18, widget="timeline")
    cc.app.wait(150)
    check("native decal wrap control", cc.app.widget_text("command:mapping") == "Wrap Surface")
    cc.app.set_widget("command:mapping", "Planar Projection")
    cc.app.key("Return")
    check("native decal projection edit", d._feature("Motor label")["data"]["mapping"] == "planar")
    d.undo()
    cc.app.view("left")
    shot("curved_label")
    color = at(folder / "curved_label.png", (-20, 0, 20))
    check("label wraps cylinder visibly", color[0] > color[1] + 80, color)
    cc.app.view("right")
    shot("label_back")
    color = at(folder / "label_back.png", (20, 0, 20))
    check("label does not duplicate on back", color[0] < color[1] + 70, color)
    cc.app.view("iso")
    d.save(str(folder / "appearance-demo.ccd"))
    check("model unchanged by finishes and decals", abs(d.bodies[0]["volume"] - math.pi*20*20*40) < .001 and not d.errors)
    assembly = cc.Design("Label assembly")
    occurrence = assembly.insert_design(str(folder / "appearance-demo.ccd"))
    cc.app.view("left")
    shot("linked_label")
    color = at(folder / "linked_label.png", (-20, 0, 20))
    check("linked part retains its sticker", color[0] > color[1] + 80, color)
    assembly.move_occurrence(occurrence, x=60, y=20, z=0)
    shot("moved_label")
    color = at(folder / "moved_label.png", (40, 20, 20))
    check("sticker follows moved occurrence", color[0] > color[1] + 80, color)
    assembly.save(str(folder / "label-assembly.ccd"))
    nested = cc.Design("Nested label assembly")
    nested.insert_design(str(folder / "label-assembly.ccd"))
    cc.app.view("left")
    shot("nested_label")
    color = at(folder / "nested_label.png", (40, 20, 20))
    check("nested assembly keeps decal placement", color[0] > color[1] + 80, color)


try:
    run()
except Exception:
    traceback.print_exc()
    checks["scenario completed"] = False
print("RESULT " + json.dumps({"ok": all(checks.values()), "passed": sum(checks.values()), "failed": [k for k, v in checks.items() if not v]}), flush=True)
cc.app.quit()
