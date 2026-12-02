"""A part changed in its own file, then updated in the assembly: what that did to how the parts are held is said, in the
Reference Manager and flagged bottom right (SolidWorks' mate errors after a part changes). The plate wider: the block it holds
moved, flagged, and the flag opens the mate that holds it. The block remade round: its flat face a mate was on is gone,
said by the mate's name, and the mate flagged once.

    cleancad --no-recover --size 1400x900 --python tests/app/update_changes_ui.py

Prints RESULT {..., "ok": true|false}."""
import json, os, shutil, tempfile, traceback

import cleancad as cc

out = {}
checks = {}
D = tempfile.mkdtemp(prefix="ccupd")


def flags():
    return cc.app.widget_text("progress:rows") if cc.app.visible_widget("progress:board") else ""


try:
    p = cc.Design("plate", show=False)
    p.param("w", "60 mm")
    s = p.sketch("s", "XY")
    s.rect_center((0, 0), "w", 40)
    p.extrude("Plate", s, 5)
    p.save(D + "/plate.ccd")
    b = cc.Design("block", show=False)
    s = b.sketch("s", "XY")
    s.rect((0, 0), (10, 10))
    b.extrude("Block", s, 10)
    b.save(D + "/block.ccd")
    a = cc.Design("asm", kind="assembly")
    qp = a.insert_design(D + "/plate.ccd", grounded=True)
    qb = a.insert_design(D + "/block.ccd", transform=(0, 50, 0))
    P = lambda n: a.faces(a.bodies[0]["id"], occurrence=qp).normal(n).first
    B = lambda n: a.faces(a.bodies[1]["id"], occurrence=qb).normal(n).first
    a.mate("Seat", "coincident", a=P("+Z"), b=B("-Z"))
    a.mate("Flush", "coincident", a=P("+X"), b=B("+X"), flip=True)
    a.save(D + "/asm.cca")
    cc.app.view("iso")
    cc.app.fit()
    cc.app.wait(300)
    out["flags_before"] = flags()

    # 1. The plate wider: the block follows.
    p.set(w="80 mm")
    p.save(D + "/plate.ccd")
    cc.app.command("reference_manager")
    cc.app.wait(200)
    cc.app.mouse("click", 5, 5, widget="refs:update_all")
    cc.app.wait(600)
    out["message1"] = cc.app.widget_text("refs:message")
    out["flags1"] = flags()
    cc.app.screenshot(os.environ.get("CLEANCAD_SHOTS", ".") + "/update_changes1.png", -1)
    cc.app.command("reference_manager")   # (closes)
    cc.app.wait(200)
    cc.app.mouse("click", 5, 5, widget="progress:flag_0")
    cc.app.wait(600)
    out["opened"] = cc.app.ui_state().get("feature")
    out["flags_after_click"] = flags()
    cc.app.key("Escape")
    cc.app.wait(300)

    # 2. The block remade round: the flat face Flush was on is gone.
    b.delete("Block")
    s2 = b.sketch("s2", "XY")
    s2.circle((5, 5), d="10 mm")
    b.extrude("Round", s2, 10)
    b.save(D + "/block.ccd")
    cc.app.command("reference_manager")
    cc.app.wait(200)
    cc.app.mouse("click", 5, 5, widget="refs:update_all")
    cc.app.wait(800)
    out["message2"] = cc.app.widget_text("refs:message")
    out["flags2"] = flags()
    out["errors2"] = a.errors
    cc.app.screenshot(os.environ.get("CLEANCAD_SHOTS", ".") + "/update_changes2.png", -1)
    cc.app.command("reference_manager")
    cc.app.wait(200)
except Exception:
    out["error"] = traceback.format_exc()
shutil.rmtree(D, ignore_errors=True)

print("OUT", json.dumps(out, default=str))
checks["no error"] = "error" not in out
checks["nothing flagged before"] = out.get("flags_before") == ""
checks["the manager says the block moved"] = "moved 10.00 mm" in str(out.get("message1"))
checks["flagged: the block moved, and which mate to check"] = "moved 10.00 mm" in str(out.get("flags1")) and "Seat" in str(out.get("flags1"))
checks["the flag opens the mate"] = out.get("opened") not in (None, "")
checks["seen: unflagged"] = "moved" not in str(out.get("flags_after_click"))
checks["what broke said by the mates' names"] = "<b>Flush</b>: 'b': what it was on is gone" in str(out.get("message2")) and "<b>Seat</b>: 'b'" in str(out.get("message2"))
checks["each flagged once"] = (str(out.get("flags2")).count("Flush") == 1 and str(out.get("flags2")).count("Seat after the update") == 1
                               and "block:1 moved" in str(out.get("flags2")))
for k, v in checks.items():
    print("CHECK", k, "ok" if v else "FAILED")
print("RESULT", json.dumps({"checks": checks, "ok": all(checks.values())}))
cc.app.quit()
