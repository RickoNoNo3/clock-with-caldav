#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise APT metadata using the four published Debian release packages."""
import argparse
import getpass
import gzip
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('cwc_apt_repository', ROOT / 'tools/apt-repository.py')
repository = importlib.util.module_from_spec(spec)
spec.loader.exec_module(repository)
INPUT = None


class PublishedDebianRepository(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='apt-verify-', dir=INPUT.parent)
        self.addCleanup(self.temporary.cleanup)
        self.work = Path(self.temporary.name)

    def build(self):
        site = self.work / 'site'
        repository.build_repository(INPUT, site, unsigned=True)
        return site

    def test_release_hashes_and_by_hash(self):
        site = self.build()
        self.assertTrue((site / '.nojekyll').is_file())
        apt = site / 'apt'
        self.assertTrue((apt / 'UNSIGNED').is_file())
        self.assertFalse((apt / 'key.asc').exists())
        self.assertFalse(json.loads((apt / 'repository.json').read_text())['signed'])
        for suite in ('bookworm', 'trixie'):
            base = apt / 'dists' / suite
            release = (base / 'Release').read_text()
            self.assertIn('Acquire-By-Hash: yes\n', release)
            self.assertFalse((base / 'InRelease').exists())
            self.assertFalse((base / 'Release.gpg').exists())
            for record in release.split('SHA256:\n', 1)[1].splitlines():
                digest, size, name = record.split()
                path = base / name
                payload = path.read_bytes()
                self.assertEqual(len(payload), int(size))
                self.assertEqual(hashlib.sha256(payload).hexdigest(), digest)
                self.assertEqual(payload, (path.parent / 'by-hash/SHA256' / digest).read_bytes())
            for architecture in ('amd64', 'arm64'):
                directory = base / 'main' / ('binary-' + architecture)
                self.assertEqual((directory / 'Packages').read_bytes(),
                                 gzip.decompress((directory / 'Packages.gz').read_bytes()))
                text = (directory / 'Packages').read_text()
                self.assertEqual(text.count('\nFilename: '), 1)
                self.assertIn('\nFilename: pool/' + suite + '/', text)
                self.assertIn('\nArchitecture: ' + architecture + '\n', text)

    def test_apt_reads_both_suites_and_architectures(self):
        site = self.build()
        for suite, target in (('bookworm', 'debian12'), ('trixie', 'debian13')):
            state = self.work / ('apt-' + suite)
            for path in ('state/lists/partial', 'cache/archives/partial', 'log'):
                (state / path).mkdir(parents=True, exist_ok=True)
            (state / 'status').touch()
            (state / 'empty-parts').mkdir()
            (state / 'empty.conf').touch()
            (state / 'sources.list').write_text(
                'deb [trusted=yes arch=amd64,arm64] ' + (site / 'apt').as_uri() + ' ' + suite + ' main\n')
            config = state / 'apt.conf'
            config.write_text('\n'.join([
                f'Dir::Etc::Parts "{state / "empty-parts"}";',
                f'Dir::Etc::main "{state / "empty.conf"}";',
                f'Dir::Etc::sourceparts "{state / "empty-parts"}";',
                f'Dir::Etc::preferences "{state / "empty.conf"}";',
                f'Dir::Etc::preferencesparts "{state / "empty-parts"}";',
                f'Dir::Etc::sourcelist "{state / "sources.list"}";',
                f'Dir::State "{state / "state"}";',
                f'Dir::State::status "{state / "status"}";',
                f'Dir::Cache "{state / "cache"}";', f'Dir::Log "{state / "log"}";',
                'Debug::NoLocking "true";', 'Acquire::Languages "none";',
                'Acquire::Retries "0";', 'APT::Architecture "amd64";',
                'APT::Architectures { "amd64"; "arm64"; };',
                f'APT::Sandbox::User "{getpass.getuser()}";', '',
            ]))
            environment = dict(os.environ, APT_CONFIG=str(config))
            result = subprocess.run(['apt-get', '-q', 'update'], env=environment, text=True,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for architecture in ('amd64', 'arm64'):
                text = subprocess.check_output(['apt-cache', 'show', 'clock-with-caldav:' + architecture],
                                               env=environment, text=True)
                expected = next(INPUT.glob(f'*+{target}_{architecture}.deb'))
                self.assertIn('Version: ' + expected.name.split('_')[1] + '\n', text)
                self.assertIn('Architecture: ' + architecture + '\n', text)
                self.assertIn('Filename: pool/' + suite + '/', text)
                self.assertIn('SHA256: ' + repository.sha256(expected) + '\n', text)

    def copy_input(self):
        copy = self.work / 'input'
        copy.mkdir()
        for path in INPUT.iterdir():
            if path.suffix == '.deb':
                os.link(path, copy / path.name)
            elif path.name == 'SHA256SUMS':
                shutil.copyfile(path, copy / path.name)
        return copy

    def test_manifest_tampering_is_rejected(self):
        copy = self.copy_input()
        manifest = copy / 'SHA256SUMS'
        package = next(copy.glob('*.deb'))
        manifest.write_text(manifest.read_text().replace(repository.sha256(package), '0' * 64))
        with self.assertRaisesRegex(ValueError, 'checksum mismatch'):
            repository.build_repository(copy, self.work / 'site', unsigned=True)
        self.assertFalse((self.work / 'site').exists())

    def test_real_package_with_false_filename_is_rejected(self):
        copy = self.copy_input()
        old = next(copy.glob('*+debian12_amd64.deb'))
        new = copy / old.name.replace('+debian12_', '+debian12~other_')
        old.rename(new)
        manifest = copy / 'SHA256SUMS'
        manifest.write_text(manifest.read_text().replace(old.name, new.name))
        with self.assertRaisesRegex(ValueError, 'Unsupported release package filename'):
            repository.build_repository(copy, self.work / 'site', unsigned=True)

    def test_checksum_valid_package_identity_mismatch_is_rejected(self):
        copy = self.copy_input()
        first = next(copy.glob('*+debian12_amd64.deb'))
        second = next(copy.glob('*+debian13_amd64.deb'))
        first_bytes, second_bytes = first.read_bytes(), second.read_bytes()
        # Replace the hard links, preserving the original release input files.
        first.unlink()
        second.unlink()
        first.write_bytes(second_bytes)
        second.write_bytes(first_bytes)
        manifest = copy / 'SHA256SUMS'
        rows = []
        for line in manifest.read_text().splitlines():
            digest, name = line.split(maxsplit=1)
            if name in (first.name, second.name):
                digest = repository.sha256(copy / name)
            rows.append(digest + '  ' + name)
        manifest.write_text('\n'.join(rows) + '\n')
        with self.assertRaisesRegex(ValueError, 'DEB identity does not match'):
            repository.build_repository(copy, self.work / 'site', unsigned=True)
        self.assertFalse((self.work / 'site').exists())

    def test_signing_is_required_by_default(self):
        result = subprocess.run([sys.executable, str(ROOT / 'tools/apt-repository.py'),
                                 '--input-dir', str(INPUT), '--output', str(self.work / 'site')],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('--signing-key', result.stderr)
        self.assertFalse((self.work / 'site').exists())


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input-dir', required=True, type=Path)
    options, remaining = parser.parse_known_args()
    INPUT = options.input_dir.resolve()
    unittest.main(argv=[sys.argv[0], *remaining])
