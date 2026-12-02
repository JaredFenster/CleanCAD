import importlib.util
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('public_export', ROOT / 'scripts/export_public.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


class ExportTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name) / 'source'
        self.root.mkdir()
        subprocess.run(['git', 'init', '-q', str(self.root)], check=True)
        (self.root / '.gitignore').write_text('build/\n')
        (self.root / 'tracked.txt').write_text('original')
        subprocess.run(['git', 'add', '.'], cwd=self.root, check=True)
        (self.root / 'tracked.txt').write_text('edited')
        (self.root / 'new.txt').write_text('new local feature')
        (self.root / 'build').mkdir()
        (self.root / 'build/private.txt').write_text('INTERNAL_FIXTURE')
        self.output = Path(self.temp.name) / 'public'

    def test_includes_edits_and_new_files_without_history_or_ignored_state(self):
        self.assertEqual(module.export(self.root, self.output, ['INTERNAL_FIXTURE']), 3)
        self.assertEqual((self.output / 'tracked.txt').read_text(), 'edited')
        self.assertTrue((self.output / 'new.txt').is_file())
        self.assertFalse((self.output / '.git').exists())
        self.assertFalse((self.output / 'build').exists())
        self.assertEqual(len(json.loads((self.output / '.public-source.json').read_text())['files']), 3)

    def test_rejects_private_text_before_creating_destination(self):
        for encoding in ('utf-8', 'utf-16-le', 'utf-16-be'):
            (self.root / 'new.txt').write_bytes('Internal_Fixture'.encode(encoding))
            with self.assertRaisesRegex(ValueError, 'Private identifier'):
                module.export(self.root, self.output, ['internal_fixture'])
            self.assertFalse(self.output.exists())

    def test_rejects_private_filename(self):
        (self.root / 'INTERNAL_fixture.md').write_text('otherwise public')
        with self.assertRaisesRegex(ValueError, 'Private identifier'):
            module.export(self.root, self.output, ['internal_fixture'])

    def test_never_overwrites_an_existing_destination(self):
        self.output.mkdir()
        (self.output / 'keep').write_text('user content')
        with self.assertRaises(ValueError):
            module.export(self.root, self.output, ['internal_fixture'])
        self.assertEqual((self.output / 'keep').read_text(), 'user content')


if __name__ == '__main__':
    unittest.main()
