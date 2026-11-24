#!/usr/bin/env python3
"""CalDAV automatic-scheduling fixture around a private Radicale server."""
# SPDX-License-Identifier: GPL-3.0-or-later
import hashlib
import base64
import xml.etree.ElementTree as ET
import http.client
import http.server
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import threading
import urllib.parse
import uuid
from inbox_fixture import InboxFixture


def main():
    upstream = urllib.parse.urlsplit(os.environ['CWC_TEST_DAV_URL'])
    assert upstream.scheme == 'http' and upstream.hostname == '127.0.0.1'
    with tempfile.TemporaryDirectory(prefix='cwc-meeting-proxy-') as temporary:
        root = Path(temporary)
        fault, log = root / 'fault.json', root / 'writes.jsonl'
        search_log = root / 'inbox-search.jsonl'
        search_log.write_text('')
        report_log=root/'inbox-reports.jsonl'; report_log.write_text('')
        fault.write_text('{}')
        log.write_text('')
        inbox = InboxFixture(root / "inbox-acks.jsonl") if os.environ.get("CWC_TEST_INBOX_MODE") else None
        lock = threading.Lock()
        def settings():
            with lock:
                return json.loads(fault.read_text())
        def exchange(method, path, headers, body):
            connection = http.client.HTTPConnection(upstream.hostname, upstream.port, timeout=10)
            forwarded = {key: value for key, value in headers.items() if key.lower() not in ('host', 'content-length', 'connection', 'transfer-encoding')}
            forwarded["Accept-Encoding"] = "identity"
            connection.request(method, path, body=body, headers=forwarded)
            response = connection.getresponse()
            result = response.status, list(response.getheaders()), response.read()
            connection.close()
            return result
        tags = {}
        resources = {}
        def tag(etag, path):
            path = urllib.parse.urlsplit(path).path
            with lock:
                return tags.setdefault(path, '"cwc-' + hashlib.sha256(etag.encode()).hexdigest() + '"')
        def lines(body):
            return re.sub(r'\r?\n[ \t]', '', body.decode('utf-8')).splitlines()
        def merge_other(body, prior, actor):
            saved = {}
            for line in lines(prior):
                if line.upper().startswith(('ATTENDEE:', 'ATTENDEE;')):
                    uri = line.rsplit(':mailto:', 1)[-1] if ':mailto:' in line else ''
                    if uri.lower() != actor.lower(): saved[uri.lower()] = line
            result = []
            for line in lines(body):
                if line.upper().startswith(('ATTENDEE:', 'ATTENDEE;')):
                    uri = line.rsplit(':mailto:', 1)[-1] if ':mailto:' in line else ''
                    line = saved.get(uri.lower(), line)
                result.append(line)
            return ('\r\n'.join(result) + '\r\n').encode()
        def inject_reply(path, headers, current):
            status, received, prior = exchange('GET', path, headers, None)
            if status != 200: return False
            etag = next((value for key, value in received if key.lower() == 'etag'), '')
            tag(etag, path)
            result = []
            for line in lines(prior):
                if line.upper().startswith(('ATTENDEE:', 'ATTENDEE;')) and line.lower().endswith(':mailto:other@example.test'):
                    line = re.sub(r';PARTSTAT=[^;:]+', '', line, flags=re.I)
                    at = line.index(':mailto:')
                    line = line[:at] + ';PARTSTAT=' + current.get('reply_status', 'ACCEPTED') + line[at:]
                result.append(line)
            request = {key: value for key, value in headers.items() if key.lower() not in ('if-match', 'if-none-match', 'if-schedule-tag-match')}
            request['If-Match'] = etag
            status, _, _ = exchange('PUT', path, request, ('\r\n'.join(result) + '\r\n').encode())
            return 200 <= status < 300

        def annotate(data, mode):
            document = ET.fromstring(data)
            for response in document.findall('{DAV:}response'):
                for block in list(response.findall('{DAV:}propstat')):
                    prop = block.find('{DAV:}prop')
                    if prop is None: continue
                    calendar = prop.find('{urn:ietf:params:xml:ns:caldav}calendar-data')
                    etag = prop.find('{DAV:}getetag')
                    if calendar is None or etag is None or 'ORGANIZER' not in (calendar.text or '') or mode == 'missing': continue
                    target = prop
                    if mode in ('separate', 'failed'):
                        extra = ET.SubElement(response, '{DAV:}propstat')
                        target = ET.SubElement(extra, '{DAV:}prop')
                        ET.SubElement(extra, '{DAV:}status').text = 'HTTP/1.1 ' + ('404 Not Found' if mode == 'failed' else '200 OK')
                    value = {'invalid': 'W/"invalid"', 'unquoted': 'invalid', 'list': '"one", "two"', 'control': '"one\ntwo"'}.get(mode, tag(etag.text, response.find('{DAV:}href').text))
                    element = ET.SubElement(target, '{urn:ietf:params:xml:ns:caldav}schedule-tag')
                    element.text = value
                    if mode == 'nested': ET.SubElement(element, '{DAV:}unexpected').text = 'child'
                    if mode == 'duplicate': ET.SubElement(target, '{urn:ietf:params:xml:ns:caldav}schedule-tag').text = tag(etag.text, response.find('{DAV:}href').text)
            return ET.tostring(document, encoding='utf-8', xml_declaration=True)
        def update(body, prior, actor):
            physical = body.decode('utf-8').splitlines()
            lines = []
            for line in physical:
                if line.startswith((' ', '\t')) and lines:
                    lines[-1] += line[1:]
                else:
                    lines.append(line)
            old = prior.decode('utf-8') if prior else ''
            sequence = max([int(value) for value in re.findall(r'(?mi)^SEQUENCE:(\d+)', old)] or [-1])
            output, event, organizer, has_sequence, depth = [], False, False, False, 0
            info = {}
            def split(line):
                quoted = False
                for n, char in enumerate(line):
                    if char == '"': quoted = not quoted
                    if char == ':' and not quoted: return line[:n], line[n+1:]
                return line, ''
            for line in lines:
                if line.upper() == 'BEGIN:VEVENT':
                    event, organizer, has_sequence, depth = True, False, False, 1
                    # ORGANIZER can occur after ATTENDEE in the incoming resource.
                    own = next((split(value)[1] for value in lines if value.upper().startswith(('ORGANIZER:', 'ORGANIZER;'))), '')
                    organizer = own.lower() == ('mailto:' + actor).lower()
                    info['role'] = 'organizer' if organizer else 'attendee'
                elif event and line.upper().startswith("BEGIN:"):
                    depth += 1
                lhs, value = split(line)
                kind = lhs.split(';', 1)[0].upper()
                if event and depth == 1 and ((organizer and kind == 'ATTENDEE') or (not organizer and kind == 'ORGANIZER')):
                    lhs = re.sub(r';SCHEDULE-STATUS=(?:"[^"]*"|[^;]*)', '', lhs, flags=re.I)
                    lhs = re.sub(r';SCHEDULE-AGENT=SERVER(?=;|$)', '', lhs, flags=re.I)
                    line = lhs + ';SCHEDULE-STATUS=1.2:' + value
                if event and depth == 1 and kind == 'UID': info['uid'] = value
                if event and depth == 1 and kind == 'X-CWC-OPERATION-ID': info['operation'] = value
                if event and depth == 1 and kind == 'STATUS': info['status'] = value
                if event and depth == 1 and kind == 'ATTENDEE' and value.lower() == ('mailto:' + actor).lower():
                    partstat = re.search(r';PARTSTAT=([^;]+)', lhs, re.I)
                    if partstat: info['partstat'] = partstat.group(1)
                if event and depth == 1 and kind == 'SEQUENCE':
                    has_sequence = True
                    if organizer: line = 'SEQUENCE:' + str(sequence + 1)
                if line.upper() == 'END:VEVENT':
                    if organizer and not has_sequence: output.append('SEQUENCE:' + str(sequence + 1))
                    event, depth = False, 0
                output.append(line)
                if event and line.upper().startswith("END:"):
                    depth -= 1
            return ('\r\n'.join(output) + '\r\n').encode('utf-8'), info
        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = 'HTTP/1.1'
            def log_message(self, *args): pass
            def handle(self):
                try:
                    super().handle()
                except (BrokenPipeError, ConnectionResetError):
                    self.close_connection = True
            def dispatch(self):
                length = int(self.headers.get('Content-Length', 0))
                body = self.rfile.read(length)
                current = settings()
                actor = current.get('identity', 'owner@example.test')
                if self.command == 'REPORT' and current.get('reply_on_report'):
                    with lock:
                        path = resources.get(current.get('reply_uid', 'attendee-meeting'))
                    if path and inject_reply(path, self.headers, current):
                        with lock:
                            current.pop('reply_on_report')
                            fault.write_text(json.dumps(current))
                if inbox and self.command == 'REPORT' and b'prop-filter' in body and b'UID' in body:
                    auth = self.headers.get('Authorization', '')
                    user = base64.b64decode(auth[6:]).decode().partition(':')[0] if auth.startswith('Basic ') else ''
                    with lock:
                        with search_log.open('a') as output: output.write(json.dumps({'path': self.path, 'user': user}) + '\n')
                if inbox and self.command == 'REPORT' and self.path == '/inbox/' and current.get('inbox_mode') == 'disconnect':
                    self.close_connection = True
                    self.connection.close()
                    return
                if inbox and self.command == 'REPORT' and self.path == '/inbox/':
                    with lock:
                        with report_log.open('a') as output: output.write(json.dumps({'path': self.path}) + '\n')
                inbox_reply = inbox.response(self.command, self.path, self.headers, body, current) if inbox else None
                if inbox_reply is not None:
                    status, headers, data = inbox_reply
                elif current.get('lookup_partial') == self.path and self.command == 'REPORT' and b'prop-filter' in body and b'UID' in body:
                    document = ('<D:multistatus xmlns:D="DAV:" xmlns:C="urn:ietf:params:xml:ns:caldav"><D:response><D:href>' + self.path + 'inbox-event.ics</D:href><D:propstat><D:prop><D:getetag/><C:calendar-data/></D:prop><D:status>HTTP/1.1 403 Forbidden</D:status></D:propstat></D:response></D:multistatus>').encode()
                    status, headers, data = 207, [('Content-Type', 'application/xml')], document
                elif current.get('lookup_denied') == self.path and self.command == 'REPORT' and b'prop-filter' in body and b'UID' in body:
                    status, headers, data = 403, [], b'Lookup denied'
                elif self.command == 'PROPFIND' and b'current-user-principal' in body and current.get('principal_endpoint'):
                    status, headers, data = 207, [('Content-Type', 'application/xml')], ('<D:multistatus xmlns:D="DAV:"><D:response><D:href>' + self.path + '</D:href><D:propstat><D:prop><D:current-user-principal><D:href>' + current['principal_endpoint'] + '</D:href></D:current-user-principal></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>').encode()
                elif self.command == 'PROPFIND' and current.get('inbox_discovery_status'):
                    status, headers, data = int(current['inbox_discovery_status']), [], b'Discovery unavailable'
                elif self.command == 'PROPFIND' and any(value in body for value in (b'calendar-user-address-set', b'schedule-inbox-URL', b'schedule-outbox-URL')):
                    document = ('<D:multistatus xmlns:D="DAV:" xmlns:C="urn:ietf:params:xml:ns:caldav"><D:response><D:href>' + self.path + '</D:href><D:propstat><D:prop><C:calendar-user-address-set><D:href>mailto:' + actor + '</D:href></C:calendar-user-address-set><C:schedule-inbox-URL><D:href>' + current.get('inbox_endpoint', '/inbox/') + '</D:href></C:schedule-inbox-URL><C:schedule-outbox-URL><D:href>/outbox/</D:href></C:schedule-outbox-URL></D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>').encode()
                    status, headers, data = 207, [('Content-Type', 'application/xml')], document
                else:
                    info = None
                    if self.command in ('PUT', 'DELETE'):
                        old_status, old_headers, prior = exchange('GET', self.path, self.headers, None)
                        if old_status == 200 and self.command == 'PUT' and current.get('reply_on_put') and inject_reply(self.path, self.headers, current):
                            with lock:
                                current.pop('reply_on_put')
                                fault.write_text(json.dumps(current))
                            old_status, old_headers, prior = exchange('GET', self.path, self.headers, None)
                        condition = self.headers.get('If-Schedule-Tag-Match')
                        etag = next((value for key, value in old_headers if key.lower() == 'etag'), '')
                        if old_status == 200 and condition and (current.get('schedule_tag_mode') == 'reject' or condition != tag(etag, self.path)):
                            self.send_response(412)
                            self.send_header('Content-Length', '0')
                            self.send_header('Connection', 'close')
                            self.end_headers()
                            self.close_connection = True
                            return
                        if self.command == 'PUT':
                            if old_status == 200 and condition: body = merge_other(body, prior, actor)
                            body, info = update(body, prior if old_status == 200 else None, actor)
                            info['schedule_tag'] = condition
                            info['etag_condition'] = self.headers.get('If-Match')
                            info['schedule_reply'] = self.headers.get('Schedule-Reply')
                        else:
                            info = {'delete': True, 'schedule_tag': condition, 'etag_condition': self.headers.get('If-Match')}

                    try:
                        status, headers, data = exchange(self.command, self.path, self.headers, body)
                    except (OSError, http.client.HTTPException):
                        status, headers, data = 503, [], b'Fixture upstream unavailable'
                    if self.command == 'PUT' and 200 <= status < 300 and info and info.get('uid'):
                        with lock:
                            resources[info['uid']] = self.path
                    if self.command == 'REPORT' and status == 207 and b'schedule-tag' in body:
                        data = annotate(data, current.get('schedule_tag_mode', 'valid'))
                    if self.command == 'REPORT' and status == 207 and b'prop-filter' in body and b'UID' in body and current.get('lookup_layout'):
                        document = ET.fromstring(data)
                        for response in document.findall('{DAV:}response'):
                            for block in list(response.findall('{DAV:}propstat')):
                                prop = block.find('{DAV:}prop')
                                if prop is None: continue
                                etag = prop.find('{DAV:}getetag')
                                calendar = prop.find('{urn:ietf:params:xml:ns:caldav}calendar-data')
                                if etag is not None and calendar is not None:
                                    if current['lookup_layout'] == 'grouped':
                                        prop.remove(etag)
                                        separate = ET.SubElement(response, '{DAV:}propstat')
                                        ET.SubElement(separate, '{DAV:}prop').append(etag)
                                        ET.SubElement(separate, '{DAV:}status').text = 'HTTP/1.1 200 OK'
                                    elif current['lookup_layout'] == 'duplicate':
                                        ET.SubElement(prop, '{DAV:}getetag').text = etag.text
                                    elif current['lookup_layout'] == 'split':
                                        contents = calendar.text.encode()
                                        calendar.text = 'LOOKUP_CDATA_PLACEHOLDER'
                        data = ET.tostring(document, encoding='utf-8')
                        if current['lookup_layout'] == 'split' and b'LOOKUP_CDATA_PLACEHOLDER' in data:
                            data = data.replace(b'LOOKUP_CDATA_PLACEHOLDER', b'<![CDATA[' + contents[:20] + b']]><![CDATA[' + contents[20:] + b']]>')
                    if self.command == 'OPTIONS' and 200 <= status < 300 and current.get('automatic', True):
                        headers = [(key, value + ', calendar-auto-schedule' if key.lower() == 'dav' else value) for key, value in headers]
                    if info is not None and 200 <= status < 300:
                        with lock:
                            if self.command == 'PUT': tags[urllib.parse.urlsplit(self.path).path] = '"cwc-' + uuid.uuid4().hex + '"'
                            elif self.command == 'DELETE': tags.pop(urllib.parse.urlsplit(self.path).path, None)

                            with log.open('a') as output: output.write(json.dumps(info) + '\n')
                            if current.get('drop_after_put'):
                                current.pop('drop_after_put')
                                fault.write_text(json.dumps(current))
                                self.close_connection = True
                                return
                if inbox and self.command == 'DELETE' and current.get('inbox_mode') == 'delete-drop' and status == 204:
                    self.close_connection = True
                    self.connection.close()
                    return
                self.send_response(status)
                for key, value in headers:
                    if key.lower() not in ('content-length', 'connection', 'transfer-encoding', 'server', 'date'):
                        self.send_header(key, value)
                self.send_header('Content-Length', str(len(data)))
                self.send_header('Connection', 'close')
                self.end_headers()
                if self.command != 'HEAD': self.wfile.write(data)
                self.close_connection = True
            do_OPTIONS = do_PROPFIND = do_REPORT = do_GET = do_HEAD = do_PUT = do_DELETE = do_MKCALENDAR = dispatch
        server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        env = dict(os.environ, CWC_TEST_DAV_URL=f'http://127.0.0.1:{server.server_port}{upstream.path}', CWC_TEST_MEETING_LOG=str(log), CWC_TEST_MEETING_FAULT=str(fault))
        if inbox: env.update(CWC_TEST_INBOX_ACK_LOG=str(inbox.log), CWC_TEST_INBOX_ACTIVE=str(inbox.log.with_name("inbox-active")), CWC_TEST_INBOX_SEARCH_LOG=str(search_log), CWC_TEST_INBOX_REPORT_LOG=str(report_log))
        try:
            result = subprocess.run([os.environ['CWC_TEST_MEETING_BIN']], env=env, timeout=int(os.environ.get('CWC_TEST_MEETING_TIMEOUT', '100')))
        finally:
            server.shutdown()
            server.server_close()
            thread.join()
        raise SystemExit(result.returncode)

if __name__ == '__main__':
    main()
