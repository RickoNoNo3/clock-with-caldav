#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise native EDS token requests against a private TLS authorization server."""
import collections
import base64
import hashlib
import http.server
import json
import os
from pathlib import Path
import ssl
import signal
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
import urllib.request
import urllib.error
from proxy_gateway import ConnectGateway


def main():
    binary = Path(sys.argv[1]).resolve()
    project = Path(__file__).resolve().parents[1]
    native = len(sys.argv) > 2 and sys.argv[2] == "--native-ui"
    with tempfile.TemporaryDirectory(prefix="cwc-oauth-tokens-") as temporary:
        root = Path(temporary)
        certificate, key = root / "certificate.pem", root / "key.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
            "-subj", "/CN=localhost", "-addext", "subjectAltName=IP:127.0.0.1,DNS:cwc-proxy.invalid",
            "-keyout", str(key), "-out", str(certificate)], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        requests = collections.Counter()
        problems = []
        redirect_requests = []
        consumed = set()
        pkce_query = root / "pkce-query"
        code_started, code_release = root / "code-started", root / "code-release"
        started_file, release_file = root / "refresh-started", root / "refresh-release"
        background_started, background_release = root / "background-started", root / "background-release"
        dav_requests = []
        auth_requests = collections.Counter()
        markers = root / "auth-markers"
        markers.mkdir()
        native_redirect = None
        https_redirect = None
        issued_grants = {}
        browser_requests = root / "browser-requests"
        browser_requests.mkdir()
        browser_stop = threading.Event()
        redirect_tls_server = None
        lock = threading.Lock()

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_POST(self):
                form = urllib.parse.parse_qs(self.rfile.read(int(self.headers.get("Content-Length", "0"))).decode(), strict_parsing=True)
                grant = form.get("grant_type", [""])[0]
                value = form.get("code" if grant == "authorization_code" else "refresh_token", [""])[0]
                valid = (self.server is server and self.path == "/token" and form.get("client_id") == ["cwc-fixture-client"]
                    and form.get("client_secret") == ["cwc-fixture-secret"]
                    and grant in ("authorization_code", "refresh_token")
                    and not self.headers.get("Authorization"))
                if grant == "authorization_code":
                    valid = valid and (native or form.get("redirect_uri") == ["http://127.0.0.1:9/callback"])
                if native and grant == "authorization_code":
                    record = issued_grants.get(value)
                    verifier = form.get("code_verifier", [""])[0]
                    valid = valid and record is not None and len(verifier) == 43 and base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest()).rstrip(b"=").decode() == record["challenge"] and form.get("redirect_uri") == [record["redirect_uri"]]
                if value in ("request-grant", "request-frozen", "request-proxy", "request-error", "request-error-429", "request-error-503", "request-error-malformed"):
                    authorization = urllib.parse.parse_qs(urllib.parse.urlsplit(pkce_query.read_text()).query)
                    verifier = form.get("code_verifier", [""])[0]
                    challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest()).rstrip(b"=").decode()
                    valid = valid and (len(verifier) == 43 and authorization.get("code_challenge") == [challenge]
                        and authorization.get("code_challenge_method") == ["S256"] and authorization.get("client_id") == ["cwc-fixture-client"]
                        and authorization.get("redirect_uri") == ["http://127.0.0.1:9/callback"]
                        and authorization.get("login_hint") == ["request-grant-user" if value.startswith("request-error") else "proxy-request-user" if value == "request-proxy" else value + "-user"] and len(authorization.get("state", [""])[0]) == 43
                        and "code_verifier" not in authorization)
                with lock:
                    requests[(grant, value)] += 1
                    if not valid:
                        problems.append("Unexpected token request form or authorization header")
                if valid and value.startswith("redirect-") and value != "redirect-repaired":
                    _, status, scheme = value.split("-")
                    self.send_response(int(status))
                    target = server if scheme == "https" else redirect_server
                    self.send_header("Location", f"{scheme}://127.0.0.1:{target.server_port}/redirect-trap")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                response, status = {"error": "invalid_grant", "error_description": "Fixture grant expired or revoked"}, 400
                if valid and grant == "authorization_code" and value in ("initial-lifecycle", "initial-concurrent", "initial-process", "initial-cancel", "initial-background-frozen", "initial-complex-response", "other", "repaired", "revoked", "transport", "proxy", "discovery", "native-grant", "native-retry", "native-foreign-first", "native-https", "redirect-repaired", "request-grant", "request-frozen", "request-proxy", "dav-redirect"):
                    expired = value.startswith("initial-") or value in ("revoked", "proxy")
                    refresh = {"revoked": "revoked-refresh", "proxy": "proxy-refresh"}.get(value, "rotate-1:" + value)
                    response = {"access_token": value + "-access", "refresh_token": refresh, "expires_in": -10 if expired else 3600, "token_type": "Bearer"}
                    if value == "initial-complex-response":
                        response.update({"token_type": "bearer", "scope": ["calendar", "profile"], "id_token": "fixture-id-token", "provider_data": {"tenant": "fixture", "features": ["sync", "sharing"]}})
                    status = 200
                elif valid and grant == "refresh_token" and (value.startswith(("rotate-1:", "rotate-2:")) or value == "proxy-refresh"):
                    with lock:
                        fresh = value not in consumed
                        consumed.add(value)
                    if fresh:
                        if value == "rotate-1:initial-background-frozen":
                            background_started.touch()
                            deadline = time.monotonic() + 10
                            while not background_release.exists() and time.monotonic() < deadline:
                                time.sleep(.01)
                            if not background_release.exists():
                                with lock:
                                    problems.append("Background refresh did not release the fixture gate")
                        if value == "rotate-1:initial-cancel":
                            started_file.touch()
                            deadline = time.monotonic() + 10
                            while not release_file.exists() and time.monotonic() < deadline:
                                time.sleep(.01)
                            if not release_file.exists():
                                with lock:
                                    problems.append("Cancelled credential waiter did not release the fixture gate")
                        else:
                            time.sleep(.15)
                        response = {"access_token": ("proxy-refreshed-access" if value == "proxy-refresh" else "refreshed-access" if value.startswith("rotate-1:") else "rotated-access"), "expires_in": 3600}
                        if not value.startswith("rotate-2:"):
                            response["refresh_token"] = "rotate-2:" + value.partition(":")[2]
                        status = 200
                if valid and value == "request-frozen":
                    code_started.touch()
                    deadline = time.monotonic() + 10
                    while not code_release.exists() and time.monotonic() < deadline:
                        time.sleep(.01)
                    if not code_release.exists():
                        with lock:
                            problems.append("Frozen credential exchange did not release the fixture gate")
                if valid and value.startswith("request-error"):
                    status = 200 if value == "request-error-malformed" else int(value.rsplit("-", 1)[1]) if value != "request-error" else 400
                    response = {"error": "invalid_grant", "error_description": json.dumps(form)}
                body = ("invalid-json " + json.dumps(form)).encode() if value == "request-error-malformed" else json.dumps(response).encode()
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_PROPFIND(self):
                self.rfile.read(int(self.headers.get("Content-Length", "0")))
                authorization = self.headers.get("Authorization")
                with lock:
                    dav_requests.append((self.path, authorization))
                body = b'<d:multistatus xmlns:d="DAV:"/>'
                status = 401
                if self.path in ("/redirect-dav-cross/", "/redirect-dav-downgrade/"):
                    target = (f"https://127.0.0.1:{redirect_tls_server.server_port}/oauth-dav-cross-target"
                        if self.path == "/redirect-dav-cross/" else f"http://127.0.0.1:{redirect_server.server_port}/oauth-dav-downgrade-target")
                    self.send_response(302)
                    self.send_header("Location", target)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                if self.path in ("/oauth-dav-cross-target", "/oauth-dav-downgrade-target"):
                    status = 207
                elif self.path == "/resource" and authorization == "Bearer refreshed-access":
                    status = 207
                elif self.path == "/dav/" and authorization == ("Bearer native-grant-access" if native else "Bearer discovery-access"):
                    body = b'<d:multistatus xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav"><d:response><d:href>/dav/</d:href><d:propstat><d:prop><d:resourcetype><d:collection/><c:calendar/></d:resourcetype><d:displayname>OAuth calendar</d:displayname><c:supported-calendar-component-set><c:comp name="VEVENT"/></c:supported-calendar-component-set></d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response></d:multistatus>'
                    status = 207
                elif self.path in ("/.well-known/carddav", "/.well-known/webdav/Notes/") and authorization == ("Bearer native-grant-access" if native else "Bearer discovery-access"):
                    status = 404
                self.send_response(status)
                self.send_header("Content-Type", "application/xml")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                if self.path == "/redirect-trap":
                    with lock:
                        redirect_requests.append(self.command)
                    body = json.dumps({"access_token": "synthetic-substituted", "refresh_token": "synthetic-substituted", "expires_in": 3600}).encode()
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                    return
                uri = urllib.parse.urlsplit(self.path)
                query = urllib.parse.parse_qs(uri.query)
                if not native or self.server is not auth_server or uri.path not in ("/authorize", "/callback"):
                    self.send_error(404)
                    return
                body = b"<html><title>Authorization finished</title></html>"
                if uri.path == "/authorize":
                    hint = query.get("login_hint", [""])[0]
                    requested_redirect = https_redirect if hint == "https-user" else native_redirect
                    valid = (query.get("client_id") == ["cwc-fixture-client"] and query.get("response_type") == ["code"]
                        and query.get("redirect_uri") == [requested_redirect] and query.get("code_challenge_method") == ["S256"] and len(query.get("code_challenge", [""])[0]) == 43 and len(query.get("state", [""])[0]) == 43 and "code_verifier" not in query and hint in ("native-user", "denied-user", "cancel-user", "destroy-user", "wrong-state-user", "wrong-callback-user", "bare-code-user", "foreign-first-user", "https-user"))
                    with lock:
                        auth_requests[hint] += 1
                        visit = auth_requests[hint]
                        if not valid:
                            problems.append("Unexpected native authorization query")
                    if not valid:
                        self.send_error(400)
                        return
                    (markers / hint).touch()
                    result = {"error": "access_denied"} if hint == "denied-user" and visit == 1 else {"code": {"native-user": "native-grant", "denied-user": "native-retry", "foreign-first-user": "native-foreign-first", "https-user": "native-https"}.get(hint, "native-" + hint)}
                    if "state" in query:
                        result["state"] = query["state"][0]
                    target = requested_redirect + "?" + urllib.parse.urlencode(result)
                    if "code" in result:
                        issued_grants[result["code"]] = {"challenge": query["code_challenge"][0], "redirect_uri": requested_redirect}
                    if hint not in ("cancel-user", "destroy-user"):
                        self.send_response(302)
                        self.send_header("Location", target)
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                        return
                    script = "" if hint in ("cancel-user", "destroy-user") else "<script>setTimeout(function(){location.replace(" + json.dumps(target) + ");},600);</script>"
                    body = ("<html><title>Private calendar authorization</title><body><h1>Private calendar authorization</h1><p>Temporary account: " + hint + "</p><p>Calendar access for this isolated test session.</p>" + script + "</body></html>").encode()
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(certificate, key)
        server.socket = context.wrap_socket(server.socket, server_side=True)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        redirect_server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        redirect_thread = threading.Thread(target=redirect_server.serve_forever, daemon=True)
        redirect_thread.start()
        redirect_tls_server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        redirect_tls_server.socket = context.wrap_socket(redirect_tls_server.socket, server_side=True)
        redirect_tls_thread = threading.Thread(target=redirect_tls_server.serve_forever, daemon=True)
        redirect_tls_thread.start()
        auth_server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) if native else None
        auth_thread = threading.Thread(target=auth_server.serve_forever, daemon=True) if native else None
        if native:
            auth_server.socket = context.wrap_socket(auth_server.socket, server_side=True)
            auth_thread.start()
            native_redirect = "com.example.cwc.oauthfixture:/callback"
            https_redirect = f"https://127.0.0.1:{auth_server.server_port}/callback"
        base = f"https://127.0.0.1:{server.server_port}/"
        tunnel_log = root / "connect.log"
        gateway = ConnectGateway(base, tunnel_log)
        env = dict(os.environ, CWC_OAUTH_TOKEN_URL=base + "token", CWC_OAUTH_BASE_URL=base, CWC_OAUTH_AUTH_URL=base + "authorize", CWC_OAUTH_PKCE_QUERY=str(pkce_query), CWC_OAUTH_CODE_STARTED=str(code_started), CWC_OAUTH_CODE_RELEASE=str(code_release),
            CWC_OAUTH_PROXY_URL=gateway.url + "token", CWC_OAUTH_PROXY_BASE_URL=gateway.url, CWC_OAUTH_PROXY_PORT=str(gateway.port), CWC_OAUTH_CERTIFICATE=str(certificate),
            CWC_OAUTH_REFRESH_STARTED=str(started_file), CWC_OAUTH_REFRESH_RELEASE=str(release_file), CWC_OAUTH_BACKGROUND_STARTED=str(background_started), CWC_OAUTH_BACKGROUND_RELEASE=str(background_release), G_DEBUG="fatal-criticals")
        if native:
            env.update(CWC_OAUTH_NATIVE_AUTH=f"https://127.0.0.1:{auth_server.server_port}/authorize", CWC_OAUTH_NATIVE_REDIRECT=native_redirect, CWC_OAUTH_HTTPS_REDIRECT=https_redirect, CWC_OAUTH_NATIVE_MARKERS=str(markers), CWC_OAUTH_BROWSER_REQUESTS=str(browser_requests))
            if len(sys.argv) > 3:
                env["CWC_OAUTH_RESPONSE_PROGRAM"] = str(Path(sys.argv[3]).resolve())
        def browse():
            seen = set()
            client_context = ssl.create_default_context(cafile=certificate)
            class NoRedirect(urllib.request.HTTPRedirectHandler):
                def redirect_request(self, req, fp, code, msg, headers, newurl):
                    return None
            browser = urllib.request.build_opener(urllib.request.HTTPSHandler(context=client_context), NoRedirect())
            while not browser_stop.is_set():
                for path in browser_requests.glob("*.uri"):
                    if path in seen:
                        continue
                    try:
                        uri = path.read_text()
                        if not uri:
                            continue
                        seen.add(path)
                        try:
                            with browser.open(uri, timeout=5) as response:
                                callback = response.geturl()
                        except urllib.error.HTTPError as redirect:
                            if redirect.code != 302:
                                raise
                            callback = redirect.headers["Location"]
                            redirect.close()
                        temporary_response = Path(str(path) + ".response.tmp")
                        temporary_response.write_text(callback)
                        temporary_response.replace(Path(str(path) + ".response"))
                    except Exception:
                        with lock:
                            problems.append("Private browser authorization fixture failed")
                browser_stop.wait(.01)
        browser_thread = threading.Thread(target=browse, daemon=True) if native else None
        if browser_thread:
            browser_thread.start()
        try:
            runner = ["gdb", "--batch", "--return-child-result", "-ex", "run", "-ex", "thread apply all bt 8", "--args"] if native and os.environ.get("CWC_TEST_OAUTH_GDB") == "1" else []
            command = [project / "tests/run-isolated.sh", project / "tests/run-with-keyring.sh", *runner, binary]
            if native:
                command = ["xvfb-run", "-a", "-s", "-screen 0 1440x1000x24", *command]
            process = subprocess.Popen(command, env=env, start_new_session=True, stdout=None if native else subprocess.PIPE, stderr=None if native else subprocess.STDOUT)
            try:
                if native:
                    result = process.wait(timeout=90)
                else:
                    output, _ = process.communicate(timeout=90)
                    sys.stdout.buffer.write(output)
                    sys.stdout.flush()
                    assert not any(secret in output for secret in (b"cwc-fixture-secret", b"code_verifier=", b'"code_verifier":', b'"access_token":', b'"refresh_token":')), "OAuth diagnostic output exposed token material"
                    result = process.returncode
                if native and result == 77:
                    print("GTK authorization tests require an isolated session", flush=True)
                    return 77
                if result:
                    raise subprocess.CalledProcessError(result, process.args)
            finally:
                if process.poll() is None:
                    os.killpg(process.pid, signal.SIGTERM)
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        os.killpg(process.pid, signal.SIGKILL)
                        process.wait()
            assert not problems, problems
            if native:
                assert dict(auth_requests) == {"native-user": 1, "denied-user": 2, "cancel-user": 1, "destroy-user": 1, "wrong-state-user": 1, "wrong-callback-user": 1, "bare-code-user": 1, "foreign-first-user": 1, "https-user": 1}, dict(auth_requests)
                assert dict(requests) == {("authorization_code", "native-grant"): 1, ("authorization_code", "native-retry"): 1, ("authorization_code", "native-foreign-first"): 1, ("authorization_code", "native-https"): 1}, dict(requests)
                assert len(dav_requests) >= 2 and all(path in ("/dav/", "/.well-known/carddav", "/.well-known/webdav/Notes/") and value == "Bearer native-grant-access" for path, value in dav_requests), dav_requests
                assert not tunnel_log.exists(), tunnel_log.read_text() if tunnel_log.exists() else ""
                print("Native GTK authorization, external HTTPS browser flow, exact callback, PKCE exchange, denial/retry, cancellation, parent destruction, TLS persistence and CalDAV discovery verified", flush=True)
            else:
                expected = {("authorization_code", code): 1 for code in ("initial-lifecycle", "initial-concurrent", "initial-process", "initial-cancel", "initial-background-frozen", "initial-complex-response", "other", "repaired", "revoked", "invalid", "transport", "proxy", "discovery", "redirect-repaired", "request-grant", "request-frozen", "request-proxy", "request-error", "request-error-429", "request-error-503", "request-error-malformed", "dav-redirect")}
                expected.update({("refresh_token", "rotate-1:" + code): 1 for code in ("initial-lifecycle", "initial-concurrent", "initial-process", "initial-cancel", "initial-background-frozen", "initial-complex-response")})
                expected.update({("refresh_token", "rotate-2:initial-lifecycle"): 1, ("refresh_token", "revoked-refresh"): 1, ("refresh_token", "proxy-refresh"): 1})
                expected.update({(grant, f"redirect-{status}-{scheme}"): 1 for grant in ("authorization_code", "refresh_token") for status in (301, 302, 303, 307, 308) for scheme in ("http", "https")})
                assert not redirect_requests, redirect_requests
                assert dict(requests) == expected, dict(requests)
                assert dav_requests.count(("/resource", "Bearer refreshed-access")) == 6, dav_requests
                redirect_dav = [entry for entry in dav_requests if entry[0] in ("/oauth-dav-cross-target", "/oauth-dav-downgrade-target")]
                assert sorted(path for path, _ in redirect_dav) == ["/oauth-dav-cross-target", "/oauth-dav-downgrade-target"], dav_requests
                assert all(token is None for _, token in redirect_dav), redirect_dav
                discovery = [entry for entry in dav_requests if entry[0] == "/dav/"]
                assert len(discovery) >= 2 and all(entry[1] == "Bearer discovery-access" for entry in discovery), dav_requests
                allowed = {"/resource", "/dav/", "/.well-known/carddav", "/.well-known/webdav/Notes/", "/redirect-dav-cross/", "/redirect-dav-downgrade/", "/oauth-dav-cross-target", "/oauth-dav-downgrade-target"}
                assert all(path in allowed and (token is None if path.endswith("-target") else token == ("Bearer refreshed-access" if path == "/resource" else "Bearer dav-redirect-access" if path.startswith("/redirect-dav-") else "Bearer discovery-access")) for path, token in dav_requests), dav_requests
                tunnels = tunnel_log.read_text().splitlines()
                assert len(tunnels) == 3 and all(line == "CONNECT cwc-proxy.invalid:443" for line in tunnels), tunnels
                print("Native TLS token exchange, rotation, persistence, concurrency, cancellation, credential deletion and CONNECT routing verified", flush=True)
        finally:
            print("Token request counts:", dict(requests), flush=True)
            print("CONNECT requests:", tunnel_log.read_text() if tunnel_log.exists() else "none", flush=True)
            browser_stop.set()
            if browser_thread:
                browser_thread.join(timeout=10)
            if auth_server:
                auth_server.shutdown()
                auth_server.server_close()
                auth_thread.join(timeout=10)
            redirect_server.shutdown()
            redirect_server.server_close()
            redirect_thread.join(timeout=10)
            redirect_tls_server.shutdown()
            redirect_tls_server.server_close()
            redirect_tls_thread.join(timeout=10)
            gateway.close()
            server.shutdown()
            server.server_close()
            thread.join(timeout=10)


if __name__ == "__main__":
    raise SystemExit(main() or 0)
