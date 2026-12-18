#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Source archives contain only distributable inputs and reproducible metadata."""
import gzip
import hashlib
import importlib.util
import os
import shutil
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("cwc_package", Path(__file__).resolve().parents[1] / "tools/package.py")
package = importlib.util.module_from_spec(spec)
spec.loader.exec_module(package)


dev_spec = importlib.util.spec_from_file_location("cwc_dev", Path(__file__).resolve().parents[1] / "tools/dev.py")
dev = importlib.util.module_from_spec(dev_spec)
dev_spec.loader.exec_module(dev)


class PanelLibraryDirectory(unittest.TestCase):
    def test_distribution_and_sdk_layouts(self):
        for prefix, library, expected in [("/usr", "/usr/lib64", "lib64"),
                                          ("/usr", "/usr/lib/x86_64-linux-gnu", "lib/x86_64-linux-gnu"),
                                          ("/usr", "/usr/lib", "lib"),
                                          ("/sdk/usr", "/sdk/usr/lib/aarch64-linux-gnu", "lib/aarch64-linux-gnu")]:
            with self.subTest(library=library), patch.object(dev.subprocess, "check_output", side_effect=[prefix, library]):
                self.assertEqual(dev.panel_library_directory({}), expected)

    def test_invalid_or_external_layouts(self):
        for prefix, library in [("", "/usr/lib"), ("usr", "/usr/lib"), ("/usr", "/elsewhere/lib"), ("/usr", "/usr")]:
            with self.subTest(library=library), patch.object(dev.subprocess, "check_output", side_effect=[prefix, library]):
                with self.assertRaises(ValueError):
                    dev.panel_library_directory({})


class SourceArchive(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name).resolve() / "source"
        self.root.mkdir()
        (self.root / "meson.build").write_text("project('clock-with-caldav', 'c', version: '1.2.3')\n")
        (self.root / "LICENSE").write_text("license text\n")
        (self.root / "src").mkdir()
        self.script = self.root / "src/run.sh"
        self.script.write_text("#!/bin/sh\nexit 0\n")
        self.script.chmod(0o755)
        (self.root / "src/__pycache__").mkdir()
        (self.root / "src/__pycache__/cache.pyc").write_bytes(b"cache")
        (self.root / "src/private.mo").write_bytes(b"generated")
        for name in (".deps", "build", "dist"):
            (self.root / name).mkdir()
            (self.root / name / "private-data").write_text("private\n")
        self.root_patch = patch.object(package, "ROOT", self.root)
        self.root_patch.start()
        self.addCleanup(self.root_patch.stop)
        self.items_patch = patch.object(package, "SOURCE_ITEMS", ("meson.build", "LICENSE", "src"))
        self.items_patch.start()
        self.addCleanup(self.items_patch.stop)

    def test_reproducible_metadata_and_manifest(self):
        first = package.archive(Path(self.temporary.name) / "first", 123456789)
        os.utime(self.script, (987654321, 987654321))
        second = package.archive(Path(self.temporary.name) / "second", 123456789)
        self.assertEqual(first.read_bytes(), second.read_bytes())
        with tarfile.open(first) as bundle:
            names = bundle.getnames()
            self.assertEqual(len(names), 4)
            self.assertFalse(any("private" in name or "cache" in name for name in names))
            for member in bundle.getmembers():
                self.assertEqual((member.uid, member.gid, member.mtime), (0, 0, 123456789))
                self.assertTrue(member.isfile())
            run = bundle.getmember("clock-with-caldav-1.2.3/src/run.sh")
            self.assertEqual(run.mode, 0o755)
            manifest = bundle.extractfile("clock-with-caldav-1.2.3/SOURCE-MANIFEST.sha256").read().decode()
            for line in manifest.splitlines():
                digest, name = line.split("  ", 1)
                self.assertEqual(digest, hashlib.sha256(bundle.extractfile("clock-with-caldav-1.2.3/" + name).read()).hexdigest())
        self.assertTrue(first.with_name(first.name + ".sha256").read_text().startswith(hashlib.sha256(first.read_bytes()).hexdigest()))

    def test_public_documents_and_screenshots(self):
        for name in ("README.md", "PLAN.md"):
            (self.root / name).write_text("# Clock with CalDAV\n")
        (self.root / "doc").mkdir()
        (self.root / "doc/DEV_GUIDE.md").write_text("# Developer Guide\n")
        (self.root / "docs/screenshots").mkdir(parents=True)
        (self.root / "docs/screenshots/calendar-week.png").write_bytes(b"screenshot")
        with patch.object(package, "SOURCE_ITEMS", ("README.md", "PLAN.md", "doc", "docs")):
            names = [name for name, _ in package.source_files()]
            self.assertEqual(names, ["PLAN.md", "README.md", "doc/DEV_GUIDE.md", "docs/screenshots/calendar-week.png"])
            (self.root / "docs/extra.md").write_text("unlisted document\n")
            with self.assertRaisesRegex(ValueError, "Markdown documents"):
                package.source_files()

    def test_symlinks_are_rejected(self):
        (self.root / "src/outside").symlink_to(Path(self.temporary.name) / "secret")
        with self.assertRaisesRegex(ValueError, "regular files"):
            package.archive(Path(self.temporary.name) / "output", 0)

    def test_top_directory_symlinks_are_rejected(self):
        outside = Path(self.temporary.name) / "outside"
        outside.mkdir()
        (outside / "secret").write_text("private")
        shutil.rmtree(self.root / "src")
        (self.root / "src").symlink_to(outside, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "regular files"):
            package.archive(Path(self.temporary.name) / "output", 0)

    def test_outputs_cannot_become_source_inputs(self):
        with self.assertRaisesRegex(ValueError, "outside source input"):
            package.archive(self.root / "src/generated", 0)

    def test_required_inputs_are_checked(self):
        (self.root / "LICENSE").unlink()
        with self.assertRaisesRegex(ValueError, "Required source item"):
            package.archive(Path(self.temporary.name) / "output", 0)


class DebianMetadata(unittest.TestCase):
    def test_manual_and_changelog(self):
        with tempfile.TemporaryDirectory() as temporary:
            stage = Path(temporary)
            package.install_debian_metadata(package.ROOT, stage)
            for source, target in [
                ("clock-with-caldav.1", "man/man1/clock-with-caldav.1.gz"),
                ("changelog", "doc/clock-with-caldav/changelog.Debian.gz"),
            ]:
                payload = (stage / "usr/share" / target).read_bytes()
                self.assertEqual(payload[4:8], bytes(4))
                self.assertEqual(gzip.decompress(payload),
                                 (package.ROOT / "packaging/debian" / source).read_bytes())

    def test_control_stanzas_and_continuations(self):
        source, binary = package.debian_stanzas(
            "Source: demo\nMaintainer: Example <example.invalid>\n\n"
            "Package: demo\nDepends: ${shlibs:Depends},\n extra-runtime\n"
            "Description: first line\n second line\n")
        self.assertEqual(source["Maintainer"], "Example <example.invalid>")
        self.assertEqual(binary["Depends"], "${shlibs:Depends},\nextra-runtime")
        self.assertEqual(binary["Description"], "first line\nsecond line")
        self.assertEqual(package.debian_field("Description", binary["Description"]),
                         "Description: first line\n second line\n")

    def test_invalid_control_continuation_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "continuation"):
            package.debian_stanzas(" orphan\n")


if __name__ == "__main__":
    unittest.main()
