"""End to end on Linux: the real excubitor-remote-mcp with identity cernere against a fake Cernere on loopback.

The fake answers only what the server itself asks Cernere (the JWKS and the token endpoint, through cernere.backchannel_url);
the browser's part at Cernere (passkey, Cernere's own consent) is skipped: the test goes straight to the callback with a code.
It tries the owner, someone else, an expired id_token, a wrong signature and another browser, then Duet's token and tools/list.
Only test data: a throwaway root, generated keys, random secrets. Needs the Python packages mcp, httpx and cryptography.

  python3 native/tests/remote_mcp_cernere_e2e.py <excubitor-remote-mcp>
"""
import asyncio
import base64
import hashlib
import http.server
import json
import os
from pathlib import Path
import re
import secrets
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse

import httpx
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import padding, rsa
from mcp import ClientSession
from mcp.client.streamable_http import streamablehttp_client

ISSUER = "https://cr.example.com"
CR_CLIENT = "excubitor-remote-mcp"
OWNER_SUB = "user-km"
CLIENT_ID = "duet-excubitor"
REDIRECT = "https://claude.ai/api/mcp/auth_callback"
BASE = "https://mcp.example.com"
COOKIE = "__Host-exrm_login"


def b64(data):
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode()


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class FakeCernere:
    """What the next id_token says, and the keys it is signed with."""

    def __init__(self, secret):
        self.secret = secret
        self.key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        self.other = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        self.claims = {}
        self.sign_with_other = False
        self.challenge = ""
        self.calls = []

    def jwks(self):
        numbers = self.key.public_key().public_numbers()
        as_bytes = lambda n: n.to_bytes((n.bit_length() + 7) // 8, "big")
        return {"keys": [{"kty": "RSA", "kid": "cr1", "use": "sig", "alg": "RS256", "n": b64(as_bytes(numbers.n)), "e": b64(as_bytes(numbers.e))}]}

    def id_token(self):
        head = b64(json.dumps({"alg": "RS256", "typ": "JWT", "kid": "cr1"}).encode())
        body = b64(json.dumps(self.claims).encode())
        key = self.other if self.sign_with_other else self.key
        signature = key.sign(f"{head}.{body}".encode(), padding.PKCS1v15(), hashes.SHA256())
        return f"{head}.{body}.{b64(signature)}"

    def serve(self, port):
        fake = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def answer(self, status, body):
                data = json.dumps(body).encode()
                self.send_response(status)
                self.send_header("content-type", "application/json")
                self.send_header("content-length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def do_GET(self):
                fake.calls.append(f"GET {self.path}")
                if self.path == "/.well-known/jwks.json":
                    return self.answer(200, fake.jwks())
                self.answer(404, {"error": "not_found"})

            def do_POST(self):
                fake.calls.append(f"POST {self.path}")
                form = urllib.parse.parse_qs(self.rfile.read(int(self.headers.get("content-length", "0"))).decode())
                one = lambda name: form.get(name, [""])[0]
                basic = "Basic " + base64.b64encode(f"{CR_CLIENT}:{fake.secret}".encode()).decode()
                verifier = one("code_verifier")
                good = (self.path == "/oidc/token" and self.headers.get("authorization") == basic and one("grant_type") == "authorization_code"
                        and one("code") == "cr-code" and one("redirect_uri") == f"{BASE}/oauth/cernere/callback"
                        and b64(hashlib.sha256(verifier.encode()).digest()) == fake.challenge)
                if not good:
                    return self.answer(400, {"error": "invalid_grant"})
                self.answer(200, {"access_token": "cr-at", "token_type": "Bearer", "expires_in": 300, "id_token": fake.id_token()})

        server = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        return server


def login(http, fake, report, change=None, cookie_override=None):
    """Duet's authorize, the way to Cernere and back. The consent page's answer, or the refusal."""
    verifier = secrets.token_urlsafe(48)
    challenge = b64(hashlib.sha256(verifier.encode()).digest())
    start = http.get("/oauth/authorize", params={"response_type": "code", "client_id": CLIENT_ID, "redirect_uri": REDIRECT, "state": "duet-st",
                                                 "code_challenge": challenge, "code_challenge_method": "S256", "scope": "excubitor.read excubitor.control"},
                     headers={"cf-access-jwt-assertion": "ignored-with-cernere"})
    assert start.status_code == 302, start.status_code
    to_cr = urllib.parse.urlsplit(start.headers["location"])
    assert f"{to_cr.scheme}://{to_cr.netloc}{to_cr.path}" == f"{ISSUER}/oidc/authorize", start.headers["location"]
    asked = dict(urllib.parse.parse_qsl(to_cr.query))
    assert asked["client_id"] == CR_CLIENT and asked["code_challenge_method"] == "S256" and asked["scope"] == "openid email", asked
    cookie = start.headers["set-cookie"]
    assert cookie.startswith(COOKIE + "=") and "Secure" in cookie and "HttpOnly" in cookie and "SameSite=Lax" in cookie, cookie
    browser = cookie.split(";")[0]
    now = int(time.time())
    fake.challenge = asked["code_challenge"]
    fake.sign_with_other = False
    fake.claims = {"iss": ISSUER, "aud": CR_CLIENT, "sub": OWNER_SUB, "iat": now, "exp": now + 300, "nonce": asked["nonce"], "amr": ["passkey"]}
    if change:
        change(fake)
    back = http.get("/oauth/cernere/callback", params={"code": "cr-code", "state": asked["state"]},
                    headers={"cookie": cookie_override if cookie_override is not None else browser})
    return back, browser, verifier


def start(binary):
    with tempfile.TemporaryDirectory(prefix="exrm-cr-") as directory:
        root = Path(directory)
        cr_port, mcp_port = free_port(), free_port()
        secret, cr_secret = secrets.token_urlsafe(32), secrets.token_urlsafe(24)
        fake = FakeCernere(cr_secret)
        server = fake.serve(cr_port)
        (root / "excubitor.config.yaml").write_text(f"""remote_mcp:
  public_base_url: {BASE}
  client_id: {CLIENT_ID}
  identity: cernere
  cernere:
    issuer: {ISSUER}
    client_id: {CR_CLIENT}
    allowed_subjects: [{OWNER_SUB}]
    backchannel_url: http://127.0.0.1:{cr_port}
  allowed_services:
    alpha: [restart]
""")
        env = {"PATH": "/usr/bin:/bin", "HOME": str(root), "EXCUBITOR_RESTRICTED": "0", "EXCUBITOR_REMOTE_MCP_CLIENT_SECRET": secret,
               "EXCUBITOR_REMOTE_MCP_CERNERE_CLIENT_SECRET": cr_secret, "EXCUBITOR_REMOTE_MCP_PORT": str(mcp_port), "EXCUBITOR_URL": "http://127.0.0.1:9"}
        log = (root / "remote-mcp.log").open("ab")
        process = subprocess.Popen([binary], env=env, cwd=root, stdout=log, stderr=log)
        report = []
        try:
            for _ in range(200):
                if process.poll() is not None:
                    raise RuntimeError(f"excubitor-remote-mcp exited ({process.returncode}): {(root / 'remote-mcp.log').read_text()[-2000:]}")
                try:
                    if httpx.get(f"http://127.0.0.1:{mcp_port}/health", timeout=1, trust_env=False).status_code == 200:
                        break
                except httpx.HTTPError:
                    pass
                time.sleep(.05)
            with httpx.Client(base_url=f"http://127.0.0.1:{mcp_port}", follow_redirects=False, trust_env=False) as http:
                cases = {
                    "someone else": (lambda f: f.claims.update(sub="user-other"), 403, "subject_not_allowed"),
                    "expired": (lambda f: f.claims.update(exp=int(time.time()) - 600, iat=int(time.time()) - 900), 403, "id_token_expired"),
                    "wrong signature": (lambda f: setattr(f, "sign_with_other", True), 403, "id_token_bad_signature"),
                    "wrong nonce": (lambda f: f.claims.update(nonce="x"), 403, "id_token_bad_nonce"),
                    "other audience": (lambda f: f.claims.update(aud="another-client"), 403, "id_token_bad_audience"),
                }
                for name, (change, status, reason) in cases.items():
                    back, _, _ = login(http, fake, report, change)
                    assert back.status_code == status, (name, back.status_code)
                    assert 'name="request_id"' not in back.text, name
                    assert f'"reason":"{reason}"' in (root / "remote-mcp.log").read_text(), (name, reason)
                assert "user-other" in login(http, fake, report, cases["someone else"][0])[0].text
                other_browser, _, _ = login(http, fake, report, None, f"{COOKIE}=brw_another")
                assert other_browser.status_code == 400, other_browser.status_code
                report.append("cernere refusals: someone else 403 (shown their own id), expired 403, wrong signature 403, wrong nonce 403, "
                              "other audience 403, another browser 400")

                page, browser, verifier = login(http, fake, report)
                assert page.status_code == 200, page.status_code
                request_id = re.search(r'name="request_id" value="([^"]+)"', page.text).group(1)
                approved = http.post("/oauth/authorize", data={"request_id": request_id, "decision": "approve"}, headers={"cookie": browser})
                assert approved.status_code == 302, approved.status_code
                back = urllib.parse.urlsplit(approved.headers["location"])
                got = dict(urllib.parse.parse_qsl(back.query))
                assert f"{back.scheme}://{back.netloc}{back.path}" == REDIRECT and got["state"] == "duet-st" and got["iss"] == BASE, got
                tokens = http.post("/oauth/token", auth=(CLIENT_ID, secret), data={"grant_type": "authorization_code", "code": got["code"],
                                                                                  "redirect_uri": REDIRECT, "code_verifier": verifier}).json()
                assert tokens["token_type"] == "Bearer", tokens
                report.append("cernere owner: Cernere authorize URL (PKCE S256, nonce, openid email), __Host- cookie, callback, "
                              "consent page, Duet code, token issued")

            async def tools():
                headers = {"authorization": f"Bearer {tokens['access_token']}"}
                async with streamablehttp_client(f"http://127.0.0.1:{mcp_port}/mcp", headers=headers) as (read, write, _):
                    async with ClientSession(read, write) as session:
                        await session.initialize()
                        return sorted(tool.name for tool in (await session.list_tools()).tools)
            names = asyncio.run(tools())
            assert "ex_restart_service" in names and "ex_list_services" in names, names
            report.append(f"mcp with the token from the Cernere login: initialize, tools/list ({len(names)} tools)")
            assert sorted(set(fake.calls)) == ["GET /.well-known/jwks.json", "POST /oidc/token"], fake.calls
            logged = (root / "remote-mcp.log").read_text()
            for value in (secret, cr_secret, tokens["access_token"], tokens["refresh_token"], fake.id_token()):
                assert value not in logged, "a secret or token reached the log"
            report.append("Cernere was asked only for its JWKS and the token, through the backchannel; no secret or token in the log")
        finally:
            process.terminate()
            process.wait(timeout=30)
            server.shutdown()
        print("\n".join(report))


if __name__ == "__main__":
    start(Path(sys.argv[1]))
