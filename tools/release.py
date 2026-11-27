#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Prepare native package builds and deterministic AUR release recipes."""
import argparse
import hashlib
import importlib.util
import os
import platform
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('cwc_package', ROOT / 'tools/package.py')
package = importlib.util.module_from_spec(spec)
spec.loader.exec_module(package)


def run(*args, **kwargs):
    return subprocess.run(list(map(str, args)), check=True, **kwargs)


def recipes(source, output):
    source = source.resolve()
    digest = hashlib.sha256(source.read_bytes()).hexdigest()
    version = package.version()
    if source.name != f'clock-with-caldav-{version}.tar.xz':
        raise ValueError('Source archive version must match meson.build')
    output.mkdir(parents=True, exist_ok=True)
    recipe = (ROOT / 'packaging/arch/PKGBUILD.in').read_text().replace('@VERSION@', version).replace('@SHA256@', digest)
    (output / 'PKGBUILD').write_text(recipe)
    # Generate SRCINFO with the same parser used by makepkg, when available.
    if shutil.which('makepkg') and os.getuid() != 0:
        info = subprocess.check_output(['makepkg', '--printsrcinfo'], cwd=output, text=True)
    else:
        info = f'pkgbase = clock-with-caldav\n\tpkgdesc = GTK 3 calendar and Xfce panel clock with CalDAV\n\tpkgver = {version}\n\tpkgrel = 1\n\turl = https://github.com/RickoNoNo3/clock-with-caldav\n\tarch = x86_64\n'
        for key in ('license', 'makedepends', 'checkdepends', 'depends', 'optdepends'):
            match = re.search(r'^' + key + r'=\((.*)\)$', recipe, re.M)
            for value in re.findall(r"'([^']*)'", match[1]):
                info += f'\t{key} = {value}\n'
        info += f'\tsource = clock-with-caldav-{version}.tar.xz::https://github.com/RickoNoNo3/clock-with-caldav/releases/download/v{version}/clock-with-caldav-{version}.tar.xz\n\tsha256sums = {digest}\n\npkgname = clock-with-caldav\n'
    (output / '.SRCINFO').write_text(info)
    shutil.copy2(ROOT / 'packaging/arch/LICENSE', output / 'LICENSE')
    return output


def checksums(directory):
    rows = []
    for path in sorted(directory.iterdir()):
        if path.is_file() and path.name != 'SHA256SUMS' and not path.name.endswith('.sha256'):
            rows.append(hashlib.sha256(path.read_bytes()).hexdigest() + '  ' + path.name)
    (directory / 'SHA256SUMS').write_text('\n'.join(rows) + '\n')


def build(kind, target, output, sdk=None):
    output = output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    epoch = os.environ.get('SOURCE_DATE_EPOCH', '0')
    if kind == 'deb':
        source = package.archive(output, int(epoch))
        # Target metadata belongs to a private source tree. The checkout and
        # canonical source archive retain identical contents across targets.
        with tempfile.TemporaryDirectory(prefix='cwc-release-', dir=output) as temporary:
            work = Path(temporary)
            with tarfile.open(source) as bundle:
                bundle.extractall(work)
            tree = work / ('clock-with-caldav-' + package.version())
            changelog = tree / 'packaging/debian/changelog'
            text = changelog.read_text()
            release = package.debian_version()
            changelog.write_text(text.replace(f'({release})', f'({release}+{target})', 1))
            command = ['python3', tree / 'tools/package.py', 'deb', '--output', work / 'binary', '--deb-backend', 'direct']
            if sdk:
                command += ['--sdk', sdk.resolve()]
            run(*command)
            for path in (work / 'binary').iterdir():
                if path.name.endswith(('.deb', '.deb.sha256')):
                    shutil.copy2(path, output / path.name)
    elif kind == 'rpm':
        source = package.archive(output, int(epoch))
        top = output / 'rpmbuild'
        for name in ('SOURCES', 'SPECS', 'BUILD', 'BUILDROOT', 'RPMS', 'SRPMS'):
            (top / name).mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, top / 'SOURCES' / source.name)
        dist = '.fc' + target.removeprefix('fedora')
        run('rpmbuild', '-ba', '--define', '_topdir ' + str(top), '--define', 'dist ' + dist, ROOT / 'packaging/rpm/clock-with-caldav.spec')
        for path in (top / 'RPMS').rglob('clock-with-caldav-[0-9]*.rpm'):
            shutil.copy2(path, output / path.name)
        # The SRPM is architecture-independent; publish one copy.
        if platform.machine() == 'x86_64':
            for path in (top / 'SRPMS').rglob('*.rpm'):
                shutil.copy2(path, output / path.name)
        shutil.rmtree(top)
    elif kind == 'arch':
        source = package.archive(output, int(epoch))
        recipe = recipes(source, output / 'aur')
        shutil.copy2(source, recipe / source.name)
        if os.getuid() == 0:
            run('useradd', '--create-home', 'package-builder')
            run('chown', '-R', 'package-builder:package-builder', recipe)
            run('runuser', '-u', 'package-builder', '--', 'makepkg', '--cleanbuild', '--force', cwd=recipe)
        else:
            run('makepkg', '--cleanbuild', '--force', cwd=recipe)
        for path in recipe.glob('clock-with-caldav-[0-9]*.pkg.tar.zst'):
            shutil.copy2(path, output / path.name)
    else:
        raise ValueError('Unknown native package kind')
    checksums(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    recipe = sub.add_parser('recipes')
    recipe.add_argument('source', type=Path)
    recipe.add_argument('--output', type=Path, default=ROOT / 'dist/aur')
    binary = sub.add_parser('build')
    binary.add_argument('kind', choices=['deb', 'rpm', 'arch'])
    binary.add_argument('--target', required=True)
    binary.add_argument('--sdk', type=Path, help='prepared SDK for local DEB builds')
    binary.add_argument('--output', type=Path, default=ROOT / 'dist')
    sums = sub.add_parser('checksums')
    sums.add_argument('directory', type=Path)
    args = parser.parse_args()
    if args.command == 'recipes':
        recipes(args.source, args.output)
    elif args.command == 'build':
        if not re.fullmatch(r'[a-z0-9][a-z0-9.]*', args.target):
            parser.error('Target must use lowercase letters, digits and dots')
        build(args.kind, args.target, args.output, args.sdk)
    else:
        checksums(args.directory)


if __name__ == '__main__':
    main()
