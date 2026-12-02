"""Read physical M650 side-button state through Logitech HID++ 0x1B04.

Options+ can turn a hold into a brief Windows click. The receiver's diverted
button reports retain the physical press/release. Device I/O stays on a worker;
the Windows backend consumes a queue on its main thread.
Protocol: https://lekensteyn.nl/files/logitech/x1b04_specialkeysmsebuttons.html
"""

import ctypes as c
import ctypes.wintypes as w
import queue
import threading
import time

k = c.WinDLL('kernel32', use_last_error=True)
s = c.WinDLL('setupapi', use_last_error=True)
h = c.WinDLL('hid', use_last_error=True)
INVALID_HANDLE = c.c_void_p(-1).value
CONTROL_IDS = {1: 0x53, 2: 0x56}
# A wireless mouse may need more than 800 ms to answer while waking up.
RESPONSE_TIMEOUT = 2.0
REPORT_CHECK_INTERVAL = 2.0
MAX_MISSED_CHECKS = 3


class GUID(c.Structure):
    _fields_ = [('Data1', w.DWORD), ('Data2', w.WORD), ('Data3', w.WORD),
                ('Data4', c.c_ubyte * 8)]


class INTERFACE_DATA(c.Structure):
    _fields_ = [('cbSize', w.DWORD), ('InterfaceClassGuid', GUID),
                ('Flags', w.DWORD), ('Reserved', c.c_size_t)]


class OVERLAPPED(c.Structure):
    _fields_ = [('Internal', c.c_size_t), ('InternalHigh', c.c_size_t),
                ('Offset', w.DWORD), ('OffsetHigh', w.DWORD), ('hEvent', w.HANDLE)]


k.CreateFileW.argtypes = (w.LPCWSTR, w.DWORD, w.DWORD, w.LPVOID,
                          w.DWORD, w.DWORD, w.HANDLE)
k.CreateFileW.restype = w.HANDLE
k.CreateEventW.argtypes = (w.LPVOID, w.BOOL, w.BOOL, w.LPCWSTR)
k.CreateEventW.restype = w.HANDLE
k.CloseHandle.argtypes = (w.HANDLE,)
k.ResetEvent.argtypes = (w.HANDLE,)
k.WaitForSingleObject.argtypes = (w.HANDLE, w.DWORD)
k.ReadFile.argtypes = (w.HANDLE, w.LPVOID, w.DWORD, c.POINTER(w.DWORD),
                       c.POINTER(OVERLAPPED))
k.WriteFile.argtypes = k.ReadFile.argtypes
k.GetOverlappedResult.argtypes = (w.HANDLE, c.POINTER(OVERLAPPED),
                                  c.POINTER(w.DWORD), w.BOOL)
k.CancelIoEx.argtypes = (w.HANDLE, c.POINTER(OVERLAPPED))
h.HidD_GetHidGuid.argtypes = (c.POINTER(GUID),)
s.SetupDiGetClassDevsW.argtypes = (c.POINTER(GUID), w.LPCWSTR, w.HWND, w.DWORD)
s.SetupDiGetClassDevsW.restype = w.HANDLE
s.SetupDiEnumDeviceInterfaces.argtypes = (w.HANDLE, w.LPVOID, c.POINTER(GUID),
                                           w.DWORD, c.POINTER(INTERFACE_DATA))
s.SetupDiGetDeviceInterfaceDetailW.argtypes = (
    w.HANDLE, c.POINTER(INTERFACE_DATA), w.LPVOID, w.DWORD,
    c.POINTER(w.DWORD), w.LPVOID)
s.SetupDiDestroyDeviceInfoList.argtypes = (w.HANDLE,)


def device_paths():
    """Present Bolt long-report or M650 Bluetooth vendor collections."""
    guid = GUID()
    h.HidD_GetHidGuid(c.byref(guid))
    devices = s.SetupDiGetClassDevsW(c.byref(guid), None, None, 0x12)
    if devices == INVALID_HANDLE:
        raise c.WinError(c.get_last_error())
    paths = []
    try:
        for index in range(256):
            info = INTERFACE_DATA()
            info.cbSize = c.sizeof(info)
            if not s.SetupDiEnumDeviceInterfaces(devices, None, c.byref(guid),
                                                  index, c.byref(info)):
                if c.get_last_error() == 259:
                    break
                raise c.WinError(c.get_last_error())
            size = w.DWORD()
            s.SetupDiGetDeviceInterfaceDetailW(devices, c.byref(info), None, 0,
                                                c.byref(size), None)
            if size.value < 8:
                continue
            detail = c.create_string_buffer(size.value)
            c.cast(detail, c.POINTER(w.DWORD))[0] = 8 if c.sizeof(c.c_void_p) == 8 else 6
            if not s.SetupDiGetDeviceInterfaceDetailW(
                    devices, c.byref(info), detail, size, None, None):
                continue
            path = c.wstring_at(c.addressof(detail) + 4)
            lower = path.lower()
            if ('vid_046d&pid_c548' in lower and '&mi_02&col02' in lower):
                paths.append((path, range(1, 7)))
            elif ('vid&02046d_pid&b02a' in lower and '&col02' in lower):
                paths.append((path, (0xff,)))
    finally:
        s.SetupDiDestroyDeviceInfoList(devices)
    return paths


class HIDConnection:
    def __init__(self, path, stopping, software_id=None):
        self.stopping = stopping
        self.software_id = software_id
        self._next_id = 0xb
        self.on_report = None
        self.handle = k.CreateFileW(path, 0xc0000000, 3, None, 3, 0x40000000, None)
        if self.handle == INVALID_HANDLE:
            self.handle = None
            raise c.WinError(c.get_last_error())
        self.read_ov, self.write_ov = OVERLAPPED(), OVERLAPPED()
        self.read_ov.hEvent = k.CreateEventW(None, True, False, None)
        self.write_ov.hEvent = k.CreateEventW(None, True, False, None)
        self.buffer = c.create_string_buffer(20)
        self.read_pending = False
        try:
            if not self.read_ov.hEvent or not self.write_ov.hEvent:
                raise c.WinError(c.get_last_error())
            self._start_read()
        except Exception:
            self.close()
            raise

    def _start_read(self):
        k.ResetEvent(self.read_ov.hEvent)
        self.read_ov.Internal = self.read_ov.InternalHigh = 0
        if not k.ReadFile(self.handle, self.buffer, 20, None, c.byref(self.read_ov)):
            if c.get_last_error() != 997:
                raise c.WinError(c.get_last_error())
        self.read_pending = True

    def _read(self):
        result = k.WaitForSingleObject(self.read_ov.hEvent, 20)
        if result == 258:  # WAIT_TIMEOUT: no input yet, not a disconnection
            return None
        if result != 0:
            raise c.WinError(c.get_last_error())
        size = w.DWORD()
        self.read_pending = False
        if not k.GetOverlappedResult(self.handle, c.byref(self.read_ov), c.byref(size), False):
            raise c.WinError(c.get_last_error())
        data = self.buffer.raw[:size.value]
        self._start_read()
        return data

    def request(self, device, feature, function, payload=b'', restoring=False):
        if self.stopping.is_set() and not restoring:
            raise InterruptedError('Stopping')
        # Root-feature replies do not echo their requested feature ID. Rotate
        # software IDs so a late reply cannot be mistaken for the next lookup.
        # Options+ uses 0xa; reserve 0xb..0xf for this connection.
        software_id = self.software_id or self._next_id
        self._next_id = 0xb if self._next_id == 0xf else self._next_id + 1
        prefix = bytes((0x11, device, feature, (function << 4) | software_id))
        packet = (prefix + payload).ljust(20, b'\0')
        self.write_buffer = c.create_string_buffer(packet)
        k.ResetEvent(self.write_ov.hEvent)
        self.write_ov.Internal = self.write_ov.InternalHigh = 0
        if not k.WriteFile(self.handle, self.write_buffer, 20, None, c.byref(self.write_ov)):
            if c.get_last_error() != 997:
                raise c.WinError(c.get_last_error())
        size = w.DWORD()
        if k.WaitForSingleObject(self.write_ov.hEvent, 250) != 0:
            k.CancelIoEx(self.handle, c.byref(self.write_ov))
            k.GetOverlappedResult(self.handle, c.byref(self.write_ov), c.byref(size), True)
            raise TimeoutError('Mouse write timed out')
        if not k.GetOverlappedResult(self.handle, c.byref(self.write_ov), c.byref(size), False):
            raise c.WinError(c.get_last_error())
        deadline = time.monotonic() + (0.3 if restoring else RESPONSE_TIMEOUT)
        while time.monotonic() < deadline:
            if self.stopping.is_set() and not restoring:
                raise InterruptedError('Stopping')
            reply = self._read()
            if reply and reply[:4] == prefix:
                return reply[4:]
            if (reply and reply[1:3] == bytes((device, 0xff)) and
                    reply[3:5] == prefix[2:4]):
                return None
            # A physical release can arrive while waiting for a settings reply.
            # Never discard it: that would leave navigation/button output held.
            if reply and self.on_report:
                self.on_report(reply)
        return None

    def close(self):
        if self.handle:
            k.CancelIoEx(self.handle, None)
            if self.read_pending:
                size = w.DWORD()
                k.GetOverlappedResult(self.handle, c.byref(self.read_ov), c.byref(size), True)
            k.CloseHandle(self.handle)
            self.handle = None
        for ov in (self.read_ov, self.write_ov):
            if ov.hEvent:
                k.CloseHandle(ov.hEvent)
                ov.hEvent = None


def reporting_payload(control, report=None):
    """Change only temporary diversion; preserve remapping and other flags."""
    cid = control.to_bytes(2, 'big')
    flags = 0x02 | (report[2] & 0x01 if report is not None else 1)
    return cid + bytes((flags,)) + b'\0\0\0'


def button_state(report, device, feature, control):
    """Event 0 contains the current set of up to four pressed control IDs."""
    if len(report) < 12 or report[:4] != bytes((0x11, device, feature, 0)):
        return None
    return any(int.from_bytes(report[i:i+2], 'big') == control
               for i in range(4, 12, 2))


class LogitechButtonReader:
    def __init__(self):
        self.status = 'Direct Logitech input: Off'
        self.last_error = None
        self.button = None
        self.ready = False
        self.events = queue.SimpleQueue()
        self._pressed = False
        self._stop = threading.Event()
        self._wake = threading.Event()
        self._thread = None
        self._connection = None
        self._device = self._feature = self._control = None
        self._original = None
        self._missed_checks = 0

    def start(self):
        if self._thread and self._thread.is_alive():
            return
        self._stop.clear()
        self._thread = threading.Thread(target=self._run, daemon=True,
                                         name='LogitechButtonReader')
        self._thread.start()

    def set_button(self, button):
        if button != self.button:
            self.ready = False
        self.button = button if button in CONTROL_IDS else None
        self._wake.set()

    def stop(self):
        self._stop.set()
        self._wake.set()
        if self._thread:
            self._thread.join(timeout=2)

    def _on_report(self, report):
        if not self.ready or self._control != CONTROL_IDS.get(self.button):
            return
        down = button_state(report, self._device, self._feature, self._control)
        if down is not None and down != self._pressed:
            self._pressed = down
            self.events.put((self.button, down, time.monotonic(), False))

    def _release(self):
        self.ready = False
        # A reset also cancels toggle mode, even if no physical button is down.
        button = next((b for b, cid in CONTROL_IDS.items() if cid == self._control), None)
        if button is not None:
            self.events.put((button, False, time.monotonic(), True))
        self._pressed = False

    def _find_mouse(self):
        for path, slots in device_paths():
            if self._stop.is_set() or self.button is None:
                return
            connection = None
            try:
                connection = HIDConnection(path, self._stop)
                for device in slots:
                    if self._stop.is_set() or self.button is None:
                        return
                    identity_feature = connection.request(device, 0, 0, b'\x00\x03')
                    if not identity_feature or not identity_feature[0]:
                        continue
                    identity = connection.request(device, identity_feature[0], 0)
                    if not identity or b'\xb0\x2a' not in identity[7:13]:
                        continue  # never change another mouse/keyboard on the receiver
                    feature = connection.request(device, 0, 0, b'\x1b\x04')
                    if feature and feature[0]:
                        self._connection = connection
                        connection.on_report = self._on_report
                        self._device, self._feature = device, feature[0]
                        connection = None
                        return
            except (OSError, TimeoutError) as exc:
                self.last_error = str(exc)
            finally:
                if connection:
                    connection.close()

    def _restore(self):
        self._release()
        if self._connection and self._original is not None:
            try:
                self._connection.request(self._device, self._feature, 3,
                    reporting_payload(self._control, self._original), restoring=True)
            except OSError:
                pass
        self._original = None
        self._control = None

    def _disconnect(self):
        self._restore()
        if self._connection:
            self._connection.close()
            self._connection = None
        self._missed_checks = 0

    def _check_reporting(self, control):
        report = self._connection.request(self._device, self._feature,
                                           2, control.to_bytes(2, 'big'))
        if not report or len(report) < 5 or int.from_bytes(report[:2], 'big') != control:
            self._missed_checks += 1
            # Keep the open input stream and any physical hold intact after an
            # isolated missed settings reply. Actual USB I/O failures still
            # raise immediately; sustained silence is bounded by this limit.
            if not self.ready or self._missed_checks >= MAX_MISSED_CHECKS:
                raise OSError('Mouse stopped responding after repeated checks')
            return
        self._missed_checks = 0
        if self._original is None:
            self._original = report
        if not (report[2] & 1):
            self._release()
            reply = self._connection.request(self._device, self._feature,
                                               3, reporting_payload(control))
            if not reply or reply[:2] != control.to_bytes(2, 'big'):
                raise OSError('Could not enable physical button reports')
        self.ready = True
        self.status = 'Logitech M650: Physical button connected'
        self.last_error = None

    def _run(self):
        try:
            while not self._stop.is_set():
                self._wake.clear()
                if self.button is None:
                    self._disconnect()
                    self.status = 'Direct Logitech input: Off'
                    self._wake.wait(1)
                    continue
                try:
                    if not self._connection:
                        self.status = 'Looking for Logitech M650...'
                        self._find_mouse()
                    if not self._connection:
                        self.status = 'Direct input: Waiting for M650'
                        self._wake.wait(2)
                        continue
                    control = CONTROL_IDS.get(self.button)
                    if control is None:
                        continue
                    if control != self._control:
                        self._restore()
                        self._control = control
                    self._check_reporting(control)
                    # Keep reading between health/settings checks, not just when
                    # waiting for command replies. This is the actual input path.
                    deadline = time.monotonic() + REPORT_CHECK_INTERVAL
                    while (time.monotonic() < deadline and not self._stop.is_set()
                           and not self._wake.is_set()):
                        packet = self._connection._read()
                        if packet:
                            self._on_report(packet)
                except (OSError, TimeoutError) as exc:
                    self.last_error = str(exc)
                    self._disconnect()
                    self.status = 'Direct input: Reconnecting...'
                    self._wake.wait(1)
        finally:
            self._disconnect()
