# SPDX-License-Identifier: GPL-3.0-or-later
"""Loopback HTTP and SOCKS 5 proxies for a private CalDAV origin."""
import http.client
import http.server
import select
import socket
import socketserver
import struct
import threading
import urllib.parse


class ProxyGateway:
    def __init__(self, origin, log):
        target = urllib.parse.urlsplit(origin)
        self.log = log
        lock = threading.Lock()
        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = 'HTTP/1.1'
            def log_message(self, *args):
                pass
            def handle_request(self):
                request_uri = self.path if not self.path.startswith("/") else "http://" + self.headers.get("Host", "") + self.path
                uri = urllib.parse.urlsplit(request_uri)
                if uri.scheme != 'http' or not (uri.hostname == 'cwc-proxy.invalid' or (uri.hostname == target.hostname and uri.port == target.port)):
                    self.send_error(400, 'Expected absolute private proxy target')
                    return
                with lock, log.open('a') as stream:
                    stream.write(self.command + ' ' + request_uri + '\n')
                if uri.path == '/__cwc_public_attachment':
                    data = b'proxy attachment bytes'
                    self.send_response(403 if self.headers.get('Authorization') else 200)
                    self.send_header('Content-Length', str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                    return
                body = self.rfile.read(int(self.headers.get('Content-Length', '0')))
                headers = {k: v for k, v in self.headers.items()
                           if k.lower() not in ('connection', 'proxy-connection', 'proxy-authorization', 'transfer-encoding')}
                headers['Connection'] = 'close'
                connection = http.client.HTTPConnection(target.hostname, target.port, timeout=15)
                try:
                    connection.request(self.command, urllib.parse.urlunsplit(('', '', uri.path or '/', uri.query, '')), body, headers)
                    response = connection.getresponse()
                    data = response.read()
                    self.send_response(response.status)
                    for key, value in response.getheaders():
                        if key.lower() not in ('connection', 'transfer-encoding', 'content-length'):
                            self.send_header(key, value)
                    self.send_header('Content-Length', str(len(data)))
                    self.send_header('Connection', 'close')
                    self.end_headers()
                    if self.command != 'HEAD':
                        self.wfile.write(data)
                finally:
                    connection.close()
                self.close_connection = True
            do_GET = do_HEAD = do_OPTIONS = do_PROPFIND = do_REPORT = do_PUT = do_DELETE = do_MKCALENDAR = do_PROPPATCH = handle_request
        self.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        self.server.daemon_threads = True
        self.port = self.server.server_port
        self.url = 'http://cwc-proxy.invalid/'
        self.worker = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.worker.start()
        http_port = self.port
        class SocksHandler(socketserver.BaseRequestHandler):
            def read_exact(self, count):
                result = b''
                while len(result) < count:
                    data = self.request.recv(count - len(result))
                    if not data:
                        raise EOFError('Truncated SOCKS request')
                    result += data
                return result
            def handle(self):
                self.request.settimeout(15)
                try:
                    version, count = self.read_exact(2)
                    methods = self.read_exact(count)
                    if version != 5 or 0 not in methods:
                        self.request.sendall(b'\x05\xff')
                        return
                    self.request.sendall(b'\x05\x00')
                    version, command, reserved, kind = self.read_exact(4)
                    if kind == 1:
                        host = socket.inet_ntop(socket.AF_INET, self.read_exact(4))
                    elif kind == 3:
                        host = self.read_exact(self.read_exact(1)[0]).decode('ascii')
                    elif kind == 4:
                        host = socket.inet_ntop(socket.AF_INET6, self.read_exact(16))
                    else:
                        self.request.sendall(b'\x05\x08\x00\x01' + b'\x00' * 6)
                        return
                    port = struct.unpack('!H', self.read_exact(2))[0]
                    allowed = ((host == 'cwc-proxy.invalid' and port == 80) or
                               (host == target.hostname and port == target.port))
                    if version != 5 or command != 1 or reserved != 0 or not allowed:
                        self.request.sendall(b'\x05\x02\x00\x01' + b'\x00' * 6)
                        return
                    with socket.create_connection(('127.0.0.1', http_port), timeout=15) as upstream:
                        with lock, log.open('a') as stream:
                            stream.write(f'SOCKS5 CONNECT {host}:{port}\n')
                        self.request.sendall(b'\x05\x00\x00\x01' + socket.inet_aton('127.0.0.1') + struct.pack('!H', upstream.getsockname()[1]))
                        peers = (self.request, upstream)
                        while True:
                            ready, _, _ = select.select(peers, [], [], 15)
                            if not ready:
                                return
                            for peer in ready:
                                data = peer.recv(65536)
                                if not data:
                                    return
                                (upstream if peer is self.request else self.request).sendall(data)
                except (EOFError, OSError, UnicodeError):
                    return
        self.socks = socketserver.ThreadingTCPServer(('127.0.0.1', 0), SocksHandler)
        self.socks.daemon_threads = True
        self.socks_port = self.socks.server_address[1]
        self.socks_worker = threading.Thread(target=self.socks.serve_forever, daemon=True)
        self.socks_worker.start()

    def close(self):
        self.socks.shutdown()
        self.socks.server_close()
        self.socks_worker.join(timeout=10)
        self.server.shutdown()
        self.server.server_close()
        self.worker.join(timeout=10)


class ConnectGateway:
    """Blind TLS tunnel to a private origin through a reserved, closed alias."""
    def __init__(self, origin, log):
        target = urllib.parse.urlsplit(origin)
        self.alias = socket.socket()
        self.alias.bind(('127.0.0.1', 0))
        alias_port = self.alias.getsockname()[1]
        self.origin_url = f'https://127.0.0.1:{alias_port}/'
        self.url = 'https://cwc-proxy.invalid/'
        lock = threading.Lock()
        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = 'HTTP/1.1'
            rbufsize = 0
            def log_message(self, *args):
                pass
            def do_CONNECT(self):
                try:
                    address = urllib.parse.urlsplit('//' + self.path)
                    allowed = ((address.hostname == 'cwc-proxy.invalid' and address.port == 443) or
                               (address.hostname == '127.0.0.1' and address.port == alias_port))
                    if not allowed or address.username or address.password or address.path:
                        self.send_error(403, 'Private tunnel target required')
                        return
                    with socket.create_connection((target.hostname, target.port), timeout=15) as upstream:
                        with lock, log.open('a') as stream:
                            stream.write('CONNECT ' + self.path + '\n')
                        self.send_response(200, 'Connection established')
                        self.end_headers()
                        self.wfile.flush()
                        self.connection.settimeout(15)
                        peers = [self.connection, upstream]
                        while peers:
                            ready, _, _ = select.select(peers, [], [], 15)
                            if not ready:
                                return
                            for peer in ready:
                                data = peer.recv(65536)
                                other = upstream if peer is self.connection else self.connection
                                if not data:
                                    peers.remove(peer)
                                    other.shutdown(socket.SHUT_WR)
                                else:
                                    other.sendall(data)
                except (OSError, ValueError):
                    return
                finally:
                    self.close_connection = True
        self.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        self.server.daemon_threads = True
        self.port = self.server.server_port
        self.worker = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.worker.start()
        # The reserved alias is reachable by routing but accepts no direct TCP.
        try:
            with socket.create_connection(('127.0.0.1', alias_port), timeout=.2):
                raise AssertionError('Tunnel alias unexpectedly accepts direct connections')
        except ConnectionRefusedError:
            pass

    def close(self):
        self.server.shutdown()
        self.server.server_close()
        self.worker.join(timeout=10)
        self.alias.close()


class PacServer:
    """Serve a real PAC script; request logs prove that its URL was fetched."""
    def __init__(self, proxy_port, origin, root):
        target = urllib.parse.urlsplit(origin)
        script = ('function FindProxyForURL(url, host) {\n'
                  '  if (dnsDomainIs(host, ".invalid") || '
                  'shExpMatch(url, "http://127.0.0.1:' + str(target.port) + '*"))\n'
                  '    return "PROXY 127.0.0.1:' + str(proxy_port) + '";\n'
                  '  return "DIRECT";\n}\n').encode()
        self.file = root / 'proxy.pac'
        self.file.write_bytes(script)
        self.log = root / 'pac.log'
        log = self.log
        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass
            def do_GET(self):
                if self.path != '/proxy.pac':
                    self.send_error(404)
                    return
                with log.open('a') as stream:
                    stream.write('GET /proxy.pac\n')
                self.send_response(200)
                self.send_header('Content-Type', 'application/x-ns-proxy-autoconfig')
                self.send_header('Content-Length', str(len(script)))
                self.end_headers()
                self.wfile.write(script)
        self.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        self.server.daemon_threads = True
        self.url = 'http://127.0.0.1:' + str(self.server.server_port) + '/proxy.pac'
        self.worker = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.worker.start()

    def close(self):
        self.server.shutdown()
        self.server.server_close()
        self.worker.join(timeout=10)
