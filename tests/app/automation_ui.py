"""Explicit event source, persistent sessions and independent ownership in the real app."""
import json
import socket
import threading
import time
import traceback

import cleancad as cc
from cleancad.automation import Session, register_event_source

reader, writer = socket.socketpair()
session = Session("Example integration")
namespace = {"__name__": "__main__"}
checks = []
entries = [
    "import cleancad as cc\nd=cc.Design('Integration fixture')\nd.param('width',10)\nowner=cc.app.agent()['id']",
    "assert cc.app.agent()['id']==owner\nassert cc.app.agent()['documents'][0]['name']=='Integration fixture'\nd.set(width=25)",
    "assert d.params['width']==25\ncc.app.release()\nassert cc.app.agent()['documents']==[]",
]

def dispatch():
    reader.recv(1)
    try:
        assert cc.app.agent() is None
        if entries:
            source = entries.pop(0)
            code = compile(source, "client-script.py", "exec")
            with session.entry(code, source=source):
                exec(code, namespace)
            assert cc.app.agent() is None
            checks.append(True)
        else:
            session.close()
            checks.append(True)
            print('RESULT '+json.dumps(dict(ok=all(checks), checks=len(checks), failed=[])),flush=True)
            cc.app.quit()
    except BaseException:
        print(traceback.format_exc(),flush=True)
        session.close()
        print('RESULT '+json.dumps(dict(ok=False,checks=len(checks),failed=['event source'])),flush=True)
        cc.app.quit()

register_event_source(reader.fileno(), dispatch)

def send():
    for _ in range(4):
        time.sleep(.3)
        writer.send(b'!')

threading.Thread(target=send,daemon=True).start()
