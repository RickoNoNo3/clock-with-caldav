# SPDX-License-Identifier: GPL-3.0-or-later
"""Scheduling inbox resources for the private Radicale scheduling proxy."""
import json
import threading
import time
import xml.etree.ElementTree as ET

D, C = 'DAV:', 'urn:ietf:params:xml:ns:caldav'

class InboxFixture:
    def __init__(self, log):
        self.log, self.lock, self.messages = log, threading.Lock(), {}
        log.write_text('')
        for i, method in enumerate(('REQUEST', 'REQUEST', 'CANCEL', 'REPLY'), 1):
            uid = 'inbox-event' if i < 4 else 'inbox-organized'
            org = 'external@example.test' if i < 4 else 'owner@example.test'
            person = 'owner@example.test' if i < 4 else 'other@example.test'
            event = (f'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Clock with CalDAV tests//EN\r\nMETHOD:{method}\r\n'
                     f'BEGIN:VEVENT\r\nUID:{uid}\r\nDTSTAMP:20260301T000000Z\r\nSEQUENCE:{i}\r\n'
                     f'SUMMARY:Message {i} 中文\r\nORGANIZER:mailto:{org}\r\nATTENDEE;PARTSTAT=ACCEPTED:mailto:{person}\r\n')
            if method == 'REQUEST':
                event += 'DTSTART:20260302T090000Z\r\nDTEND:20260302T100000Z\r\n'
            if method == 'CANCEL': event += 'STATUS:CANCELLED\r\n'
            event += 'END:VEVENT\r\nEND:VCALENDAR\r\n'
            self.messages[f'/inbox/{i}.ics'] = (f'"inbox-{i}-v1"', event)

    def response(self, method, path, headers, body, settings):
        if not path.startswith('/inbox/'):
            return None
        mode = settings.get('inbox_mode', '')
        if mode == 'hold' and method == 'REPORT':
            self.log.with_name('inbox-active').touch()
            deadline = time.monotonic() + 25
            while time.monotonic() < deadline:
                try:
                    if json.loads(self.log.with_name('fault.json').read_text()).get('inbox_mode') != 'hold':
                        break
                except (FileNotFoundError, json.JSONDecodeError):
                    pass
                time.sleep(.02)
        if mode == 'slow' and method == 'REPORT':
            self.log.with_name('inbox-active').touch()
            time.sleep(5)
        with self.lock:
            if method == 'REPORT' and path == '/inbox/':
                assert b'calendar-query' in body and b'calendar-data' in body
                assert headers.get('Depth') == '1'
                if mode == 'denied': return 403, [], b'Denied'
                if mode == 'redirect-report': return 307, [('Location', '/other-inbox/')], b''
                if mode == 'malformed': return 207, [], b'<invalid'
                root = ET.Element(f'{{{D}}}multistatus')
                for n, (href, (etag, event)) in enumerate([] if mode == 'empty' else self.messages.items()):
                    item = ET.SubElement(root, f'{{{D}}}response')
                    ET.SubElement(item, f'{{{D}}}href').text = 'http://127.0.0.2/outside.ics' if mode == 'external' and n == 0 else href
                    block = ET.SubElement(item, f'{{{D}}}propstat')
                    prop = ET.SubElement(block, f'{{{D}}}prop')
                    tag = ET.SubElement(prop, f'{{{D}}}getetag')
                    tag.text = 'W/' + etag if mode == 'weak' and n == 0 else etag
                    if mode == 'nested-tag' and n == 0: ET.SubElement(tag, f'{{{D}}}invalid').text = 'nested'
                    if mode == 'duplicate-tag' and n == 0: ET.SubElement(prop, f'{{{D}}}getetag').text = etag
                    ET.SubElement(block, f'{{{D}}}status').text = 'HTTP/1.1 200 OK'
                    if mode == 'separate':
                        block = ET.SubElement(item, f'{{{D}}}propstat')
                        prop = ET.SubElement(block, f'{{{D}}}prop')
                        ET.SubElement(block, f'{{{D}}}status').text = 'HTTP/1.1 200 OK'
                    calendar = ET.SubElement(prop, f'{{{C}}}calendar-data')
                    calendar.text = 'SPLIT_PLACEHOLDER' if mode == 'split-data' and n == 0 else 'broken calendar' if mode == 'invalid-message' and n == 0 else event
                    if mode == 'nested-data' and n == 0: ET.SubElement(calendar, f'{{{C}}}invalid').text = 'nested'
                output = ET.tostring(root, encoding='utf-8')
                if mode == 'split-data' and self.messages:
                    event = next(iter(self.messages.values()))[1].encode()
                    output = output.replace(b'SPLIT_PLACEHOLDER', b'<![CDATA[' + event[:20] + b']]><![CDATA[' + event[20:] + b']]>')
                return 207, [('Content-Type', 'application/xml')], output
            if method == 'DELETE':
                if settings.get('inbox_delete_status'): return int(settings['inbox_delete_status']), [], b'Delete unavailable'
                if mode == 'delete-unavailable': return 503, [], b'Temporarily unavailable'
                if mode == 'delete-denied': return 403, [], b'Denied'
                if mode == 'delete-redirect': return 307, [('Location', '/calendar/inbox-event.ics')], b''
                if mode == 'delete-multistatus': return 207, [('Content-Type', 'application/xml')], b'<D:multistatus xmlns:D="DAV:"/>'
                if path not in self.messages: return (410 if mode == 'delete-gone' else 404), [], b'Gone'
                etag, event = self.messages[path]
                if mode == 'changed' or headers.get('If-Match') != etag: return 412, [], b'Changed'
                del self.messages[path]
                with self.log.open('a') as output: output.write(json.dumps({'href': path, 'etag': etag}) + '\n')
                return 204, [], b''
            return 405, [], b'Unsupported inbox method'
