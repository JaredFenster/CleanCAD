"""The project panel against a private, local Git checkout and generated designs."""
import json
import os
from pathlib import Path
import subprocess
import time
import traceback

import cleancad as cc

shots = Path(os.environ["CLEANCAD_SHOTS"])
repo = shots / "Table"
checks = []
failed = []


def check(name, condition):
    checks.append(name)
    if not condition:
        failed.append(name)


def git(*args):
    return subprocess.check_output(["git", *args], cwd=repo, stderr=subprocess.STDOUT, text=True).strip()


def text(name):
    return cc.app.widget_text("git:" + name)


def click(name):
    cc.app.mouse("click", 8, 8, widget="git:" + name)


def wait_for(name, token):
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        cc.app.wait(100)
        if token in text(name):
            return
    raise RuntimeError((name, token, text(name), text("status"), text("summary")))


def tab(index):
    row = json.loads(text("tabs"))[index]
    cc.app.mouse("click", row["x"], row["y"], widget="git:tabs")


try:
    p = cc.Design("Plate", show=False)
    p.param("width", "40 mm")
    p.box("Base", "width", 20, 4)
    p.save(shots / "Plate.ccd")
    a = cc.Design("Fixture", kind="assembly", show=False)
    a.insert_design(p.path, name="Plate")
    a.save(shots / "Fixture.cca")
    project = a.portable_copy(repo, git_project=True)
    git("init", "-b", "main", str(shots / "checkout"))
    other = cc.Design("Bracket")
    other.box("Base", 10, 20, 2)
    other.save(shots / "checkout" / "Bracket.ccd")
    loose = cc.Design("Loose part")
    loose.box("Base", 4, 5, 6)
    top = cc.open(project["entry"])
    cc.app.wait(120)
    cc.app.grab_widget("docTabs", shots / "tabs.png")
    tab_rows = json.loads(cc.app.widget_text("docTabs"))
    check("Git project badge on the assembly tab", any("CleanCAD Git project" in r["tooltip"] and
          "Fixture.cca" in r["tooltip"] for r in tab_rows))
    check("Git repository badge without a manifest", any("Git repository" in r["tooltip"] and
          "Bracket.ccd" in r["tooltip"] for r in tab_rows))
    check("no badge for unsaved designs", any("Not saved yet" in r["tooltip"] and
          "Git" not in r["tooltip"] for r in tab_rows))
    check("command opens", cc.app.command("git_project"))
    wait_for("sync", "initialized")
    cc.app.next_answer("yes")
    click("init")
    wait_for("branch", "main")
    git("config", "user.name", "CleanCAD UI Test")
    git("config", "user.email", "test@example.invalid")
    git("config", "commit.gpgsign", "false")
    remote = shots / "local-only.git"
    git("init", "--bare", "-b", "main", str(remote))
    # Hold the local receive-pack open long enough to observe acknowledgement
    # separately from the transfer. This hook exists only in the test fixture.
    hook = remote / "hooks" / "pre-receive"
    hook.write_bytes(b"#!/bin/sh\nsleep 2\n")
    hook.chmod(0o755)
    git("remote", "add", "origin", str(remote))
    check("initial folder", "Plate.ccd" in text("changes") and "Fixture.cca" in text("changes"))
    click("stage_all")
    wait_for("changes", "Added")
    cc.app.set_widget("git:message", "Initial fixture")
    cc.app.next_answer("yes")
    click("commit")
    wait_for("status", "Committed")
    check("commit completed", git("log", "-1", "--format=%s") == "Initial fixture")
    check("nested dependencies", "1\tPlate.ccd\tcurrent" in text("dependencies"))
    cc.app.next_answer("yes")
    click("push")
    check("push has immediate feedback", cc.app.visible_widget("git:progress") and "Pushing" in text("status"))
    wait_for("activity", "Waiting for remote")
    check("transfer is not reported as a completed push", "Push complete" not in text("status"))
    cc.app.grab_widget("git:progress", shots / "pushing.png")
    wait_for("status", "Push complete")
    check("local remote received the commit", git("rev-parse", "HEAD") == git("--git-dir", str(remote), "rev-parse", "main"))
    wait_for("health", "References checked")
    part = cc.open(repo / "parts/Plate.ccd", show=False)
    part.set(width="60 mm")
    part.save(part.path)
    top.update_references()
    top.move_occurrence("Plate", x=10)
    top.save(top.path)
    builds = top.build_stats()["rebuilds"]
    click("refresh")
    wait_for("changes", "Modified")
    tab(0)
    cc.app.click_row("git:changes", "Fixture.cca")
    wait_for("details", "10 mm")
    check("saved working and original geometry reused", top.build_stats()["rebuilds"] == builds)
    check("instance placement", "Plate · X" in text("details"))
    cc.app.click_row("git:changes", "Plate.ccd")
    wait_for("details", "60 mm")
    check("3D comparison completed", "bodies" in text("summary"))
    check("parameter change", "40 mm" in text("details"))
    top.move_occurrence("Plate", x=22)
    cc.app.click_row("git:changes", "Fixture.cca")
    wait_for("details", "10 mm")
    check("unsaved pose never replaces the working snapshot", "22 mm" not in text("details"))
    top.undo()
    cc.app.click_row("git:changes", "Plate.ccd")
    wait_for("details", "60 mm")
    click("old")
    click("new")
    click("overlay")
    cc.app.grab_widget("git:changes", shots / "changes.png")
    click("stage")
    wait_for("status", "stage complete")
    check("stage selected", git("diff", "--cached", "--name-only") == "parts/Plate.ccd")
    check("staging requires commit", "1 file staged locally" in text("next_step") and
          "Commit staged, then Push" in text("next_step") and "0 ahead" in text("sync"))
    cc.app.grab_widget("git:next_step", shots / "staged.png")
    click("check")
    wait_for("status", "stale link")
    check("missing updated assembly prevents commit", "stale link" in text("status"))
    click("unstage")
    wait_for("status", "unstage complete")
    check("unstage", git("diff", "--cached", "--name-only") == "")
    click("stage_all")
    wait_for("status", "stage complete")
    click("check")
    wait_for("status", "passed validation")
    cc.app.set_widget("git:message", "Widen plate")
    cc.app.next_answer("yes")
    click("commit")
    wait_for("status", "Committed")
    check("outgoing commits distinct from staged files", "1 local commit ready to push" in text("next_step")
          and "1 ahead" in text("sync"))
    tab(1)
    wait_for("summary", "bodies")
    check("history", "Widen plate" in text("history") and "Initial fixture" in text("history"))
    cc.app.click_row("git:history", "Initial fixture")
    wait_for("summary", "0 → 1")
    check("history does not change working files", git("status", "--porcelain") == "")
    cc.app.next_answer("alternate")
    click("new_branch")
    wait_for("branch", "alternate")
    cc.app.set_widget("git:branch", "main")
    check("branch switch protects open tabs", "Close" in text("status") and git("branch", "--show-current") == "alternate")
    cc.app.key("Escape", widget="gitProject")
    cc.app.wait(100)
    check("closed", not cc.app.visible_widget("gitProject"))
except Exception:
    failed.append(traceback.format_exc())
    try:
        cc.app.grab_widget("git:status", shots / "failed.png")
    except Exception:
        pass
print("RESULT", json.dumps(dict(ok=not failed, checks=len(checks), failed=failed)), flush=True)
cc.app.quit()
