import sys
import threading
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'ui' / 'input'))
if sys.platform == 'win32':
    import logitech_native as native


@unittest.skipUnless(sys.platform == 'win32', 'Windows HID backend')
class PhysicalReporting(unittest.TestCase):
    # Actual M650 receiver packets captured on press, then 5.707 s later.
    PRESS = bytes.fromhex('1101080000560000000000000000000000000000')
    RELEASE = bytes.fromhex('1101080000000000000000000000000000000000')

    def test_recorded_physical_press_and_release(self):
        self.assertTrue(native.button_state(self.PRESS, 1, 8, 0x56))
        self.assertFalse(native.button_state(self.RELEASE, 1, 8, 0x56))
        other_held = bytes.fromhex('1101080000530056000000000000000000000000')
        self.assertTrue(native.button_state(other_held, 1, 8, 0x56))

    def test_ignores_analytics_commands_other_devices_and_short_packets(self):
        for report in (bytes.fromhex('1101082000560100000000000000000000000000'),
                       bytes.fromhex('1101082b00560100560100000000000000000000'),
                       bytes.fromhex('1102080000560000000000000000000000000000'),
                       bytes.fromhex('1101070000560000000000000000000000000000'), b'\x11'):
            self.assertIsNone(native.button_state(report, 1, 8, 0x56))

    def test_diversion_changes_no_remap_persistent_or_motion_flags(self):
        self.assertEqual(native.reporting_payload(0x56), bytes.fromhex('005603000000'))
        original = bytes.fromhex('005614005305')
        self.assertEqual(native.reporting_payload(0x56, original),
                         bytes.fromhex('005602000000'))

    def test_duplicate_state_and_disconnect_release(self):
        reader = native.LogitechButtonReader()
        reader.button = 2
        reader._device, reader._feature, reader._control = 1, 8, 0x56
        reader.ready = True
        reader._on_report(self.PRESS)
        reader._on_report(self.PRESS)
        self.assertEqual(reader.events.get_nowait()[:2], (2, True))
        self.assertTrue(reader.events.empty())
        reader._release()
        button, down, _, reset = reader.events.get_nowait()
        self.assertEqual((button, down, reset), (2, False, True))
        self.assertFalse(reader.ready)

    def test_release_received_during_a_settings_request_is_delivered(self):
        conn = native.HIDConnection.__new__(native.HIDConnection)
        conn.stopping = threading.Event()
        conn.software_id = None
        conn._next_id = 0xb
        conn.handle = 123
        conn.write_ov = native.OVERLAPPED()
        reply = bytes.fromhex('1101082b00560100560100000000000000000000')
        conn._read = Mock(side_effect=[self.RELEASE, reply])
        conn.on_report = Mock()
        with patch.object(native, 'k') as kernel:
            kernel.WaitForSingleObject.return_value = 0
            self.assertEqual(conn.request(1, 8, 2, b'\x00\x56'), reply[4:])
        conn.on_report.assert_called_once_with(self.RELEASE)

    def test_wireless_reply_after_old_800ms_timeout_is_accepted(self):
        conn = native.HIDConnection.__new__(native.HIDConnection)
        conn.stopping = threading.Event()
        conn.software_id = None
        conn._next_id = 0xb
        conn.handle = 123
        conn.write_ov = native.OVERLAPPED()
        reply = bytes.fromhex('1101082b00560100560100000000000000000000')
        clock = [0.0]
        def delayed_read():
            clock[0] += 1.0
            return None if clock[0] == 1.0 else reply
        conn._read = delayed_read
        conn.on_report = Mock()
        with patch.object(native, 'k') as kernel, \
                patch.object(native.time, 'monotonic', side_effect=lambda: clock[0]):
            kernel.WaitForSingleObject.return_value = 0
            self.assertEqual(conn.request(1, 8, 2, b'\x00\x56'), reply[4:])

    def connected_reader(self):
        reader = native.LogitechButtonReader()
        reader.button = 2
        reader._device, reader._feature, reader._control = 1, 8, 0x56
        reader._original = bytes.fromhex('005601005601')
        reader._connection = Mock()
        reader.ready = True
        reader._pressed = True
        reader.status = 'Logitech M650: Physical button connected'
        return reader

    def test_missed_settings_replies_preserve_hold_and_recover(self):
        reader = self.connected_reader()
        reader._connection.request.side_effect = [None, None, reader._original]
        for expected_misses in (1, 2, 0):
            reader._check_reporting(0x56)
            self.assertEqual(reader._missed_checks, expected_misses)
            self.assertTrue(reader.ready)
            self.assertTrue(reader._pressed)
            self.assertTrue(reader.events.empty())
            self.assertEqual(reader.status, 'Logitech M650: Physical button connected')

    def test_sustained_loss_still_disconnects_and_releases_hold(self):
        reader = self.connected_reader()
        connection = reader._connection
        connection.request.return_value = None
        for _ in range(native.MAX_MISSED_CHECKS - 1):
            reader._check_reporting(0x56)
        with self.assertRaisesRegex(OSError, 'repeated checks'):
            reader._check_reporting(0x56)
        reader._disconnect()
        self.assertFalse(reader.ready)
        self.assertFalse(reader._pressed)
        button, down, _, reset = reader.events.get_nowait()
        self.assertEqual((button, down, reset), (2, False, True))
        connection.close.assert_called_once()

    def test_device_io_error_is_not_treated_as_a_missed_reply(self):
        reader = self.connected_reader()
        reader._connection.request.side_effect = OSError('Device removed')
        with self.assertRaisesRegex(OSError, 'Device removed'):
            reader._check_reporting(0x56)
        self.assertEqual(reader._connection.request.call_count, 1)

    def test_discovery_skips_other_models_and_closes_unused_handles(self):
        calls = []
        class OtherMouse:
            def __init__(self, *_args):
                pass
            def request(self, device, feature, function, payload=b''):
                calls.append((device, feature, function))
                if feature == 0:
                    return b'\x02'
                return bytes.fromhex('03010203040002b02b00000000000000')
            def close(self):
                calls.append('closed')
        guard = native.LogitechButtonReader()
        guard.set_button(2)
        with patch.object(native, 'device_paths', return_value=[('receiver', [1])]), \
                patch.object(native, 'HIDConnection', OtherMouse):
            guard._find_mouse()
        self.assertIsNone(guard._connection)
        self.assertEqual(calls, [(1, 0, 0), (1, 2, 0), 'closed'])


if __name__ == '__main__':
    unittest.main()
