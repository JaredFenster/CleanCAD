"""Private CleanCAD HID worker; pipe EOF restores the button and exits.

No UDP, input hooks, Tk window, or separately launched controller. The Qt host
owns focus, shortcuts and camera motion; only blocking HID I/O runs here.
"""
import json
import queue
import sys
import threading
import time
from logitech_native import LogitechButtonReader


def main():
    reader = LogitechButtonReader()
    done = threading.Event()
    def commands():
        try:
            for line in sys.stdin:
                command = json.loads(line)
                reader.set_button(command.get('button'))
        finally:
            done.set()
    threading.Thread(target=commands, daemon=True).start()
    reader.start()
    previous = None
    try:
        while not done.wait(.01):
            status = (reader.ready, reader.status, reader.last_error)
            if status != previous:
                print(json.dumps(dict(ready=status[0], status=status[1], error=status[2])), flush=True)
                previous = status
            while True:
                try:
                    button, down, at, reset = reader.events.get_nowait()
                except queue.Empty:
                    break
                print(json.dumps(dict(button=button, down=down, reset=reset)), flush=True)
    except (BrokenPipeError, OSError):
        pass
    finally:
        reader.stop()


if __name__ == '__main__':
    main()
