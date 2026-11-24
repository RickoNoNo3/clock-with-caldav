#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Real CalDAV integration, with a temporary server and isolated EDS session."""
import argparse
import base64
import os
from pathlib import Path
import socket
import socketserver
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

START_TIMEOUT = 60

def wait_ready(process, port, log, phase):
    started = time.monotonic()
    deadline = started + START_TIMEOUT
    while time.monotonic() < deadline:
        if process.poll() is not None:
            log.flush()
            log.seek(0)
            raise RuntimeError(f"Radicale {phase} exited ({process.returncode}): " + log.read())
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=.2):
                pass
            print(f"Radicale {phase} ready after {time.monotonic() - started:.2f}s", file=sys.stderr, flush=True)
            return
        except OSError:
            time.sleep(.05)
    log.flush()
    log.seek(0)
    raise RuntimeError(f"Radicale {phase} timed out after {time.monotonic() - started:.2f}s (process alive): " + log.read())

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    parser.add_argument("--tls", action="store_true")
    parser.add_argument("--proxy-pac",action="store_true",help="Use real HTTP and file PAC scripts in a private session")
    parser.add_argument("--proxy-tls",action="store_true",help="Use HTTPS through a private CONNECT tunnel")
    parser.add_argument("--proxy",action="store_true",help="Route a private unresolvable origin through a loopback HTTP proxy")
    parser.add_argument("--managed", action="store_true", help="Expose a private managed-attachment adapter")
    parser.add_argument("--control", action="store_true", help="Enable private stop/start control for recovery tests")
    parser.add_argument("--test-path")
    parser.add_argument("--timeout", type=int, help="Integration process timeout in seconds")
    args = parser.parse_args()
    if args.proxy_pac:
        args.proxy=True
    if args.proxy_tls and (args.proxy or args.managed):
        parser.error("CONNECT fixture requires its own private TLS origin")
    if args.proxy_tls:
        args.tls=True
    if args.proxy and (args.tls or args.managed):
        parser.error("The proxy fixture requires HTTP with no managed adapter")
    with tempfile.TemporaryDirectory(prefix="cwc-radicale-") as tmp:
        root = Path(tmp)
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        config = root / "config"
        rights = root / "rights"
        rights.write_text("[readonly]\nuser: readonly\ncollection: .*\npermissions: Rr\n[test]\nuser: test\ncollection: .*\npermissions: RrWw\n")
        users = root / "users"
        users.write_text("test:calendar-test-password\nreadonly:calendar-test-password\n")
        config.write_text(f"[server]\nhosts = 127.0.0.1:{port}\n[auth]\ntype = htpasswd\nhtpasswd_filename = {users}\nhtpasswd_encryption = plain\n[rights]\ntype = from_file\nfile = {rights}\n[storage]\nfilesystem_folder = {root / 'data'}\n[logging]\nlevel = warning\n")
        if args.tls:
            certificate, key = root / 'certificate.pem', root / 'key.pem'
            subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
                '-subj', '/CN=localhost', '-addext', 'subjectAltName=IP:127.0.0.1,DNS:localhost,DNS:cwc-proxy.invalid', '-keyout', str(key), '-out', str(certificate)],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
            config.write_text(config.read_text().replace('[server]\n', f'[server]\nssl = True\ncertificate = {certificate}\nkey = {key}\n'))
        with (root / "server.log").open("w+") as log:
            proc = subprocess.Popen([sys.executable, "-m", "radicale", "--config", str(config)], stdout=log, stderr=log)
            processes = [proc]
            control = worker = gateway = pac = None
            try:
                base = f"{'https' if args.tls else 'http'}://127.0.0.1:{port}/"
                wait_ready(proc, port, log, "startup")
                handlers = [urllib.request.ProxyHandler({})]
                if args.tls:
                    # Only fixture provisioning bypasses the temporary self-signed certificate.
                    handlers.append(urllib.request.HTTPSHandler(context=ssl._create_unverified_context()))
                opener = urllib.request.build_opener(*handlers)
                body = b'<C:mkcalendar xmlns:C="urn:ietf:params:xml:ns:caldav"><D:set xmlns:D="DAV:"><D:prop><D:displayname>Test</D:displayname><C:supported-calendar-component-set><C:comp name="VEVENT"/></C:supported-calendar-component-set></D:prop></D:set></C:mkcalendar>'
                url = base + "test/calendar/"
                auth = "Basic " + base64.b64encode(b"test:calendar-test-password").decode()
                parent = urllib.request.Request(base + "test/", method="PROPFIND", headers={"Authorization": auth, "Depth": "0"})
                with opener.open(parent) as response:
                    assert response.status == 207
                req = urllib.request.Request(url, data=body, method="MKCALENDAR", headers={"Content-Type": "application/xml", "Authorization": auth})
                with opener.open(req) as response:
                    assert response.status == 201
                if args.managed:
                    from managed_gateway import ManagedGateway
                    gateway = ManagedGateway(base)
                    url = gateway.url + "test/calendar/"
                if args.proxy:
                    from proxy_gateway import ProxyGateway
                    gateway=ProxyGateway(base,root/'proxy.log')
                    url=gateway.url+'test/calendar/'
                if args.proxy_pac:
                    from proxy_gateway import PacServer
                    pac=PacServer(gateway.port,base,root)
                if args.proxy_tls:
                    from proxy_gateway import ConnectGateway
                    gateway=ConnectGateway(base,root/"proxy.log")
                    url=gateway.url+"test/calendar/"
                env = dict(os.environ, CWC_TEST_DAV_URL=url, CWC_TEST_DAV_USER="test", CWC_TEST_DAV_PASSWORD="calendar-test-password")
                if pac:
                    env.update(CWC_TEST_PAC="1",CWC_TEST_PAC_URL=pac.url,CWC_TEST_PAC_FILE=pac.file.as_uri(),CWC_TEST_PAC_LOG=str(pac.log))
                if args.proxy or args.proxy_tls:
                    env["CWC_TEST_PROXY_PORT"]=str(gateway.port)
                    if args.proxy:
                        env["CWC_TEST_SOCKS_PORT"]=str(gateway.socks_port)
                    env["CWC_TEST_PROXY_LOG"]=str(root/"proxy.log")
                    env["CWC_TEST_PROXY_ORIGIN"]=(gateway.origin_url if args.proxy_tls else base)+"test/calendar/"
                    if args.proxy_tls:
                        env["CWC_TEST_PROXY_TLS"]="1"
                        env["CWC_TEST_PROXY_REAL_ORIGIN"]=base+"test/calendar/"
                if args.managed:
                    env["CWC_TEST_MANAGED_URL"] = gateway.url
                if args.tls:
                    env['CWC_TEST_DAV_TLS'] = '1'
                if args.control:
                    class Handler(socketserver.StreamRequestHandler):
                        def handle(self):
                            try:
                                command = self.rfile.readline(32).strip()
                                if command == b'stop':
                                    if processes[0].poll() is None:
                                        processes[0].terminate()
                                        try:
                                            processes[0].wait(timeout=5)
                                        except subprocess.TimeoutExpired:
                                            processes[0].kill()
                                            processes[0].wait(timeout=5)
                                elif command == b'start':
                                    if processes[0].poll() is not None:
                                        processes[0] = subprocess.Popen([sys.executable, '-m', 'radicale', '--config', str(config)], stdout=log, stderr=log)
                                    wait_ready(processes[0], port, log, "restart")
                                else:
                                    raise ValueError('Unknown control command')
                                self.wfile.write(b'OK\n')
                            except Exception as error:
                                self.wfile.write(('ERROR ' + str(error) + '\n').encode())
                    control_path = root / 'control.sock'
                    control = socketserver.UnixStreamServer(str(control_path), Handler)
                    os.chmod(control_path, 0o600)
                    worker = threading.Thread(target=control.serve_forever, daemon=True)
                    worker.start()
                    env['CWC_TEST_DAV_CONTROL'] = str(control_path)
                command = [str(Path(__file__).with_name("run-isolated.sh")), str(Path(__file__).with_name("run-with-keyring.sh")), str(args.binary.resolve())]
                if args.test_path:
                    command += ['-p', args.test_path]
                result = subprocess.run(command, env=env, timeout=args.timeout or (120 if args.control else 60))
                if result.returncode:
                    log.seek(0)
                    print(log.read(), file=sys.stderr)
                return result.returncode
            finally:
                if pac:
                    pac.close()
                if gateway:
                    gateway.close()
                if control:
                    control.shutdown()
                    control.server_close()
                    worker.join(timeout=10)
                if processes[0].poll() is None:
                    processes[0].terminate()
                    processes[0].wait(timeout=10)

if __name__ == "__main__":
    raise SystemExit(main())
