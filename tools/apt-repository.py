#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build a signed Debian repository from verified native release packages."""
import argparse
from datetime import datetime, timezone
from email.utils import format_datetime
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

PACKAGE = 'clock-with-caldav'
SUITES = {'bookworm': 'debian12', 'trixie': 'debian13'}
ARCHITECTURES = ('amd64', 'arm64')
FILENAME = re.compile(r'^clock-with-caldav_([0-9][0-9A-Za-z.+:~\-]*\+(debian12|debian13))_(amd64|arm64)\.deb$')


def sha256(path):
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


def run(*arguments, cwd=None):
    result = subprocess.run(list(map(str, arguments)), cwd=cwd, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, check=False)
    if result.returncode:
        message = result.stderr.decode('utf-8', errors='replace').strip()
        raise ValueError(f'{arguments[0]} failed: {message}')
    return result.stdout


def read_manifest(path):
    if path.is_symlink() or not path.is_file():
        raise ValueError('Input must include a regular SHA256SUMS release manifest')
    entries = {}
    for line in path.read_text(encoding='utf-8').splitlines():
        if not line.strip():
            continue
        match = re.fullmatch(r'([0-9a-fA-F]{64}) [ *](.+)', line)
        if not match:
            raise ValueError('Invalid SHA256SUMS record')
        digest, name = match.groups()
        if Path(name).name != name or '\\' in name or name in ('.', '..'):
            raise ValueError('Release manifest filenames must be flat paths')
        if name in entries:
            raise ValueError('Duplicate filename in SHA256SUMS: ' + name)
        entries[name] = digest.lower()
    return entries


def release_packages(input_directory):
    input_directory = input_directory.resolve()
    manifest_path = input_directory / 'SHA256SUMS'
    manifest = read_manifest(manifest_path)
    packages = {}
    versions = set()
    candidates = sorted(input_directory.glob('*.deb'))
    if len(candidates) != len(SUITES) * len(ARCHITECTURES):
        raise ValueError('Input must contain exactly the four Debian 12/13 amd64/arm64 DEBs')
    for path in candidates:
        match = FILENAME.fullmatch(path.name)
        if not match or path.is_symlink() or not path.is_file():
            raise ValueError('Unsupported release package filename: ' + path.name)
        version, target, architecture = match.groups()
        suite = next(suite for suite, value in SUITES.items() if value == target)
        if manifest.get(path.name) != sha256(path):
            raise ValueError('Release checksum mismatch: ' + path.name)
        metadata = {}
        text = run('dpkg-deb', '--field', path, 'Package', 'Version', 'Architecture').decode('utf-8')
        for line in text.splitlines():
            key, separator, value = line.partition(': ')
            if not separator or key in metadata:
                raise ValueError('Invalid DEB identity fields: ' + path.name)
            metadata[key] = value
        if metadata != {'Package': PACKAGE, 'Version': version, 'Architecture': architecture}:
            raise ValueError('DEB identity does not match its filename: ' + path.name)
        identity = (suite, architecture)
        if identity in packages:
            raise ValueError('Duplicate suite/architecture package: ' + path.name)
        packages[identity] = path
        versions.add(version.removesuffix('+' + target))
    if set(packages) != {(suite, arch) for suite in SUITES for arch in ARCHITECTURES}:
        raise ValueError('Missing a Debian suite or architecture')
    if len(versions) != 1:
        raise ValueError('All four packages must belong to the same release version')
    return packages, versions.pop(), sha256(manifest_path)


def write_gzip(path, payload):
    data = io.BytesIO()
    with gzip.GzipFile(filename='', fileobj=data, mode='wb', mtime=0) as stream:
        stream.write(payload)
    path.write_bytes(data.getvalue())


def sign_repository(apt, fingerprint):
    key = run('gpg', '--batch', '--armor', '--export', fingerprint)
    if not key.startswith(b'-----BEGIN PGP PUBLIC KEY BLOCK-----'):
        raise ValueError('The selected signing key has no exportable public certificate')
    (apt / 'key.asc').write_bytes(key)
    for suite in SUITES:
        directory = apt / 'dists' / suite
        release = directory / 'Release'
        run('gpg', '--batch', '--yes', '--local-user', fingerprint, '--digest-algo', 'SHA256',
            '--armor', '--detach-sign', '--output', directory / 'Release.gpg', release)
        run('gpg', '--batch', '--yes', '--local-user', fingerprint, '--digest-algo', 'SHA256',
            '--clearsign', '--output', directory / 'InRelease', release)
        run('gpg', '--batch', '--verify', directory / 'Release.gpg', release)
        run('gpg', '--batch', '--verify', directory / 'InRelease')


def build_repository(input_directory, output, signing_key=None, unsigned=False):
    if bool(signing_key) == bool(unsigned):
        raise ValueError('Choose a full signing-key fingerprint or explicit --unsigned staging mode')
    if signing_key and not re.fullmatch(r'(?:[0-9A-Fa-f]{40}|[0-9A-Fa-f]{64})', signing_key):
        raise ValueError('Signing key must be a full 40- or 64-digit fingerprint')
    if output.is_symlink():
        raise ValueError('Output must be a regular directory')
    input_directory, output = input_directory.resolve(), output.resolve()
    if input_directory == output or input_directory in output.parents or output in input_directory.parents:
        raise ValueError('Input and output directories must be separate')
    if output.exists() and (not output.is_dir() or any(output.iterdir())):
        raise ValueError('Output must be absent or empty; choose a fresh staging directory')
    packages, version, manifest_digest = release_packages(input_directory)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.cwc-apt-', dir=output.parent) as temporary:
        site = Path(temporary) / 'site'
        apt = site / 'apt'
        apt.mkdir(parents=True)
        (site / '.nojekyll').touch()
        for (suite, architecture), source in packages.items():
            destination = apt / 'pool' / suite / 'main' / 'c' / PACKAGE / source.name
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, destination)
        for suite in SUITES:
            records = []
            for architecture in ARCHITECTURES:
                directory = apt / 'dists' / suite / 'main' / ('binary-' + architecture)
                directory.mkdir(parents=True)
                index = run('dpkg-scanpackages', '--arch', architecture, '--multiversion',
                            'pool/' + suite, '/dev/null', cwd=apt)
                if not index.strip():
                    raise ValueError('Empty package index for ' + suite + '/' + architecture)
                (directory / 'Packages').write_bytes(index)
                write_gzip(directory / 'Packages.gz', index)
                by_hash = directory / 'by-hash' / 'SHA256'
                by_hash.mkdir(parents=True)
                for name in ('Packages', 'Packages.gz'):
                    path = directory / name
                    digest = sha256(path)
                    shutil.copyfile(path, by_hash / digest)
                    relative = path.relative_to(apt / 'dists' / suite).as_posix()
                    records.append(f' {digest} {path.stat().st_size:16d} {relative}')
            fields = [
                'Origin: Clock with CalDAV', 'Label: Clock with CalDAV',
                'Suite: ' + suite, 'Codename: ' + suite,
                'Date: ' + format_datetime(datetime.now(timezone.utc), usegmt=True),
                'Architectures: ' + ' '.join(ARCHITECTURES), 'Components: main',
                'Description: Clock with CalDAV native Debian packages',
                'Acquire-By-Hash: yes', 'SHA256:', *records, '',
            ]
            (apt / 'dists' / suite / 'Release').write_text('\n'.join(fields), encoding='utf-8')
        if signing_key:
            sign_repository(apt, signing_key)
        else:
            (apt / 'UNSIGNED').write_text(
                'Unsigned repository staging output. Sign before deployment.\n'
                'Regenerate with --signing-key FULL_FINGERPRINT.\n', encoding='utf-8')
        metadata = {
            'format': 1, 'package': PACKAGE, 'version': version,
            'signed': bool(signing_key), 'signing_key': signing_key.upper() if signing_key else None,
            'suites': SUITES, 'architectures': list(ARCHITECTURES),
            'source_manifest_sha256': manifest_digest,
        }
        (apt / 'repository.json').write_text(json.dumps(metadata, indent=2) + '\n', encoding='utf-8')
        for path in site.rglob('*'):
            path.chmod(0o755 if path.is_dir() else 0o644)
        site.chmod(0o755)
        if output.exists():
            output.rmdir()
        os.replace(site, output)
    return metadata


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input-dir', required=True, type=Path,
                        help='four official Debian DEBs and their release SHA256SUMS')
    parser.add_argument('--output', required=True, type=Path,
                        help='fresh site directory; repository content is placed under apt/')
    signing = parser.add_mutually_exclusive_group(required=True)
    signing.add_argument('--signing-key', help='full fingerprint of a local GPG signing key')
    signing.add_argument('--unsigned', action='store_true', help='prepare marked staging output without deployment')
    args = parser.parse_args()
    try:
        metadata = build_repository(args.input_dir, args.output, args.signing_key, args.unsigned)
    except (OSError, ValueError) as error:
        parser.exit(1, str(error) + '\n')
    state = 'Signed repository' if metadata['signed'] else 'UNSIGNED staging repository; signing is required before deployment'
    print(state + ': ' + str(args.output.resolve()))


if __name__ == '__main__':
    main()
