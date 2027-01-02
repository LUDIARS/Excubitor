"""End to end on Linux: the real supervisor, backend and remote MCP server, an MCP SDK client, OAuth from the start.

Only test data: a throwaway root, a catalog with sleeping native services, a generated Access key (the lab build of
excubitor-remote-mcp reads its JWKS from a file instead of https://<team>/cdn-cgi/access/certs), a random client secret.
Never a production key, address or Vault. Needs the Python packages mcp, httpx and cryptography, and /usr/bin/ss (iproute2):
without it the backend never finishes its service listing.

  python3 native/tests/remote_mcp_e2e.py <dir with excubitor-supervisor, excubitor-backend, excubitorctl> <excubitor-remote-mcp-lab>
"""
import asyncio
import base64
import hashlib
import html.parser
import json
import os
from pathlib import Path
import re
import secrets
import socket
import subprocess
import sys
import tempfile
import time
import urllib.parse

import httpx
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa
from mcp import ClientSession
from mcp.client.streamable_http import streamablehttp_client

TEAM = "lab.cloudflareaccess.com"
AUD = "a" * 64
OWNER = "owner@example.com"
CLIENT_ID = "duet-excubitor"
REDIRECT = "https://claude.ai/api/mcp/auth_callback"
BASE = "https://mcp.example.com"


def b64(data):
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode()


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def wait_for(predicate, process=None, seconds=30):
    for _ in range(seconds * 20):
        if process is not None and process.poll() is not None:
            raise RuntimeError(f"{process.args[0]} exited ({process.returncode})")
        if predicate():
            return
        time.sleep(.05)
    raise TimeoutError("e2e timed out")


def rss_kib(pid):
    out = {}
    for line in Path(f"/proc/{pid}/status").read_text().splitlines():
        key, _, value = line.partition(":")
        if key in ("VmRSS", "VmHWM"):
            out[key] = int(value.split()[0])
    return out


class Access:
    """A throwaway Access team: one RSA key, its JWKS, signed assertions."""

    def __init__(self, root):
        self.key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        numbers = self.key.public_key().public_numbers()
        jwk = {"kty": "RSA", "kid": "lab", "use": "sig", "alg": "RS256",
               "n": b64(numbers.n.to_bytes(256, "big")), "e": b64(numbers.e.to_bytes(3, "big"))}
        self.jwks = root / "access-jwks.json"
        self.jwks.write_text(json.dumps({"keys": [jwk]}))

    def assertion(self, email=OWNER, audience=AUD, key=None):
        now = int(time.time())
        header = b64(json.dumps({"alg": "RS256", "kid": "lab", "typ": "JWT"}).encode())
        claims = b64(json.dumps({"iss": f"https://{TEAM}", "aud": [audience], "email": email,
                                 "sub": "lab-subject", "iat": now, "exp": now + 300}).encode())
        signed = f"{header}.{claims}".encode()
        signature = (key or self.key).sign(signed, padding.PKCS1v15(), hashes.SHA256())
        return f"{header}.{claims}.{b64(signature)}"


class Hidden(html.parser.HTMLParser):
    def __init__(self):
        super().__init__()
        self.fields = {}

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if tag == "input" and attrs.get("type") == "hidden":
            self.fields[attrs["name"]] = attrs["value"]


def oauth(mcp_url, secret, access, report):
    """Authorize as the owner through 'Access', approve, swap the code for tokens (PKCE S256)."""
    base = mcp_url.rsplit("/mcp", 1)[0]
    verifier = b64(secrets.token_bytes(32))
    challenge = b64(hashlib.sha256(verifier.encode()).digest())
    query = urllib.parse.urlencode({"client_id": CLIENT_ID, "redirect_uri": REDIRECT, "response_type": "code",
                                    "code_challenge": challenge, "code_challenge_method": "S256", "state": "s1",
                                    "scope": "excubitor.read excubitor.control", "resource": f"{BASE}/mcp"})
    with httpx.Client(base_url=base, follow_redirects=False, trust_env=False) as http:
        meta = http.get("/.well-known/oauth-protected-resource/mcp").json()
        assert meta["resource"] == f"{BASE}/mcp", meta
        server = http.get("/.well-known/oauth-authorization-server").json()
        assert server["code_challenge_methods_supported"] == ["S256"], server
        # Nobody without Access, nobody with a stranger's key or mail.
        assert http.get(f"/oauth/authorize?{query}").status_code == 403
        stranger = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        assert http.get(f"/oauth/authorize?{query}", headers={"cf-access-jwt-assertion": access.assertion(key=stranger)}).status_code == 403
        assert http.get(f"/oauth/authorize?{query}", headers={"cf-access-jwt-assertion": access.assertion(email="other@example.com")}).status_code == 403
        assert http.get(f"/oauth/authorize?{query}", headers={"cf-access-jwt-assertion": access.assertion(audience="b" * 64)}).status_code == 403
        page = http.get(f"/oauth/authorize?{query}", headers={"cf-access-jwt-assertion": access.assertion()})
        assert page.status_code == 200 and OWNER in page.text, page.text[:200]
        form = Hidden()
        form.feed(page.text)
        approved = http.post("/oauth/authorize", headers={"cf-access-jwt-assertion": access.assertion()},
                             data={"request_id": form.fields["request_id"], "decision": "approve"})
        assert approved.status_code == 302, approved.status_code
        location = urllib.parse.urlparse(approved.headers["location"])
        params = dict(urllib.parse.parse_qsl(location.query))
        assert location.geturl().startswith(REDIRECT) and params["state"] == "s1" and params["iss"] == BASE, params
        token_form = {"grant_type": "authorization_code", "code": params["code"], "redirect_uri": REDIRECT,
                      "code_verifier": verifier, "resource": f"{BASE}/mcp"}
        assert http.post("/oauth/token", auth=(CLIENT_ID, "wrong-" + secret), data=token_form).status_code == 401
        tokens = http.post("/oauth/token", auth=(CLIENT_ID, secret), data=token_form).json()
        assert tokens["token_type"] == "Bearer" and tokens["scope"] == "excubitor.read excubitor.control", tokens
        # The code is spent; the refresh token turns once.
        assert http.post("/oauth/token", auth=(CLIENT_ID, secret), data=token_form).status_code == 400
        turned = http.post("/oauth/token", auth=(CLIENT_ID, secret),
                           data={"grant_type": "refresh_token", "refresh_token": tokens["refresh_token"]}).json()
        assert turned["access_token"] != tokens["access_token"], turned
        report.append("oauth: metadata, Access refusals (none, wrong key, wrong mail, wrong aud), consent, PKCE token, "
                      "wrong secret 401, code reuse 400, refresh rotation")
        return turned["access_token"], tokens["refresh_token"]


def replay(mcp_url, secret, old_refresh, access_token, report):
    """A rotated refresh token used again ends the whole family, its fresh access token too."""
    base = mcp_url.rsplit("/mcp", 1)[0]
    with httpx.Client(base_url=base, trust_env=False) as http:
        again = http.post("/oauth/token", auth=(CLIENT_ID, secret), data={"grant_type": "refresh_token", "refresh_token": old_refresh})
        assert again.status_code == 400, again.status_code
        after = http.post("/mcp", headers={"authorization": f"Bearer {access_token}", "content-type": "application/json",
                                           "accept": "application/json, text/event-stream"},
                          json={"jsonrpc": "2.0", "id": 1, "method": "ping"})
        assert after.status_code == 401, after.status_code
    report.append("oauth: reuse of a rotated refresh token is refused (400) and revokes the family (access token then 401)")


def tool_json(result):
    return json.loads(result.content[0].text)


async def mcp_session(mcp_url, token, ctl, report):
    headers = {"Authorization": f"Bearer {token}"}
    async with streamablehttp_client(mcp_url, headers=headers, timeout=30, sse_read_timeout=240) as (read, write, _):
        async with ClientSession(read, write) as session:
            init = await session.initialize()
            assert init.serverInfo.name, init
            names = sorted(tool.name for tool in (await session.list_tools()).tools)
            assert names == ["ex_list_services", "ex_overview", "ex_recent_problems", "ex_restart_service",
                             "ex_service_status", "ex_start_service"], names
            listed = tool_json(await session.call_tool("ex_list_services", {}))
            codes = {s["code"]: s for s in listed["services"]}
            assert codes["alpha"]["allowed_actions"] == ["restart", "start"] or set(codes["alpha"]["allowed_actions"]) == {"start", "restart"}, codes["alpha"]
            assert codes["beta"]["allowed_actions"] == [], codes["beta"]
            status = tool_json(await session.call_tool("ex_service_status", {"code": "alpha"}))
            assert status["state"] == "running", status
            overview = await session.call_tool("ex_overview", {})
            problems = await session.call_tool("ex_recent_problems", {})
            before = ctl("service", "alpha", "status")["pid"]
            first = await session.call_tool("ex_restart_service", {"code": "alpha"})
            asked = tool_json(first)
            assert asked["confirmation_required"] and asked["confirm_token"], asked
            assert ctl("service", "alpha", "status")["pid"] == before
            done = await session.call_tool("ex_restart_service", {"code": "alpha", "confirm_token": asked["confirm_token"]})
            result = tool_json(done)
            assert not done.isError and result["ok"] is True, result
            after = ctl("service", "alpha", "status")
            assert after["state"] == "running" and after["pid"] != before, after
            reused = await session.call_tool("ex_restart_service", {"code": "alpha", "confirm_token": asked["confirm_token"]})
            assert reused.isError, reused
            refused = await session.call_tool("ex_restart_service", {"code": "beta"})
            assert refused.isError, refused
            selfish = await session.call_tool("ex_restart_service", {"code": "excubitor"})
            assert selfish.isError, selfish
            node_first = tool_json(await session.call_tool("ex_restart_service", {"code": "gamma"}))
            node = await session.call_tool("ex_restart_service", {"code": "gamma", "confirm_token": node_first["confirm_token"]})
            node_result = tool_json(node)
            # Recorded, not asserted: whether a runtime node service is refused (501) or tried depends on the build.
            assert node.isError, node_result
            report.append(f"mcp: initialize, tools/list ({len(names)} tools), list/status/overview(isError={overview.isError})/"
                          f"problems(isError={problems.isError}), restart alpha pid {before} -> {after['pid']} after the "
                          "confirm token, token reuse refused, beta (not allowed) and excubitor refused, "
                          f"gamma (runtime node) answered {node_result['http_status']} error={node_result['error']} "
                          f"stderr={node_result['stderr_tail']!r}")


def start(root, binaries, lab, restricted, report):
    port, mcp_port = free_port(), free_port()
    secret = secrets.token_urlsafe(36)
    env = dict(PATH=f"{binaries}:/usr/bin:/bin", HOME=str(root / "home"), XDG_RUNTIME_DIR=str(root),
               EXCUBITOR_PORT=str(port), EXCUBITOR_ARS_ROOT=str(root / "ars"),
               EXCUBITOR_TRUSTED_FRAGMENT_REPOS=str(root / "ars/demo"),
               EXCUBITOR_CONFIG_PATH=str(root / "config.enc"), EXCUBITOR_MASTER_KEY=secrets.token_hex(32),
               EXCUBITOR_CONTROL_ENDPOINT=str(root / "ctl.sock"), EXCUBITOR_VAULT_DIR=str(root / "vault"))
    if restricted:
        env.update(EXCUBITOR_RESTRICTED="1", EXCUBITOR_SETTINGS="1")
    for directory in ["ars/demo", "data", "home", "vault"]:
        (root / directory).mkdir(parents=True)
    access = Access(root)
    (root / "excubitor.config.yaml").write_text(json.dumps({"remote_mcp": {
        "public_base_url": BASE, "client_id": CLIENT_ID, "allowed_emails": [OWNER],
        "access": {"team_domain": TEAM, "audience": AUD},
        "allowed_services": {"alpha": ["start", "restart"], "gamma": ["restart"], "excubitor": ["restart"]}}}) + "\n")
    catalog = "services:\n"
    for code in ["alpha", "beta"]:
        catalog += f"""  - code: {code}
    name: {code}
    runtime: native
    cwd: {root}/ars/demo
    exec: /usr/bin/sleep
    exec_args: ["600"]
    autostart: false
    restart_policy: "no"
"""
    # A service not yet moved to runtime native, as most of the AWS catalog is.
    catalog += f"""  - code: gamma
    name: gamma
    runtime: node
    cwd: {root}/ars/demo
    command: node gamma.js
    autostart: false
    restart_policy: "no"
"""
    (root / "ars/demo/excubitor.catalog.yaml").write_text(catalog)

    def ctl(*args):
        result = subprocess.run([binaries / "excubitorctl", *args, "--json"], env=env, cwd=root,
                                capture_output=True, timeout=60, check=True)
        body = json.loads(result.stdout)
        assert body["ok"], (args, body)
        return body["payload"]

    def health():
        try:
            return httpx.get(f"http://127.0.0.1:{port}/health", timeout=2, trust_env=False)
        except httpx.HTTPError:
            return None

    log = (root / "supervisor.log").open("ab")
    supervisor = subprocess.Popen([binaries / "excubitor-supervisor", "--service-name=ExRemoteMcpLab"],
                                  env=env, cwd=root, stdout=log, stderr=log)
    mcp = None
    try:
        if restricted:
            wait_for(lambda: health() is not None, supervisor)
            got = {path: httpx.get(f"http://127.0.0.1:{port}{path}", timeout=5, trust_env=False).status_code
                   for path in ["/health", "/api/v1/services", "/api/v1/overview", "/api/v1/error-tasks"]}
            control = httpx.post(f"http://127.0.0.1:{port}/api/v1/services/alpha/control", json={"action": "restart"},
                                 timeout=5, trust_env=False).status_code
            plain = httpx.post(f"http://127.0.0.1:{port}/mcp", timeout=5, trust_env=False,
                               headers={"accept": "application/json, text/event-stream"},
                               json={"jsonrpc": "2.0", "id": 1, "method": "tools/list"}).status_code
            refused = subprocess.run([lab], env={**env, "EXCUBITOR_REMOTE_MCP_CLIENT_SECRET": secret,
                                                 "EXCUBITOR_REMOTE_MCP_PORT": str(mcp_port),
                                                 "EXCUBITOR_URL": f"http://127.0.0.1:{port}",
                                                 "EXCUBITOR_REMOTE_MCP_LAB_JWKS": str(access.jwks)},
                                     cwd=root, capture_output=True, timeout=30)
            assert refused.returncode == 1 and b"restricted mode" in refused.stdout, refused
            assert all(code == 403 for code in got.values()) and control == 403 and plain == 403, (got, control, plain)
            ctl("service", "alpha", "start")
            assert ctl("service", "alpha", "status")["state"] == "running"
            report.append(f"restricted=1: backend GET {got}, POST control {control}, /mcp without a Cr grant {plain}; "
                          "excubitor-remote-mcp refuses to start (exit 1); the local CLI still starts alpha")
            return
        wait_for(lambda: (r := health()) is not None and r.status_code == 200 and r.json().get("native_ready"), supervisor)
        ctl("service", "alpha", "start")
        mcp_env = {**env, "EXCUBITOR_REMOTE_MCP_CLIENT_SECRET": secret, "EXCUBITOR_REMOTE_MCP_PORT": str(mcp_port),
                   "EXCUBITOR_URL": f"http://127.0.0.1:{port}", "EXCUBITOR_REMOTE_MCP_LAB_JWKS": str(access.jwks)}
        mcp_log = (root / "remote-mcp.log").open("ab")
        mcp = subprocess.Popen([lab], env=mcp_env, cwd=root, stdout=mcp_log, stderr=mcp_log)
        mcp_url = f"http://127.0.0.1:{mcp_port}/mcp"
        def mcp_up():
            try:
                return httpx.get(f"http://127.0.0.1:{mcp_port}/health", timeout=2, trust_env=False).status_code == 200
            except httpx.HTTPError:
                return False
        wait_for(mcp_up, mcp, 10)
        token, old_refresh = oauth(mcp_url, secret, access, report)
        asyncio.run(mcp_session(mcp_url, token, ctl, report))
        backend_pid = health().json()["pid"]
        memory = {"supervisor": rss_kib(supervisor.pid), "backend": rss_kib(backend_pid), "remote-mcp": rss_kib(mcp.pid)}
        report.append("memory KiB (VmRSS / VmHWM): " + ", ".join(f"{k} {v['VmRSS']}/{v['VmHWM']}" for k, v in memory.items()))
        replay(mcp_url, secret, old_refresh, token, report)
        audit = (root / "remote-mcp.log").read_text()
        assert secret not in audit and token not in audit and '"audit":true' in audit
        ctl("service", "alpha", "stop")
    finally:
        if mcp is not None:
            mcp.terminate()
            mcp.wait(timeout=20)
        try:
            ctl("excubitor", "stop")
        except Exception:
            pass
        if supervisor.poll() is None:
            supervisor.terminate()
        supervisor.wait(timeout=30)


def main():
    binaries, lab = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    report = []
    for restricted in (False, True):
        with tempfile.TemporaryDirectory(prefix="ex-remote-mcp-") as directory:
            try:
                start(Path(directory), binaries, lab, restricted, report)
            except Exception:
                for name in ("supervisor.log", "remote-mcp.log"):
                    path = Path(directory) / name
                    if path.exists():
                        sys.stderr.write(f"--- {name}\n" + path.read_text()[-6000:])
                raise
    print("\n".join(report))


if __name__ == "__main__":
    main()
