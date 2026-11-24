#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run a client against a private Nextcloud instance in a Linux root filesystem."""
import argparse
import base64
import os
import json
import re
from pathlib import Path
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--rootfs', type=Path, required=True)
    parser.add_argument('--work', type=Path, required=True)
    parser.add_argument('--sdk', type=Path, required=True)
    parser.add_argument('--database', choices=('sqlite', 'mysql'), default='sqlite', help='Database for the private Nextcloud instance')
    parser.add_argument('--timeout', type=int, default=240)
    parser.add_argument('--xvfb', action='store_true', help='Run each client with a private Xvfb display')
    parser.add_argument('--client-rootfs', action='store_true', help='Run the client and EDS in the same private Linux root')
    parser.add_argument('--test-path')
    parser.add_argument('--case', nargs=2, action='append', default=[], metavar=('BINARY', 'TEST_PATH'), help='Run another client case against the same private server')
    parser.add_argument('binary', type=Path)
    args = parser.parse_args()
    work, sdk = args.work.resolve(), args.sdk.resolve()
    if not (sdk / 'occ').is_file() or not (sdk / 'version.php').is_file():
        parser.error('--sdk must contain an unpacked Nextcloud release')
    manifest = json.loads((ROOT / "tests/nextcloud-sdk.json").read_text())
    version = re.search(r"\$OC_VersionString\s*=\s*[\"\']([^\"\']+)", (sdk / "version.php").read_text())
    if version is None or version[1] != manifest["version"]:
        parser.error("SDK version must match tests/nextcloud-sdk.json")
    print("Nextcloud", version[1], "database=" + args.database, flush=True)
    sdk_inside = Path('/work') / sdk.relative_to(work)
    root_command = [sys.executable, '-S', str(ROOT / 'tools/rootfs.py'), '--root', str(args.rootfs.resolve()), '--work', str(work), '--']
    with tempfile.TemporaryDirectory(prefix='cwc-nextcloud-', dir=work) as temporary:
        state = Path(temporary)
        state.chmod(0o700)
        (state / 'config').mkdir(mode=0o700)
        inside = Path('/work') / state.relative_to(work)
        environment = [f'NEXTCLOUD_CONFIG_DIR={inside}/config', 'PHP_CLI_SERVER_WORKERS=4']
        php = root_command + ['/usr/bin/env', *environment, '/usr/bin/php', '-d', 'memory_limit=512M']
        with (state / 'server.log').open('w+') as log:
            def occ(*arguments):
                subprocess.run(php + [str(sdk_inside / 'occ'), *arguments], stdout=log, stderr=log, check=True, timeout=180)
            def dump_logs():
                log.seek(0)
                print(log.read(), file=sys.stderr)
                application_log = state / 'data/nextcloud.log'
                if application_log.is_file():
                    print('Nextcloud application log:', file=sys.stderr)
                    print(application_log.read_text(errors='replace')[-262144:], file=sys.stderr)
            process = [None]
            database = [None]
            lock = threading.Lock()
            with socket.socket() as probe:
                probe.bind(('127.0.0.1', 0))
                port = probe.getsockname()[1]
            base = f'http://127.0.0.1:{port}'
            ready_calendar = base + '/remote.php/dav/calendars/test/personal/'
            calendar = base + '/remote.php/dav/calendars/test/cwc-test/'
            auth = 'Basic ' + base64.b64encode(b'test:calendar-test-password').decode()
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
            def stop():
                if process[0] is not None and process[0].poll() is None:
                    process[0].terminate()
                    try:
                        process[0].wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        process[0].kill()
                        process[0].wait()
            def start():
                if process[0] is None or process[0].poll() is not None:
                    process[0] = subprocess.Popen(php + ['-S', f'127.0.0.1:{port}', '-t', str(sdk_inside)], stdout=log, stderr=log, start_new_session=True)
                deadline = time.monotonic() + 40
                while time.monotonic() < deadline:
                    if process[0].poll() is not None:
                        raise RuntimeError('Nextcloud server exited during startup')
                    try:
                        request = urllib.request.Request(ready_calendar, method='OPTIONS', headers={'Authorization': auth})
                        with opener.open(request, timeout=2) as response:
                            if response.status == 200 and 'calendar-access' in response.headers.get('DAV', ''):
                                return
                    except OSError:
                        time.sleep(.1)
                raise RuntimeError('Nextcloud CalDAV endpoint did not become ready')
            def database_start():
                version = subprocess.check_output(root_command + ['/usr/sbin/mariadbd', '--version'], text=True, timeout=10).strip()
                print(version, flush=True)
                datadir, dbsocket = inside / 'mysql', inside / 'mysql.sock'
                subprocess.run(root_command + ['/usr/bin/mariadb-install-db', '--no-defaults', '--basedir=/usr', '--datadir=' + str(datadir), '--auth-root-authentication-method=normal', '--skip-test-db', '--user=root'], stdout=log, stderr=log, check=True, timeout=60)
                command = root_command + ['/usr/sbin/mariadbd', '--no-defaults', '--user=root', '--datadir=' + str(datadir), '--socket=' + str(dbsocket), '--pid-file=' + str(inside / 'mysql.pid'), '--skip-networking', '--innodb-buffer-pool-size=64M', '--innodb-log-file-size=16M', '--transaction-isolation=READ-COMMITTED', '--character-set-server=utf8mb4', '--collation-server=utf8mb4_general_ci']
                database[0] = subprocess.Popen(command, stdout=log, stderr=log, start_new_session=True)
                deadline = time.monotonic() + 40
                while time.monotonic() < deadline:
                    if database[0].poll() is not None:
                        raise RuntimeError('Private MariaDB exited during startup')
                    if (state / 'mysql.sock').exists():
                        result = subprocess.run(root_command + ['/usr/bin/mariadb', '--no-defaults', '--socket=' + str(dbsocket), '--user=root', '-N', '-e', 'SELECT 1'], stdout=log, stderr=log, timeout=10)
                        if not result.returncode:
                            return 'localhost:' + str(dbsocket)
                    time.sleep(.1)
                raise RuntimeError('Private MariaDB did not become ready')
            def database_stop():
                if database[0] is not None and database[0].poll() is None:
                    try:
                        subprocess.run(root_command + ['/usr/bin/mariadb', '--no-defaults', '--socket=' + str(inside / 'mysql.sock'), '--user=root', '-e', 'SHUTDOWN'], stdout=log, stderr=log, timeout=10)
                        database[0].wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        database[0].kill()
                        database[0].wait()
            class Control(socketserver.StreamRequestHandler):
                def handle(self):
                    try:
                        command = self.rfile.readline().strip()
                        with lock:
                            if command == b'stop':
                                stop()
                            elif command == b'start':
                                start()
                            else:
                                raise ValueError('Unknown control command')
                        self.wfile.write(b'OK\n')
                    except Exception as error:
                        self.wfile.write(('ERROR ' + str(error) + '\n').encode())
            control = None
            thread = None
            try:
                db_arguments = ['--database', args.database]
                if args.database == 'mysql':
                    db_arguments += ['--database-host', database_start(), '--database-name', 'cwc', '--database-user', 'root', '--database-pass', '']
                occ('maintenance:install', *db_arguments, '--admin-user', 'test', '--admin-pass', 'calendar-test-password', '--data-dir', str(inside / 'data'))
                occ('config:system:set', 'trusted_domains', '0', '--value', '127.0.0.1')
                occ('config:system:set', 'overwrite.cli.url', '--value', base)
                occ('config:system:set', 'appstoreenabled', '--type', 'boolean', '--value', 'false')
                start()
                body = b'<C:mkcalendar xmlns:C="urn:ietf:params:xml:ns:caldav" xmlns:D="DAV:"><D:set><D:prop><D:displayname>CWC test</D:displayname><C:supported-calendar-component-set><C:comp name="VEVENT"/><C:comp name="VTODO"/></C:supported-calendar-component-set></D:prop></D:set></C:mkcalendar>'
                request = urllib.request.Request(calendar, data=body, method='MKCALENDAR', headers={'Authorization': auth, 'Content-Type': 'application/xml'})
                with opener.open(request, timeout=20) as response:
                    if response.status != 201:
                        raise RuntimeError('Nextcloud test collection was not created')
                control_path = state / 'control.sock'
                control = socketserver.UnixStreamServer(str(control_path), Control)
                control_path.chmod(0o600)
                thread = threading.Thread(target=control.serve_forever, daemon=True)
                thread.start()
                env = dict(os.environ, CWC_TEST_DAV_URL=calendar, CWC_TEST_DAV_USER='test', CWC_TEST_DAV_PASSWORD='calendar-test-password', CWC_TEST_DAV_CONTROL=str(control_path), CWC_TEST_DAV_PROVIDER='nextcloud')
                cases = [(args.binary, args.test_path), *[(Path(binary), path) for binary, path in args.case]]
                for binary, test_path in cases:
                    command = [str(ROOT / 'tests/run-isolated.sh'), str(ROOT / 'tests/run-with-keyring.sh'), str(binary.resolve())]
                    if args.client_rootfs:
                        binary_inside = Path('/work') / binary.resolve().relative_to(work)
                        private_env = {key: value for key, value in env.items() if key.startswith('CWC_TEST_')}
                        private_env['CWC_TEST_DAV_CONTROL'] = str(inside / 'control.sock')
                        command = root_command + ['/usr/bin/env', *[key + '=' + value for key, value in private_env.items()], '/src/tests/run-isolated.sh', '/src/tests/run-with-keyring.sh', str(binary_inside)]
                        if args.xvfb or 'DISPLAY' in env:
                            first_client = command.index('/src/tests/run-isolated.sh')
                            command[first_client:first_client] = ['/usr/bin/xvfb-run', '-a']
                    elif args.xvfb:
                        command = ['xvfb-run', '-a', *command]
                    if test_path:
                        command += ['-p', test_path]
                    print('Nextcloud client:', binary.name, test_path or '(all)', flush=True)
                    result = subprocess.run(command, env=env, timeout=args.timeout)
                    if result.returncode:
                        dump_logs()
                        return result.returncode
                return 0
            except Exception:
                dump_logs()
                raise
            finally:
                if control is not None:
                    control.shutdown()
                    control.server_close()
                if thread is not None:
                    thread.join(timeout=5)
                stop()
                database_stop()


if __name__ == '__main__':
    raise SystemExit(main())
