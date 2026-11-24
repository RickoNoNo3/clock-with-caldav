# SPDX-License-Identifier: GPL-3.0-or-later
"""Loopback managed-attachment adapter backed by a real private CalDAV server."""
from email.message import Message
from email.utils import collapse_rfc2231_value
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading
from urllib.error import HTTPError
from urllib.parse import parse_qs, urlsplit
from urllib.request import ProxyHandler, Request, build_opener
import uuid
import vobject

class ManagedGateway:
    def __init__(self, upstream):
        self.upstream = upstream
        self.files = {}
        self.posts = 0
        self.drop_next = False
        self.wrong_uid_next = False
        self.wrong_kind_next = False
        self.lock = threading.Lock()
        self.opener = build_opener(ProxyHandler({}))
        gateway = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = 'HTTP/1.1'

            def log_message(self, *_):
                pass

            def reply(self, status, body=b'', headers=None):
                self.send_response(status)
                for key, value in (headers or {}).items():
                    if key.lower() not in ('content-length', 'connection', 'transfer-encoding', 'server', 'date'):
                        self.send_header(key, value)
                self.send_header('Content-Length', str(len(body)))
                self.send_header('Connection', 'close')
                self.end_headers()
                self.wfile.write(body)
                self.close_connection = True

            def forward(self, method, path, body=None, headers=None):
                request = Request(gateway.upstream.rstrip('/') + path, data=body, method=method, headers=headers or {})
                try:
                    response = gateway.opener.open(request, timeout=20)
                except HTTPError as error:
                    response = error
                with response:
                    return response.status, response.read(), dict(response.headers.items())

            def dispatch(self):
                length = int(self.headers.get('Content-Length', '0'))
                body = self.rfile.read(length) if length else None
                parsed = urlsplit(self.path)
                if parsed.path == '/__managed/drop-next':
                    gateway.drop_next = True
                    self.reply(200)
                    return
                if parsed.path == '/__managed/wrong-uid':
                    gateway.wrong_uid_next = True
                    self.reply(200)
                    return
                if parsed.path == '/__managed/wrong-kind':
                    gateway.wrong_kind_next = True
                    self.reply(200)
                    return
                if parsed.path == '/__managed/stats':
                    self.reply(200, json.dumps({'posts': gateway.posts}).encode())
                    return
                if parsed.path.startswith('/attachments/') and self.command == 'GET':
                    value = gateway.files.get(parsed.path.rsplit('/', 1)[-1])
                    self.reply(200 if value is not None else 404, value or b'')
                    return
                if self.command == 'PROPFIND' and body and (b'managed-attachments-server-URL' in body or b'max-attachment-size' in body):
                    maximum, count = (1, 0) if b'managed-attachments-server-URL' in body else (16777216, 20)
                    xml = (f'<D:multistatus xmlns:D="DAV:" xmlns:C="urn:ietf:params:xml:ns:caldav"><D:response>'
                           f'<D:href>{parsed.path}</D:href><D:propstat><D:prop><C:managed-attachments-server-URL/>'
                           f'<C:max-attachment-size>{maximum}</C:max-attachment-size><C:max-attachments-per-resource>{count}</C:max-attachments-per-resource>'
                           '</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>')
                    self.reply(207, xml.encode(), {'Content-Type': 'application/xml'})
                    return
                query = parse_qs(parsed.query)
                if self.command == 'POST' and 'action' in query:
                    with gateway.lock:
                        gateway.posts += 1
                        headers = {'Authorization': self.headers.get('Authorization', '')}
                        status, raw, current_headers = self.forward('GET', parsed.path, headers=headers)
                        if status != 200:
                            self.reply(status, raw, current_headers)
                            return
                        etag = next((v for k, v in current_headers.items() if k.lower() == 'etag'), None)
                        if etag != self.headers.get('If-Match'):
                            self.reply(412)
                            return
                        calendar = vobject.readOne(raw.decode())
                        targets = query.get('rid', [None])[0]
                        targets = targets.split(',') if targets else None
                        old_id = query.get('managed-id', [None])[0]
                        action = query['action'][0]
                        identifier = uuid.uuid4().hex if action != 'attachment-remove' else None
                        disposition = Message()
                        disposition['Content-Disposition'] = self.headers.get('Content-Disposition', '')
                        filename = next((collapse_rfc2231_value(value) for key, value in disposition.get_params(header='content-disposition', unquote=True) or [] if key == 'filename' and isinstance(value, tuple)), disposition.get_filename() or 'attachment.bin')
                        for event in [part for kind in ('vevent', 'vtodo', 'vjournal') for part in calendar.contents.get(kind, [])]:
                            recurrence = event.contents.get('recurrence-id')
                            rid = recurrence[0].serialize().split(':', 1)[1].strip() if recurrence else 'M'
                            if targets and rid not in targets:
                                continue
                            attachments = event.contents.get('attach', [])
                            if action != 'attachment-add':
                                event.contents['attach'] = [a for a in attachments if a.params.get('MANAGED-ID', [None])[0] != old_id]
                                if action == 'attachment-update' and len(attachments) == len(event.contents['attach']):
                                    continue
                            if identifier:
                                attach = event.add('attach')
                                attach.value = gateway.url + 'attachments/' + identifier
                                attach.params = {'MANAGED-ID': [identifier], 'FILENAME': [filename], 'SIZE': [str(len(body or b''))], 'FMTTYPE': [self.headers.get('Content-Type', 'application/octet-stream')]}
                        headers.update({'If-Match': etag, 'Content-Type': 'text/calendar; charset=utf-8'})
                        status, response_body, response_headers = self.forward('PUT', parsed.path, calendar.serialize().encode(), headers)
                        if status not in (201, 204):
                            self.reply(status, response_body, response_headers)
                            return
                        if identifier:
                            gateway.files[identifier] = body or b''
                        status, raw, response_headers = self.forward('GET', parsed.path, headers={'Authorization': self.headers.get('Authorization', '')})
                        if gateway.drop_next:
                            gateway.drop_next = False
                            self.close_connection = True
                            return
                        if gateway.wrong_uid_next:
                            gateway.wrong_uid_next = False
                            unrelated = vobject.readOne(raw.decode())
                            for event in [part for kind in ('vevent', 'vtodo', 'vjournal') for part in unrelated.contents.get(kind, [])]:
                                event.uid.value = 'wrong-event'
                            raw = unrelated.serialize().encode()
                        if gateway.wrong_kind_next:
                            gateway.wrong_kind_next = False
                            for kind, other in ((b'VTODO', b'VEVENT'), (b'VJOURNAL', b'VEVENT'), (b'VEVENT', b'VTODO')):
                                if b'BEGIN:' + kind in raw:
                                    raw = raw.replace(b'BEGIN:' + kind, b'BEGIN:' + other).replace(b'END:' + kind, b'END:' + other)
                                    break
                        if identifier:
                            response_headers['Cal-Managed-ID'] = identifier
                        self.reply(200 if action == 'attachment-remove' else 201, raw, response_headers)
                    return
                headers = {k: v for k, v in self.headers.items() if k.lower() not in ('host', 'connection', 'content-length')}
                status, raw, response_headers = self.forward(self.command, self.path, body, headers)
                if self.command == 'OPTIONS':
                    key = next((k for k in response_headers if k.lower() == 'dav'), 'DAV')
                    response_headers[key] = response_headers.get(key, '') + ', calendar-managed-attachments'
                self.reply(status, raw, response_headers)

            do_GET = do_POST = do_PUT = do_DELETE = do_OPTIONS = do_PROPFIND = do_REPORT = do_MKCALENDAR = dispatch

        self.server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        self.server.daemon_threads = True
        self.url = f'http://127.0.0.1:{self.server.server_port}/'
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def close(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()
