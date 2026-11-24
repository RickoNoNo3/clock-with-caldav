#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run a client against an initialized DAViCal instance in a private rootfs."""
import argparse
import base64
import http.client
import os
from pathlib import Path
import socket
import socketserver
import subprocess
import sys
import threading
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--rootfs', type=Path, required=True)
    parser.add_argument('--work', type=Path, required=True)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--test-path')
    parser.add_argument('--user', default='admin')
    parser.add_argument('--provider', default='davical')
    parser.add_argument('--password', required=True)
    parser.add_argument('--collection')
    parser.add_argument('--host', default='127.0.0.1')
    parser.add_argument('--http-port', type=int, default=18080)
    parser.add_argument('--db-port', type=int, default=55432)
    parser.add_argument('--uid', type=int, default=1000)
    parser.add_argument('--gid', type=int, default=1000)
    args = parser.parse_args()
    if args.collection is None:
        args.collection = f'/davical/caldav.php/admin/cwc-{uuid.uuid4().hex}/'
    rootfs, work = args.rootfs.resolve(), args.work.resolve()
    binary = args.binary.resolve()
    if not (rootfs / 'etc/davical/config.php').is_file() or not (work / 'pgdata/PG_VERSION').is_file():
        parser.error('rootfs must contain DAViCal configuration and work must contain an initialized PostgreSQL cluster')
    if not binary.is_file():
        parser.error('--binary must name a built test executable')

    work.mkdir(parents=True, exist_ok=True)
    root_command = [sys.executable, '-S', str(ROOT / 'tools/rootfs.py'), '--root', str(rootfs), '--work', str(work),
                    '--uid', str(args.uid), '--gid', str(args.gid), '--home', '/work', '--']
    logs = work / 'davical-validation'
    logs.mkdir(exist_ok=True)
    pg_log = (logs / 'postgres.log').open('ab', buffering=0)
    http_log = (logs / 'php.log').open('ab', buffering=0)
    pg = None
    php = None

    def launch_postgres():
        nonlocal pg
        if pg is not None and pg.poll() is None:
            return
        pg = subprocess.Popen(root_command + ['/usr/lib/postgresql/14/bin/postgres', '-D', '/work/pgdata',
                             '-c', 'listen_addresses=127.0.0.1', '-c', f'port={args.db_port}',
                             '-c', 'unix_socket_directories=/work/pgsocket'], stdout=pg_log, stderr=pg_log)
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            if pg.poll() is not None:
                raise RuntimeError(f'PostgreSQL exited with status {pg.returncode}; see {logs / "postgres.log"}')
            try:
                with socket.create_connection((args.host, args.db_port), timeout=0.2):
                    return
            except OSError:
                time.sleep(0.1)
        raise RuntimeError('PostgreSQL did not accept local connections')

    def stop_postgres():
        nonlocal pg
        if pg is not None and pg.poll() is None:
            pg.terminate()
            try:
                pg.wait(timeout=8)
            except subprocess.TimeoutExpired:
                pg.kill()
                pg.wait()
        pg = None

    def start_http():
        nonlocal php
        if php is not None and php.poll() is None:
            return
        php = subprocess.Popen(root_command + ['/usr/bin/php', '-S', f'{args.host}:{args.http_port}',
                             '-t', '/usr/share/davical/htdocs', '/work/router.php'], stdout=http_log, stderr=http_log)
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            if php.poll() is not None:
                raise RuntimeError(f'DAViCal PHP server exited with status {php.returncode}; see {logs / "php.log"}')
            try:
                connection = http.client.HTTPConnection(args.host, args.http_port, timeout=0.5)
                connection.request('OPTIONS', args.collection)
                response = connection.getresponse()
                response.read()
                connection.close()
                return
            except OSError:
                time.sleep(0.1)
        raise RuntimeError('DAViCal did not accept local HTTP requests')

    def stop_http():
        nonlocal php
        if php is not None and php.poll() is None:
            php.terminate()
            try:
                php.wait(timeout=5)
            except subprocess.TimeoutExpired:
                php.kill()
                php.wait()
        php = None

    def create_collection():
        connection = http.client.HTTPConnection(args.host, args.http_port, timeout=10)
        credentials = base64.b64encode(f'{args.user}:{args.password}'.encode()).decode()
        body = (b'<C:mkcalendar xmlns:C="urn:ietf:params:xml:ns:caldav" xmlns:D="DAV:">'
                b'<D:set><D:prop><D:displayname>Clock with CalDAV test</D:displayname>'
                b'<C:supported-calendar-component-set><C:comp name="VEVENT"/>'
                b'<C:comp name="VTODO"/><C:comp name="VJOURNAL"/></C:supported-calendar-component-set>'
                b'</D:prop></D:set></C:mkcalendar>')
        connection.request('MKCALENDAR', args.collection, body=body,
                           headers={'Authorization': 'Basic ' + credentials, 'Content-Type': 'application/xml'})
        response = connection.getresponse()
        response.read()
        connection.close()
        if response.status != 201:
            raise RuntimeError(f'Could not create isolated DAViCal test calendar: HTTP {response.status}')

    class Control(socketserver.StreamRequestHandler):
        def handle(self):
            command = self.rfile.readline().strip().decode('ascii', errors='strict')
            try:
                if command == 'stop':
                    stop_http()
                elif command == 'start':
                    start_http()
                else:
                    raise ValueError('Unknown DAViCal control command')
                self.wfile.write(b'OK\n')
            except Exception as error:
                self.wfile.write(('ERROR ' + str(error) + '\n').encode())

    control_path = work / 'davical-control.sock'
    control_path.unlink(missing_ok=True)
    server = socketserver.UnixStreamServer(str(control_path), Control)
    control_path.chmod(0o600)
    control_thread = threading.Thread(target=server.serve_forever, daemon=True)
    control_thread.start()
    try:
        launch_postgres()
        start_http()
        create_collection()
        env = dict(os.environ, CWC_TEST_DAV_URL=f'http://{args.host}:{args.http_port}{args.collection}',
                   CWC_TEST_DAV_USER=args.user, CWC_TEST_DAV_PASSWORD=args.password,
                   CWC_TEST_DAV_PROVIDER=args.provider,
                   CWC_TEST_DAV_CONTROL=str(control_path))
        command = [str(ROOT / 'tests/run-isolated.sh'), str(ROOT / 'tests/run-with-keyring.sh'), str(binary)]
        if args.test_path:
            command += ['-p', args.test_path]
        print(f'DAViCal {args.user}@{args.host}:{args.http_port}{args.collection}', flush=True)
        return subprocess.run(command, env=env, timeout=300).returncode
    finally:
        server.shutdown()
        server.server_close()
        control_thread.join(timeout=5)
        control_path.unlink(missing_ok=True)
        stop_http()
        stop_postgres()
        pg_log.close()
        http_log.close()


if __name__ == '__main__':
    raise SystemExit(main())
