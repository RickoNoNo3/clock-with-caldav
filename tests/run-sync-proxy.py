#!/usr/bin/python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Inject CalDAV capability, write-failure and delay responses before a private server."""
import http.server
from email.utils import formatdate
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET

def main():
    delay_seconds = int(os.environ.get("CWC_TEST_RECORDS_DELAY_SECONDS", "2"))
    if not 1 <= delay_seconds <= 10:
        raise ValueError("CWC_TEST_RECORDS_DELAY_SECONDS must be between 1 and 10")
    origin = urllib.parse.urlsplit(os.environ["CWC_TEST_DAV_URL"])
    upstream = f"{origin.scheme}://{origin.netloc}"
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with tempfile.TemporaryDirectory(prefix="cwc-sync-proxy-") as temporary:
        mode, holding = Path(temporary)/"mode", Path(temporary)/"holding"
        agenda = os.environ.get("CWC_TEST_AGENDA_NETWORK_BIN")
        recovery = bool(os.environ.get("CWC_TEST_RECORDS_RECOVERY_BIN"))
        binding = bool(os.environ.get("CWC_TEST_SYNC_BINDING_BIN"))
        crash = bool(os.environ.get("CWC_TEST_SYNC_CRASH_BIN"))
        scale = bool(os.environ.get("CWC_TEST_SYNC_SCALE_BIN"))
        account_throttle = bool(os.environ.get("CWC_TEST_SYNC_ACCOUNT_BIN"))
        deadline_test = bool(os.environ.get("CWC_TEST_SYNC_DEADLINE_BIN"))
        blocked, block_hit = Path(temporary)/"blocked", Path(temporary)/"block-hit"
        identified = Path(temporary)/"identified"
        blocked.write_text("")
        mode.write_text("normal" if agenda or recovery or binding or crash or scale or account_throttle or deadline_test else "unsupported")
        stats = Path(temporary)/"stats.ini"
        totals = dict(rejected=0, committed_failures=0, puts=0, deletes=0, reports=0)
        stats_lock = threading.Lock()
        def count(key):
            with stats_lock:
                if key:
                    totals[key] += 1
                pending = stats.with_suffix('.tmp')
                pending.write_text('[fault]\n' + ''.join(f'{name}={value}\n' for name,value in totals.items()))
                pending.replace(stats)
        count(None)
        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *_args):
                pass
            def respond(self, status, body, headers=()):
                try:
                    self.send_response(status)
                    for key, value in headers:
                        if key.lower() not in ("content-length", "connection", "transfer-encoding", "server", "date"):
                            self.send_header(key, value)
                    self.send_header("Content-Length", str(len(body)))
                    self.send_header("Connection", "close")
                    self.end_headers()
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError):
                    pass
            def request(self):
                body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
                report = False
                document = None
                if self.command == "REPORT":
                    count("reports")
                    if mode.read_text().strip()=="throttle-429":
                        return self.respond(429,b"Controlled read throttling")
                    try:
                        document = ET.fromstring(body)
                        report = document.tag == "{DAV:}sync-collection"
                    except ET.ParseError:
                        pass
                if report:
                    current = mode.read_text().strip()
                    if current == "unsupported":
                        return self.respond(501, b"")
                    if current == "forbidden":
                        return self.respond(403, b"<D:error xmlns:D='DAV:'><D:need-privileges/></D:error>", [("Content-Type", "application/xml")])
                current = mode.read_text().strip()
                if (report and current in ("hold", "hold-wave")) or (document is not None and document.tag=="{urn:ietf:params:xml:ns:caldav}calendar-multiget" and current=="hold-multiget") or (document is not None and document.tag=="{urn:ietf:params:xml:ns:caldav}calendar-query" and current=="hold-cache"):
                    holding.write_text("holding")
                    try:
                        deadline = time.monotonic()+30
                        while mode.read_text().strip()==current and time.monotonic()<deadline:
                            time.sleep(.02)
                    finally:
                        holding.unlink(missing_ok=True)
                    if current not in ("hold-cache", "hold-wave"):
                        return self.respond(503, b"")
                if binding and mode.read_text().strip()=="block-events" and document is not None and document.tag=="{urn:ietf:params:xml:ns:caldav}calendar-query":
                    target = urllib.parse.urlsplit(blocked.read_text().strip()).path
                    if target and self.path.startswith(target):
                        block_hit.write_text("seen")
                        return self.respond(503, b"")
                if recovery and ((self.command=="PUT" and current=="put-500") or (self.command=="DELETE" and current=="delete-500")):
                    count('rejected')
                    return self.respond(500, b"Controlled calendar write failure")
                if recovery and self.command=="PUT" and current in ("put-429", "put-503-date"):
                    count('rejected')
                    deadline = "20" if current == "put-429" else formatdate(time.time()+20, usegmt=True)
                    return self.respond(429 if current == "put-429" else 503, b"Controlled write throttling", [("Retry-After", deadline)])
                records_query = document is not None and document.tag=="{urn:ietf:params:xml:ns:caldav}calendar-query" and document.find('.//{urn:ietf:params:xml:ns:caldav}calendar-data') is not None
                if recovery and records_query and current=="delay-records":
                    time.sleep(delay_seconds)
                if recovery and records_query and current=="hold-records":
                    holding.write_text("holding")
                    try:
                        deadline = time.monotonic()+30
                        while mode.read_text().strip()==current and time.monotonic()<deadline:
                            time.sleep(.02)
                    finally:
                        holding.unlink(missing_ok=True)
                    if mode.read_text().strip()==current:
                        return self.respond(503,b"Controlled read delay expired")
                headers = {k:v for k,v in self.headers.items() if k.lower() not in ("host", "connection", "content-length", "transfer-encoding")}
                request = urllib.request.Request(upstream+self.path, data=body if body else None, method=self.command, headers=headers)
                try:
                    response = opener.open(request, timeout=30)
                except urllib.error.HTTPError as error:
                    response = error
                with response:
                    data, result_headers = response.read(), list(response.headers.items())
                    if binding:
                        result_headers = [(key, '\"same-resource-version\"' if key.lower()=="etag" else value) for key,value in result_headers]
                        if self.command=="GET" and response.status==200 and self.headers.get("If-None-Match")== '\"same-resource-version\"':
                            return self.respond(304, b"", result_headers)
                        if response.status==207:
                            try:
                                result = ET.fromstring(data)
                                for item in result.iter():
                                    if item.tag=="{DAV:}getetag":
                                        item.text='\"same-resource-version\"'
                                    elif item.tag=="{http://calendarserver.org/ns/}getctag":
                                        item.text="same-collection-tag"
                                data = ET.tostring(result, encoding="utf-8", xml_declaration=True)
                            except ET.ParseError:
                                pass
                    if recovery and 200 <= response.status < 300:
                        if self.command=="PUT":
                            count('puts')
                            if mode.read_text().strip()=="put-500-after":
                                count('committed_failures')
                                return self.respond(500, b"Controlled failure after committed write")
                        elif self.command=="DELETE":
                            count('deletes')
                    self.respond(response.status, data, result_headers)
                    if crash and mode.read_text().strip()=="hold-cache" and document is not None and document.tag=="{urn:ietf:params:xml:ns:caldav}calendar-multiget" and response.status==207:
                        identified.write_text("delivered")
            do_REPORT = do_PROPFIND = do_OPTIONS = do_GET = do_PUT = do_DELETE = do_MKCALENDAR = do_PROPPATCH = request
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        env = dict(os.environ, CWC_TEST_DAV_URL=f"http://127.0.0.1:{server.server_port}{origin.path}", CWC_TEST_SYNC_MODE=str(mode), CWC_TEST_SYNC_HOLD=str(holding), CWC_TEST_SYNC_BLOCK=str(blocked), CWC_TEST_SYNC_BLOCK_HIT=str(block_hit), CWC_TEST_SYNC_IDENTIFIED=str(identified), CWC_TEST_WRITE_STATS=str(stats))
        env["CWC_TEST_RECORDS_DELAY_SECONDS"] = str(delay_seconds)
        try:
            if agenda:
                subprocess.run([agenda], env=env, check=True, timeout=150)
            elif deadline_test:
                subprocess.run([os.environ["CWC_TEST_SYNC_DEADLINE_BIN"], "--deadline-workflow"], env=env, check=True, timeout=90)
            elif account_throttle:
                subprocess.run([os.environ["CWC_TEST_SYNC_ACCOUNT_BIN"], "--account-workflow"], env=env, check=True, timeout=90)
            elif recovery:
                kind = os.environ.get("CWC_TEST_RECORDS_RECOVERY_KIND", "task")
                if kind not in ("task", "journal"):
                    raise ValueError("CWC_TEST_RECORDS_RECOVERY_KIND must be task or journal")
                path = '/records-ui/journal-server-error-recovery' if kind == 'journal' else '/records-ui/server-error-recovery'
                if os.environ.get('CWC_TEST_RECORDS_RECOVERY_CASE') == 'rate-limit':
                    path = '/records-ui/journal-rate-limit-recovery' if kind == 'journal' else '/records-ui/rate-limit-recovery'
                if os.environ.get('CWC_TEST_RECORDS_RECOVERY_CASE') == 'refresh-delay':
                    path = '/records-ui/refresh-delay'
                if os.environ.get('CWC_TEST_RECORDS_RECOVERY_CASE') == 'blank-draft-refresh':
                    path = '/records-ui/blank-draft-refresh'
                subprocess.run([os.environ["CWC_TEST_RECORDS_RECOVERY_BIN"], '-p', path], env=env, check=True, timeout=150)
            else:
                subprocess.run([os.environ["CWC_TEST_SYNC_SCALE_BIN"] if scale else os.environ["CWC_TEST_SYNC_CRASH_BIN"] if crash else os.environ["CWC_TEST_SYNC_BINDING_BIN"] if binding else os.environ["CWC_TEST_SYNC_BIN"], "--scale-workflow" if scale else "--crash-workflow" if crash else "--binding-workflow" if binding else "--fault-workflow"], env=env, check=True, timeout=100)
            if recovery:
                print('Controlled write counters:\n' + stats.read_text(), flush=True)
        except BaseException:
            if recovery:
                print('Controlled write fault mode: ' + mode.read_text(), file=sys.stderr)
                print(stats.read_text(), file=sys.stderr)
            raise
        finally:
            mode.write_text("normal")
            server.shutdown()
            server.server_close()
            thread.join()

if __name__ == "__main__":
    main()
