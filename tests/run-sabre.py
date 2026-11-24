#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run a client against an isolated, loopback SabreDAV scheduling service."""
import argparse
import base64
import os
from pathlib import Path
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk', type=Path, default=os.environ.get('CWC_TEST_SABRE_SDK'))
    parser.add_argument('--rootfs', type=Path, default=os.environ.get('CWC_TEST_SABRE_ROOT'))
    parser.add_argument('--work', type=Path, default=os.environ.get('CWC_TEST_SABRE_WORK'))
    parser.add_argument('--test-path')
    parser.add_argument('--timeout', type=int, default=180)
    parser.add_argument('binary', type=Path)
    args = parser.parse_args()
    if not args.sdk or not (args.sdk / 'vendor/autoload.php').is_file():
        parser.error('Configure CWC_TEST_SABRE_SDK with the locked SabreDAV test SDK')
    sdk = args.sdk.resolve()
    if (sdk / 'composer.lock').read_bytes() != (ROOT / 'tests/sabre/composer.lock').read_bytes():
        parser.error('Install the SDK from tests/sabre/composer.lock')
    private = args.rootfs is not None
    if private and not args.work:
        parser.error('--work is required with a private root filesystem')
    directory = args.work.resolve() if private else None
    with tempfile.TemporaryDirectory(prefix='cwc-sabre-', dir=directory) as temporary:
        state = Path(temporary)
        with (state / 'server.log').open('w+') as log:
            with socket.socket() as probe:
                probe.bind(('127.0.0.1', 0))
                port = probe.getsockname()[1]
            address = f'127.0.0.1:{port}'
            if private:
                work = args.work.resolve()
                sdk_inside = Path('/work') / sdk.relative_to(work)
                # SQLite state lives in the rootfs private tmpfs; service logs remain in /work.
                state_inside = Path('/tmp/cwc-sabre-state')
                command = [sys.executable, '-S', str(ROOT / 'tools/rootfs.py'),
                           '--root', str(args.rootfs), '--work', str(work), '--',
                           '/bin/sh', '-ec', 'mkdir -p /tmp/cwc-sabre-state; exec "$@"', 'sabre',
                           '/usr/bin/env', f'CWC_SABRE_SDK={sdk_inside}',
                           f'CWC_SABRE_STATE={state_inside}', '/usr/bin/php', '-S', address,
                           '/src/tests/sabre-server.php']
                server_env = dict(os.environ)
            else:
                php = shutil.which('php')
                if not php:
                    parser.error('Install PHP with XML, SQLite, mbstring and curl support')
                command = [php, '-S', address, str(ROOT / 'tests/sabre-server.php')]
                server_env = dict(os.environ, CWC_SABRE_SDK=str(sdk), CWC_SABRE_STATE=str(state))
            process = subprocess.Popen(command, env=server_env, stdout=log, stderr=log, start_new_session=True)
            base = f'http://{address}/'
            auth = 'Basic ' + base64.b64encode(b'test:calendar-test-password').decode()
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
            try:
                until = time.monotonic() + 20
                while time.monotonic() < until:
                    if process.poll() is not None:
                        log.flush(); log.seek(0)
                        raise RuntimeError('SabreDAV fixture exited during startup: ' + log.read())
                    try:
                        request = urllib.request.Request(base + 'calendars/test/work/', method='OPTIONS', headers={'Authorization': auth})
                        with opener.open(request, timeout=1) as response:
                            assert 'calendar-availability' in response.headers.get('DAV', '')
                            break
                    except (OSError, AssertionError):
                        time.sleep(0.05)
                else:
                    log.flush(); log.seek(0)
                    raise RuntimeError('SabreDAV fixture did not become ready: ' + log.read())
                env = dict(os.environ, CWC_TEST_AVAIL_URL=base + 'calendars/test/work/',
                           CWC_TEST_AVAIL_INBOX=base + 'calendars/test/inbox/',
                           CWC_TEST_AVAIL_USER='test', CWC_TEST_AVAIL_PASSWORD='calendar-test-password')
                binary = args.binary.resolve()
                command = [str(ROOT / 'tests/run-isolated.sh'), str(ROOT / 'tests/run-with-keyring.sh'), str(binary)]
                if args.test_path:
                    command += ['-p', args.test_path]
                result = subprocess.run(command, env=env, timeout=args.timeout)
                if result.returncode:
                    log.seek(0)
                    print(log.read(), file=sys.stderr)
                return result.returncode
            except Exception:
                log.seek(0)
                print(log.read(), file=sys.stderr)
                raise
            finally:
                if process.poll() is None:
                    os.killpg(process.pid, signal.SIGTERM)
                    try:
                        process.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        os.killpg(process.pid, signal.SIGKILL)
                        process.wait()


if __name__ == '__main__':
    raise SystemExit(main())
