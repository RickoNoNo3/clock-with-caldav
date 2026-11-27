#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Prepare unsigned PPA sources from an immutable upstream release archive."""
import argparse
from datetime import datetime, timezone
from email.utils import format_datetime
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import tarfile
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
SUITES = {'jammy': '22.04', 'noble': '24.04', 'resolute': '26.04'}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def upstream(archive):
    with tarfile.open(archive) as bundle:
        members = bundle.getmembers()
        roots = {PurePosixPath(item.name).parts[0] for item in members if item.name}
        if len(roots) != 1:
            raise ValueError('Release archive must contain one project directory')
        directory = roots.pop()
        match = re.fullmatch(r'clock-with-caldav-([0-9][0-9A-Za-z.+-]*)', directory)
        if not match:
            raise ValueError('Release directory must declare the project version')
        for item in members:
            path = PurePosixPath(item.name)
            if path.is_absolute() or '..' in path.parts or not item.isfile():
                raise ValueError('Release archive must contain only safe regular files')
        project = bundle.extractfile(directory + '/meson.build').read().decode()
        version = re.search(r"version:\s*'([^']+)'", project)
        if not version or version[1] != match[1]:
            raise ValueError('Release directory and Meson versions must agree')
        return directory, match[1]


def prepare(archive, output, name, email, revision, suites, epoch):
    archive, output = archive.resolve(), output.resolve()
    if not archive.name.endswith('.tar.xz'):
        raise ValueError('The release archive must use .tar.xz compression')
    original_digest = digest(archive)
    directory, version = upstream(archive)
    for tool in ('dpkg-buildpackage', 'dpkg-source', 'dpkg-genbuildinfo'):
        if not shutil.which(tool):
            raise ValueError('Install dpkg-dev to provide ' + tool)
    identity = name + ' <' + email + '>'
    timestamp = format_datetime(datetime.fromtimestamp(epoch, timezone.utc))
    for suite in suites:
        destination = output / suite
        destination.mkdir(parents=True, exist_ok=True)
        orig_name = 'clock-with-caldav_' + version + '.orig.tar.xz'
        existing = destination / orig_name
        if existing.exists() and digest(existing) != original_digest:
            raise ValueError('An archive with different bytes already uses this upstream version: ' + str(existing))
        package_version = version + '-1~ppa' + str(revision) + '~ubuntu' + SUITES[suite]
        with tempfile.TemporaryDirectory(prefix='ppa-source-', dir=destination) as temporary:
            work = Path(temporary)
            with tarfile.open(archive) as bundle:
                bundle.extractall(work)
            tree = work / directory
            # Debian metadata is an upload-specific overlay; upstream bytes stay fixed.
            shutil.copytree(ROOT / 'packaging/debian', tree / 'debian')
            patches = ROOT / 'packaging/ppa-patches' / version
            if patches.is_dir():
                shutil.copytree(patches, tree / 'debian/patches')
            control = tree / 'debian/control'
            text = control.read_text()
            control.write_text(re.sub(r'^Maintainer: .*$', 'Maintainer: ' + identity, text, count=1, flags=re.M))
            changelog = ('clock-with-caldav (' + package_version + ') ' + suite + '; urgency=medium\n\n'
                         '  * Package Clock with CalDAV for Ubuntu ' + SUITES[suite] + '.\n\n'
                         ' -- ' + identity + '  ' + timestamp + '\n')
            (tree / 'debian/changelog').write_text(changelog)
            shutil.copy2(archive, work / orig_name)
            env = dict(os.environ, SOURCE_DATE_EPOCH=str(epoch))
            log = destination / 'prepare.log'
            with log.open('w') as stream:
                subprocess.run(['dpkg-buildpackage', '-S', '-us', '-uc', '-nc', '-d', '-sa'],
                               cwd=tree, env=env, stdout=stream, stderr=subprocess.STDOUT, check=True)
            artifacts = [path for path in work.iterdir() if path.is_file()]
            required = {orig_name, 'clock-with-caldav_' + package_version + '.dsc',
                        'clock-with-caldav_' + package_version + '_source.changes',
                        'clock-with-caldav_' + package_version + '_source.buildinfo'}
            if not required.issubset({path.name for path in artifacts}):
                raise ValueError('Source build did not produce a complete upload set; inspect ' + str(log))
            for path in artifacts:
                shutil.copy2(path, destination / path.name)
            manifest = ''.join(digest(path) + '  ' + path.name + '\n'
                               for path in sorted(destination.iterdir())
                               if path.is_file() and path.name not in ('SHA256SUMS', 'prepare.log'))
            (destination / 'SHA256SUMS').write_text(manifest)
        if digest(archive) != original_digest:
            raise ValueError('The upstream release archive changed during preparation')
        print('Unsigned PPA upload set: ' + str(destination / ('clock-with-caldav_' + package_version + '_source.changes')), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('archive', type=Path, help='published clock-with-caldav-VERSION.tar.xz')
    parser.add_argument('--output', type=Path, default=ROOT / 'dist/launchpad')
    parser.add_argument('--name', required=True, help='public packaging name matching the Launchpad signing identity')
    parser.add_argument('--email', required=True, help='public packaging email matching the Launchpad signing identity')
    parser.add_argument('--ppa-revision', type=int, default=1, help='positive upload revision; increment after accepted uploads')
    parser.add_argument('--suites', nargs='+', choices=SUITES, default=list(SUITES))
    parser.add_argument('--epoch', type=int, default=int(os.environ.get('SOURCE_DATE_EPOCH', str(int(time.time())))))
    args = parser.parse_args()
    if args.ppa_revision < 1 or args.epoch < 0:
        parser.error('PPA revision must be positive and epoch must be nonnegative')
    if not args.name.strip() or any(character in args.name for character in '<>\r\n'):
        parser.error('Name must be a nonempty public name without angle brackets or line breaks')
    if not re.fullmatch(r'[^\s<>@]+@[^\s<>@]+\.[^\s<>@]+', args.email):
        parser.error('Email must be a valid public packaging address')
    prepare(args.archive, args.output, args.name.strip(), args.email, args.ppa_revision,
            list(dict.fromkeys(args.suites)), args.epoch)


if __name__ == '__main__':
    main()
