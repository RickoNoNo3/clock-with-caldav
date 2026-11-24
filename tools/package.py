#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Export deterministic source archives and build local deb/rpm packages."""
import argparse
import contextlib
import hashlib
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE_ITEMS = ("AUTHORS", "COPYING.GPL-2", "COPYING.LGPL-2.1",
                "LICENSE", "PLAN.md", "meson.build",
                "common", "data", "docs", "packaging", "po", "src", "tests", "tools")


def version():
    found = re.search(r"version:\s*'([0-9][0-9A-Za-z.+-]*)'", (ROOT / "meson.build").read_text())
    if not found:
        raise ValueError("meson.build must define a literal project version")
    return found[1]


def source_files():
    result = []
    for item in SOURCE_ITEMS:
        top = ROOT / item
        if top.is_symlink():
            raise ValueError("Source exports require regular files: " + item)
        if not top.exists():
            raise ValueError("Required source item is missing: " + item)
        for path in sorted(top.rglob("*")) if top.is_dir() else [top]:
            relative = path.relative_to(ROOT)
            if {"__pycache__", ".git", ".hg", ".svn"}.intersection(relative.parts) or path.suffix in (".pyc", ".mo", ".swp"):
                continue
            if path.is_symlink():
                raise ValueError("Source exports require regular files: " + str(relative))
            if path.is_file():
                if path.suffix == ".md" and relative.as_posix() != "PLAN.md":
                    raise ValueError("Only PLAN.md may be included as Markdown: " + str(relative))
                result.append((relative.as_posix(), path))
    return sorted(result)


def archive(output, epoch):
    name = "clock-with-caldav-" + version()
    output = output.resolve()
    if output == ROOT or any((ROOT / item).is_dir() and ((ROOT / item) == output or (ROOT / item) in output.parents) for item in SOURCE_ITEMS):
        raise ValueError("Output must be outside source input directories")
    output.mkdir(parents=True, exist_ok=True)
    target = output / (name + ".tar.xz")
    files = [(relative, path.read_bytes(), 0o755 if path.stat().st_mode & 0o111 else 0o644)
             for relative, path in source_files()]
    manifest = "".join(hashlib.sha256(data).hexdigest() + "  " + relative + "\n"
                       for relative, data, mode in files).encode()
    with tempfile.NamedTemporaryFile(dir=output, delete=False) as temporary:
        temp = Path(temporary.name)
    try:
        with tarfile.open(temp, "w:xz", format=tarfile.PAX_FORMAT) as bundle:
            for relative, data, mode in files:
                entry = tarfile.TarInfo(name + "/" + relative)
                entry.size = len(data)
                entry.mode = mode
                entry.mtime = epoch
                bundle.addfile(entry, io.BytesIO(data))
            entry = tarfile.TarInfo(name + "/SOURCE-MANIFEST.sha256")
            entry.size = len(manifest)
            entry.mode = 0o644
            entry.mtime = epoch
            bundle.addfile(entry, io.BytesIO(manifest))
        os.replace(temp, target)
        target.chmod(0o644)
    finally:
        temp.unlink(missing_ok=True)
    checksum = hashlib.sha256(target.read_bytes()).hexdigest()
    target.with_name(target.name + ".sha256").write_text(checksum + "  " + target.name + "\n")
    return target


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=("source", "deb", "rpm"))
    parser.add_argument("--output", type=Path, default=ROOT / "dist")
    parser.add_argument("--keep-work", action="store_true", help="retain the package build tree for inspection")
    parser.add_argument("--epoch", type=int, default=int(os.environ.get("SOURCE_DATE_EPOCH", "0")))
    args = parser.parse_args()
    if args.epoch < 0:
        parser.error("epoch must be nonnegative")
    project_version = version()
    if args.kind == "deb":
        release = re.search(r"\(([^)]+)\)", (ROOT / "packaging/debian/changelog").read_text())
        if not release or release[1].rsplit("-", 1)[0] != project_version:
            parser.error("Debian changelog version must match meson.build")
    if args.kind == "rpm":
        release = re.search(r"^Version:\s+(\S+)", (ROOT / "packaging/rpm/clock-with-caldav.spec").read_text(), re.M)
        if not release or release[1] != project_version:
            parser.error("RPM spec version must match meson.build")
    output = args.output.resolve()
    source = archive(output, args.epoch)
    print(source, flush=True)
    env = dict(os.environ, SOURCE_DATE_EPOCH=str(args.epoch))
    if args.kind == "source":
        return
    if args.keep_work:
        temporary = tempfile.mkdtemp(prefix="cwc-package-", dir=output)
        print("Build work:", temporary, flush=True)
        context = contextlib.nullcontext(temporary)
    else:
        context = tempfile.TemporaryDirectory(prefix="cwc-package-", dir=output)
    with context as temp:
        work = Path(temp)
        if args.kind == "deb":
            with tarfile.open(source) as bundle:
                # This archive contains only regular files created above.
                bundle.extractall(work)
            tree = work / ("clock-with-caldav-" + version())
            shutil.copytree(tree / "packaging/debian", tree / "debian")
            subprocess.run(["dpkg-buildpackage", "-us", "-uc", "-b"], cwd=tree, env=env, check=True)
            for path in work.iterdir():
                if path.is_file():
                    shutil.copy2(path, output / path.name)
        else:
            for directory in ("SOURCES", "SPECS", "BUILD", "BUILDROOT", "RPMS", "SRPMS"):
                (work / directory).mkdir()
            shutil.copy2(source, work / "SOURCES" / source.name)
            spec = ROOT / "packaging/rpm/clock-with-caldav.spec"
            subprocess.run(["rpmbuild", "-ba", "--define", "_topdir " + str(work), str(spec)], env=env, check=True)
            for path in work.rglob("*.rpm"):
                shutil.copy2(path, output / path.name)


if __name__ == "__main__":
    main()
