# The Agent Activity panel, driven as a user and an agent would: run with
#   cleancad --no-recover --size 1400x900 --python tests/app/activity_ui.py
# Prints RESULT {..., "ok": ...}; a picture goes in CLEANCAD_SHOTS when it's set.
#
# A question makes the entry wait, so the "user" here is a timer: each answer is queued to happen
# while cc.app.ask waits, as it would when someone clicks.
import json
import os
import traceback

import cleancad as cc
from cleancad import _activity, _bridge, _native

checks = {}
SHOTS = os.environ.get("CLEANCAD_SHOTS")


def check(name, ok, detail=None):
    checks[name] = bool(ok)
    print("CHECK", name, "ok" if ok else "FAILED", "" if detail is None else ascii(detail), flush=True)


def feed():
    return [line.split("\t", 1)[1] for line in cc.app.widget_text("activity:feed").splitlines()]


def later(ms, fn):
    """Runs fn while cc.app.ask waits: the waits there run Python, so a thread hands it over."""
    pending.append((ms, fn))


pending = []


def asking(fn_ask):
    """Calls fn_ask with cc.app.wait doing what's pending at the first waits (the user's turn)."""
    real_wait = cc.app.wait

    def wait(ms):
        real_wait(ms)
        while pending:
            _, fn = pending.pop(0)
            fn()
            real_wait(10)

    cc.app.wait = wait
    try:
        return fn_ask()
    finally:
        cc.app.wait = real_wait


def run():
    d = cc.Design("activity")
    s = d.sketch("base", "XY")
    s.rect((-20, -10), (20, 10))
    d.extrude("plate", s, "10 mm")
    d.errors
    cc.app.hide("sketches")
    cc.app.view("top")
    cc.app.wait(60)

    # Shut at first; the command opens it.
    check("shut at first", not cc.app.visible_widget("activity:feed"))
    cc.app.command("agent_activity")
    cc.app.wait(30)
    check("the command opens it", cc.app.visible_widget("activity:feed"))
    check("the view stays beside it", cc.app.widget_rect("activity:panel")[2] > 200, cc.app.widget_rect("activity:panel"))
    cc.app.command("agent_activity")
    cc.app.wait(30)
    check("and shuts it", not cc.app.visible_widget("activity:feed"))
    cc.app.command("agent_activity")
    cc.app.wait(30)

    # An entry, as the bridge runs one: its row, its code, its output, its time.
    class Conn:
        name = "Python worker"
        label = "Python worker"
        id = "activity-test"
        namespace = {"__name__": "__main__", "__builtins__": __builtins__}
        loop = None
        document = None
        closed = False
        running = None
        pending = {}
        sent = []

        def send(self, obj):
            self.sent.append(obj)

    import base64
    import marshal

    source = "x = 40 + 2\nprint('the answer is', x)\n"
    code = compile(source, "automation.py", "exec")
    conn = Conn()
    _bridge._run(conn, {"id": 1, "entry_id": "task-7", "source": source, "code": base64.b64encode(marshal.dumps(code)).decode()})
    cc.app.wait(30)
    check("the entry ran", conn.sent and conn.sent[-1].get("ok") is True, conn.sent[-1:])
    rows = feed()
    check("its row, by its first line", any("x = 40 + 2" in r and " ms)" in r for r in rows), rows)
    check("its code", any("print('the answer is', x)" in r for r in rows), rows)
    check("its output", any("the answer is 42" in r for r in rows), rows)
    # A second piece of the same entry (the worker sends a statement at a time) stays one row.
    before = len([r for r in feed() if "x = 40 + 2" in r and " ms)" in r])
    code2 = compile("y = 1\n", "automation.py", "exec")
    _bridge._run(conn, {"id": 2, "entry_id": "task-7", "source": source, "code": base64.b64encode(marshal.dumps(code2)).decode()})
    cc.app.wait(30)
    check("pieces of an entry are one row", len([r for r in feed() if "x = 40 + 2" in r and " ms)" in r]) == before, feed())
    # Another REPL's entry 7 (it counts from 1 again): its own row.
    code7 = compile("w = 7\n", "automation.py", "exec")
    _bridge._run(conn, {"id": 9, "source": "w = 7\n", "code": base64.b64encode(marshal.dumps(code7)).decode()})
    cc.app.wait(30)
    check("another entry 7 has its own row", any("w = 7" in r and " ms)" in r for r in feed()), feed())
    # One that fails: said in the feed; the client gets the error as ever.
    code3 = compile("raise ValueError('nope')\n", "failure.py", "exec")
    _bridge._run(conn, {"id": 3, "source": "raise ValueError('nope')\n", "code": base64.b64encode(marshal.dumps(code3)).decode()})
    cc.app.wait(30)
    check("its error comes back to the client", "error" in conn.sent[-1], conn.sent[-1])
    check("its error in the feed", any("ValueError: nope" in r for r in feed()), feed())
    # No source: its file name instead.
    code4 = compile("z = 1\n", "somefile.py", "exec")
    _bridge._run(conn, {"id": 4, "code": base64.b64encode(marshal.dumps(code4)).decode()})
    cc.app.wait(30)
    check("no source: its name", any("somefile.py" in r for r in feed()), feed())

    # A note.
    cc.app.note("Building the bracket")
    cc.app.wait(20)
    check("a note", any("Building the bracket" in r for r in feed()), feed())

    # Asked for text: the question shows, the entry waits, the answer comes back.
    def type_it():
        check("the question shows", cc.app.visible_widget("activity:question") and "How thick" in cc.app.widget_text("activity:message"))
        check("with what it suggests", cc.app.widget_text("activity:answer") == "5 mm", cc.app.widget_text("activity:answer"))
        if SHOTS:
            cc.app.screenshot(os.path.join(SHOTS, "activity.png"), -1)
        cc.app.set_widget("activity:answer", "8 mm")
        cc.app.mouse("click", 5, 5, widget="activity:ok")

    pending.append((0, type_it))
    got = asking(lambda: cc.app.ask("How thick should the wall be?", default="5 mm"))
    check("the answer comes back", got == "8 mm", got)
    check("the question goes", not cc.app.visible_widget("activity:question"))

    # Skipped.
    pending.append((0, lambda: cc.app.mouse("click", 5, 5, widget="activity:cancel")))
    check("skipped: None", asking(lambda: cc.app.ask("Anything else?")) is None)

    # Choices.
    def choose():
        check("no text box with choices", not cc.app.visible_widget("activity:answer"))
        cc.app.mouse("click", 5, 5, widget="activity:choice_1")

    pending.append((0, choose))
    check("a choice", asking(lambda: cc.app.ask("Which?", choices=["M4", "M6", "M8"])) == "M6")

    # A pick: only that kind; Done waits for it; what's picked comes back.
    x, y = cc.app.project((-5, 0, 10))

    def pick_face():
        pass
        cc.app.mouse("move", x, y)
        cc.app.mouse("click", x, y)
        cc.app.wait(20)
        check("a click picks", len(cc.app.selection()) == 1 and cc.app.selection()[0]["kind"] == "face", cc.app.selection())
        cc.app.mouse("click", 5, 5, widget="activity:ok")

    pending.append((0, pick_face))
    got = asking(lambda: cc.app.ask("Pick the face to sketch on", pick="face", count=1))
    check("the pick comes back", got and got[0]["kind"] == "face", got)
    cc.app.select([])

    # The filter is back after it.
    x2, y2 = cc.app.project((20, 10, 10))
    cc.app.mouse("move", x2, y2)
    cc.app.mouse("click", x2, y2)
    cc.app.wait(20)
    check("the view's filter is back", cc.app.selection() and cc.app.selection()[0]["kind"] == "vertex", cc.app.selection())
    cc.app.select([])

    # An interrupt while it waits: the question goes, and the entry stops.
    def interrupt():
        raise KeyboardInterrupt

    pending.append((0, interrupt))
    try:
        asking(lambda: cc.app.ask("You won't answer this"))
        check("an interrupt stops the wait", False)
    except KeyboardInterrupt:
        check("an interrupt stops the wait", True)
    cc.app.wait(20)
    check("and the question goes", not cc.app.visible_widget("activity:question"))

    # Picks set aside for an agent.
    check("no picks", cc.app.picks() == [])
    cc.app.mouse("move", x, y)
    cc.app.mouse("click", x, y)
    cc.app.wait(20)
    cc.app.mouse("click", 5, 5, widget="activity:add_pick")
    check("a pick set aside", len(cc.app.picks()) == 1 and cc.app.picks()[0]["kind"] == "face", cc.app.picks())
    check("said in the panel", "1" in cc.app.widget_text("activity:picks"), cc.app.widget_text("activity:picks"))
    cc.app.mouse("click", 5, 5, widget="activity:add_pick")
    check("the same one once", len(cc.app.picks()) == 1)
    cc.app.select([])
    cc.app.wait(10)
    check("they stay after the selection goes", len(cc.app.picks()) == 1)
    check("reading can clear them", len(cc.app.picks(clear=True)) == 1 and cc.app.picks() == [])

    # The feed keeps to a limit.
    for i in range(320):
        cc.app.note("note %d" % i)
    cc.app.wait(30)
    tops = [line for line in cc.app.widget_text("activity:feed").splitlines() if line.startswith("0\t")]
    check("the feed keeps to a limit", len(tops) <= 300, len(tops))
    # An end for a row trimmed off goes nowhere.
    _activity.end(next(iter(_activity._open)))
    cc.app.command("agent_activity")
    cc.app.wait(30)


try:
    run()
except BaseException:
    traceback.print_exc()
    checks["ran to the end"] = False

ok = all(checks.values())
print("RESULT " + json.dumps({"checks": len(checks), "failed": [k for k, v in checks.items() if not v], "ok": ok}), flush=True)
cc.app.quit()
