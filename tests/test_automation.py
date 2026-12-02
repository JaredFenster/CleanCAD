"""Event-source validation and explicit importer discovery without the CAD extension."""
import importlib.util
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
import types
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]

def load(name, path):
    spec = importlib.util.spec_from_file_location(name, ROOT / path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module

class EventSourceTests(unittest.TestCase):
    def setUp(self):
        package=types.ModuleType('automation_test_package')
        package.__path__=[]
        package._native=types.SimpleNamespace()
        package._activity=types.SimpleNamespace()
        self.modules=patch.dict(sys.modules, automation_test_package=package)
        self.modules.start()
        self.addCleanup(self.modules.stop)
        self.api=load('automation_test_package.automation','py/cleancad/automation.py')

    def test_idle_has_no_source_and_late_registration_is_refused(self):
        self.assertEqual(self.api._waiting_fd(), -1)
        self.api._dispatch()
        with self.assertRaises(RuntimeError):
            self.api.register_event_source(3, lambda: None)

    def test_explicit_callback_dispatch_and_single_registration(self):
        calls=[]
        self.api.register_event_source(123, lambda: calls.append('ready'))
        self.assertEqual(self.api._waiting_fd(), 123)
        self.api._dispatch()
        self.assertEqual(calls,['ready'])
        with self.assertRaises(RuntimeError):
            self.api.register_event_source(124, lambda: None)

    def test_disconnect_and_failure_disable_readiness(self):
        def fail():
            raise OSError('closed transport')
        self.api.register_event_source(3, fail)
        self.api._waiting_fd()
        with self.assertRaises(OSError):
            self.api._dispatch()
        self.assertEqual(self.api._waiting_fd(), -1)
        self.api._dispatch()
        self.api.unregister_event_source()

    def test_bad_descriptor_and_callback_are_refused(self):
        for fd in (-1, True, '123'):
            with self.assertRaises(ValueError):
                self.api.register_event_source(fd, lambda: None)
        with self.assertRaises(TypeError):
            self.api.register_event_source(123, None)

    def test_other_threads_cannot_dispatch_or_register(self):
        errors=[]
        def run():
            for fn in (self.api._dispatch, lambda: self.api.register_event_source(3, lambda:None)):
                try: fn()
                except RuntimeError as exc: errors.append(str(exc))
        thread=threading.Thread(target=run)
        thread.start(); thread.join()
        self.assertEqual(len(errors),2)

class FusionDiscoveryTests(unittest.TestCase):
    def setUp(self):
        # Load the actual importer without its unrelated native CAD dependencies.
        package = types.ModuleType('fusion_test_package')
        package.__path__ = []
        design = types.ModuleType('fusion_test_package.design')
        design.Design = design.Sketch = design._Batch = object
        design.OpError = RuntimeError
        self.modules = patch.dict(sys.modules, {'fusion_test_package': package, 'fusion_test_package.design': design})
        self.modules.start()
        self.addCleanup(self.modules.stop)
        self.fusion = load('fusion_test_package.fusion', 'py/cleancad/fusion.py')
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.environment = patch.dict(os.environ, {'APPDATA': str(self.base)}, clear=True)
        self.environment.start()
        self.addCleanup(self.environment.stop)

    def bridge(self, name, port=12345):
        path = self.base / name / 'bridge.json'
        path.parent.mkdir()
        path.write_text(json.dumps({'port': port, 'token': 'fixture-only'}))
        return path

    def test_external_location_requires_explicit_configuration(self):
        chosen = self.bridge('external-location', 23456)
        self.assertIsNone(self.fusion.bridge_state())
        os.environ['CLEANCAD_FUSION_BRIDGE'] = str(chosen)
        self.assertEqual(self.fusion.bridge_state()['port'], 23456)

    def test_canonical_path_takes_priority(self):
        self.bridge('vendor-fusion')
        self.bridge('fusion', 23456)
        self.assertEqual(self.fusion.bridge_state()['port'], 23456)

    def test_unrelated_apps_and_invalid_state_are_not_used(self):
        self.bridge('another-app')
        self.bridge('invalid-fusion', 0)
        self.assertIsNone(self.fusion.bridge_state())


