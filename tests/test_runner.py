"""Runner contract checks; stdlib only: python -m unittest discover -s tests -p test_runner.py."""
import importlib.util
from contextlib import redirect_stdout
import io
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location("runner", Path(__file__).resolve().parents[1] / "scripts/test.py")
runner = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runner)


class Results(unittest.TestCase):

    def test_json_and_legacy_python_results(self):
        self.assertEqual(runner.ui_status(0, runner.result_records('noise\nRESULT {"ok": true}\nRESULT {\'ok\': True}')), "passed")

    def test_missing_malformed_and_failed_records_fail(self):
        for output in ("nothing", "RESULT invalid", "RESULT []", 'RESULT {"ok": false}',
                       'RESULT {"ok": true}\nRESULT {"ok": false}'):
            self.assertEqual(runner.ui_status(0, runner.result_records(output)), "failed")

    def test_crash_cannot_be_hidden_by_success_record(self):
        self.assertEqual(runner.ui_status(1, [{"ok": True}]), "failed")

    def test_skips_are_not_passes(self):
        self.assertEqual(runner.ui_status(0, [{"ok": True, "skipped": "missing fixture"}]), "skipped")

    def test_renderer_fallback_cannot_pass_an_explicit_backend_check(self):
        output = 'viewport: Vulkan is unavailable; using OpenGL\nviewport: OpenGL backend, driver: Mesa'
        self.assertEqual(runner.graphics_backend(output), 'OpenGL')
        self.assertEqual(runner.ui_status(0, [{"ok": True}], 'vulkan', output), 'failed')
        self.assertEqual(runner.ui_status(0, [{"ok": True}], 'auto', output), 'passed')
        self.assertEqual(runner.ui_status(0, [{"ok": True}], 'vulkan', ''), 'failed')

    def test_successful_explicit_backends(self):
        for api, label in [('vulkan', 'Vulkan'), ('opengl', 'OpenGL'), ('d3d11', 'D3D11')]:
            self.assertEqual(runner.ui_status(0, [{"ok": True}], api,
                             'viewport: '+label+' backend, driver: test'), 'passed')
