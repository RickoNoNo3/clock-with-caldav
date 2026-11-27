#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Validate rendered native release recipes and checksum files."""
import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('cwc_release', ROOT / 'tools/release.py')
release = importlib.util.module_from_spec(spec)
spec.loader.exec_module(release)


class ReleaseFiles(unittest.TestCase):
    def test_pinned_recipe_and_srcinfo(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            source = release.package.archive(root / 'source', 123456789)
            output = release.recipes(source, root / 'aur')
            recipe, info = (output / 'PKGBUILD').read_text(), (output / '.SRCINFO').read_text()
            digest = hashlib.sha256(source.read_bytes()).hexdigest()
            self.assertIn(digest, recipe)
            self.assertIn('sha256sums = ' + digest, info)
            self.assertNotIn('@VERSION@', recipe)
            self.assertNotIn('SKIP', recipe)
            self.assertIn('releases/download/v' + release.package.version(), info)
            self.assertEqual(info.count('\n\tarch = '), 1)
            for dependency in ('gtk3', 'evolution-data-server', 'xfce4-panel'):
                self.assertIn('\n\tdepends = ' + dependency + '\n', info)
            self.assertIn('BSD Zero Clause', (output / 'LICENSE').read_text())

    def test_checksum_manifest_is_stable(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / 'b.rpm').write_bytes(b'rpm')
            (root / 'a.deb').write_bytes(b'deb')
            (root / 'a.deb.sha256').write_text('individual checksum')
            release.checksums(root)
            first = (root / 'SHA256SUMS').read_bytes()
            release.checksums(root)
            self.assertEqual(first, (root / 'SHA256SUMS').read_bytes())
            self.assertEqual(len(first.splitlines()), 2)
            for line in first.decode().splitlines():
                digest, name = line.split('  ', 1)
                self.assertEqual(digest, hashlib.sha256((root / name).read_bytes()).hexdigest())


if __name__ == '__main__':
    unittest.main()
